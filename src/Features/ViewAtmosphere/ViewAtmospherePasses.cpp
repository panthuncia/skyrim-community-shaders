#include "ViewAtmospherePasses.h"
#include "Snapshot/FrameCamera.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "Features/DynamicCubemaps.h"
#include "Features/DynamicCubemaps/DynamicCubemapsPasses.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/ExponentialHeightFog/ExponentialHeightFogPasses.h"
#include "Features/ExtendedHorizon.h"
#include "Features/IBL.h"
#include "Features/IBL/IBLPasses.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/PhysicalSkyPasses.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/ViewAtmosphere.h"
#include "Features/ViewAtmosphere/ViewAtmosphereVolume.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameClock.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"
#include "Utils/Logging.h"

#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace
{
	using Anchor = FrameAnchors::Anchor;
	using Bind = RenderGraph::AnchorPasses::Bind;

	constexpr const char* kMediumClientId = "cs.view-atmosphere";
	constexpr const char* kCompositeClientId = "cs.view-atmosphere.composite";
	constexpr const char* kCompositeShader = "ViewAtmosphere/Composite.cs.hlsl";
	// After Exponential Height Fog's passes at the Prepass anchor. The shared volume's passes follow the parameters copy.
	constexpr std::int32_t kPrepassOrder = 400;
	constexpr std::int32_t kVolumeOrder = 410;

	// All zero means no medium.
	constexpr std::uint32_t kParametersBytes = 256;
	static_assert(sizeof(ViewAtmosphere::Parameters) == kParametersBytes);

	// Composite.cs.hlsl: the shared constants, then twelve handles of its own and five of Physical Sky's.
	constexpr std::uint32_t kCompositeWords = SharedConstants::kWords + 12 + 5;

	D3D11_TEXTURE3D_DESC VolumeDesc(UINT a_bind)
	{
		return CD3D11_TEXTURE3D_DESC(DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 1, 1, 1, a_bind);
	}

	struct MediumKey
	{
		std::optional<ViewAtmosphereVolume::Inputs> volume;

		bool operator==(const MediumKey&) const = default;
	};
}

struct ViewAtmospherePasses::Impl
{
	RenderGraph::Programs::Fixed<ComputeProgram> program;  // the composite's

	org::OwnedDescriptorBinding sampler;
	std::shared_ptr<org::LatchBlock> latch;
	std::shared_ptr<RenderGraph::RunGate> gate;

	// Each version is born as no medium: nothing scattered, everything transmitted.
	RenderGraph::Frame::DeclaredTexture3D luminance, transmittance;
	std::unique_ptr<GraphResources::StructuredBuffer> parameters;
	RenderGraph::Frame::DeclaredClientOf<const MediumKey> medium;
	ViewAtmosphereVolume volume;
	RenderGraph::Frame::DeclaredClientOf<const std::monostate> composite;

	// Whether Physical Sky would render if its toggle were on, as the last Prepass found it.
	RenderGraph::Frame::Observed<bool> skyRenders{ "ViewAtmosphere.Composite" };
	std::optional<std::array<std::uint32_t, 2>> pendingGroups;  // for the commit of the same run
	std::uint64_t compositeFrame = UINT64_MAX;                  // the composite last ran in
	// Staged by Prepass. The commit clears what the executed registration does not bind.
	ViewAtmosphere::Parameters frameParameters{};
	// For the composite, which runs later in the frame with a latch of its own.
	ViewAtmosphere::Parameters committedParameters{};
	std::shared_ptr<org::LatchBlock> compositeLatch;

	static D3D11_TEXTURE3D_DESC AtlasDesc(const RenderGraph::Frame::Inputs& a_in)
	{
		auto desc = VolumeDesc(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
		const auto& s = globals::features::viewAtmosphere.settings;
		// For the display. The shaders map the dynamic-resolution region.
		const auto display = a_in.Get(RenderGraph::Frame::Vars::DisplaySize());
		const auto layout = ViewAtmosphere::LayoutFor(float2{ static_cast<float>(display.width), static_cast<float>(display.height) }, a_in.Get(s.nearPixelSize),
			a_in.Get(s.middlePixelSize), a_in.Get(s.distantPixelSize), a_in.Get(s.nearSlices), a_in.Get(s.middleSlices), a_in.Get(s.distantSlices));
		desc.Width = layout.atlas.x;
		desc.Height = layout.atlas.y;
		desc.Depth = layout.atlas.z;
		return desc;
	}

	void MakeMedium()
	{
		using namespace RenderGraph::Frame;
		const auto& s = globals::features::viewAtmosphere.settings;
		const auto dependencies = DependsOn(Vars::DisplaySize(), s.nearPixelSize, s.nearSlices, s.middlePixelSize, s.middleSlices, s.distantPixelSize,
			s.distantSlices);
		// One texel while the shared volume is off, so it switches with the revision that switches the volume.
		const auto exists = [&] { return ExistsWhen(SharedVolumeDependencies(), [this](const Inputs& a_in) { return SharedVolumeAt(a_in); }); };
		const auto published = [](std::array<float, 4> a_birth) {
			return GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent, .versioned = true, .birth = Birth::Value(a_birth) };
		};
		luminance = DeclareTexture3D(std::string(kLuminanceId), dependencies, AtlasDesc, published({ 0.0f, 0.0f, 0.0f, 0.0f }), exists());
		transmittance = DeclareTexture3D(std::string(kTransmittanceId), dependencies, AtlasDesc, published({ 1.0f, 1.0f, 1.0f, 1.0f }), exists());
		CD3D11_BUFFER_DESC bufferDesc(kParametersBytes, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, kParametersBytes);
		parameters = std::make_unique<GraphResources::StructuredBuffer>(bufferDesc, 1, std::string(kParametersId),
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
		if (!*parameters)
			Fatal("the medium's textures could not be made");
		volume.Setup({ dependencies, AtlasDesc, exists() });
		// For the session. Readers follow the versions.
		PublishedResources::Publish(*luminance);
		PublishedResources::Publish(*transmittance);
		PublishedResources::Publish(*parameters);
	}

	void MakeMediumClient(const MediumKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		RenderGraph::AnchorPasses::Builder builder(Anchor::Prepass, kMediumClientId, kPrepassOrder);
		builder.Add("parameters", FrameAnchors::PassKind::Copy, [buffer = parameters->Graph(), latch = std::shared_ptr<const org::LatchBlock>(latch)] {
			return RenderGraph::AnchorPasses::MakeLatchCopy({ { buffer, 0, kParametersBytes } }, latch);
		});
		RenderGraph::AnchorPasses::Builder volumeBuilder(Anchor::Prepass, kMediumClientId, kVolumeOrder, volume.Latch(), volume.Gate());
		if (a_key.volume)
			volume.AddPasses(*a_key.volume, volumeBuilder, *luminance, *transmittance, *parameters);
		a_client.id = kMediumClientId;
		a_client.passes = builder.TakeOrFatal("Atmosphere and Fog");
		for (auto& pass : volumeBuilder.TakeOrFatal("Atmosphere and Fog"))
			a_client.passes.push_back(std::move(pass));
		a_client.sharedConstants = volumeBuilder.ReadsSharedConstants();
		a_client.registerResources = [this](org::RenderGraph& a_graph) {
			luminance->Register(a_graph);
			transmittance->Register(a_graph);
			parameters->Register(a_graph);
			volume.RegisterResources(a_graph);
		};
		// The newest registration's commit also runs for an older one that the schedule still holds, so it reads the held one's key.
		a_client.commit = [this](const FrameAnchors::Point&) {
			const auto held = medium.Held(Anchor::Prepass);
			const auto* inputs = held && held->volume ? &*held->volume : nullptr;
			auto values = frameParameters;
			volume.Commit(inputs, values);
			latch->WriteValue(RenderGraph::RunGate::Current(), 0, values);
			committedParameters = values;
		};
		a_client.executed = [this](const FrameAnchors::Point&) { volume.Executed(); };
		if (const auto& v = a_key.volume)
			logger::info(
				"[ORG] Atmosphere and Fog: the medium with the shared volume for the next revision (shadow map {}, engine shadows {}, terrain {}, "
				"cloud layer {}, clouds {}, local shadows {}, IBL {}, probes {}, environment {})",
				v->shadowMap ? "imported" : "none", v->engineShadows ? "imported" : "none", v->terrain.empty() ? "none" : v->terrain,
				v->cloudLayer.empty() ? "none" : v->cloudLayer, v->clouds, v->localShadows, v->ibl, v->probes, v->environment);
		else
			logger::info("[ORG] Atmosphere and Fog: the medium without the shared volume for the next revision (Exponential Height Fog's volumes are the fog)");
	}

	RenderGraph::Frame::Dependencies SharedVolumeDependencies() const
	{
		auto dependencies = RenderGraph::Frame::DependsOn(globals::features::viewAtmosphere.settings.enabled, globals::features::physicalSky.settings.enabled);
		for (const auto& dependency : CompositeDependencies())
			dependencies.push_back(dependency);
		return dependencies;
	}

	/** @brief Whenever the sky renders with both toggles on. The composite then runs too, and applies the medium to what was drawn before it. */
	bool SharedVolumeAt(const RenderGraph::Frame::Inputs& a_in)
	{
		const auto& sky = globals::features::physicalSky;
		if (!sky.loaded || !a_in.Get(globals::features::viewAtmosphere.settings.enabled) || !a_in.Get(sky.settings.enabled))
			return false;
		const auto* renders = skyRenders.Get(a_in);
		return renders && *renders;
	}

	static ComputeProgram::Desc CompositeDesc()
	{
		std::vector<std::pair<std::string, std::string>> defines;
		if (globals::features::physicalSky.loaded)
			defines.emplace_back("PHYSICAL_SKY", "");
		if (globals::features::exponentialHeightFog.loaded)
			defines.emplace_back("EXP_HEIGHT_FOG", "");
		if (globals::features::ibl.loaded)
			defines.emplace_back("IBL", "");
		if (globals::features::dynamicCubemaps.loaded)
			defines.emplace_back("DYNAMIC_CUBEMAPS", "");
		// Far water past the far plane must not be composited as sky (Composite.cs.hlsl).
		if (globals::features::extendedHorizon.loaded)
			defines.emplace_back("EXTENDED_HORIZON", "");
		return { .source = kCompositeShader, .constantWords = kCompositeWords, .defines = RenderGraph::AnchorPasses::Defines(defines) };
	}

	void MakeComposite(FrameAnchors::ClientDesc& a_client)
	{
		const auto main = FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN));
		const auto depth = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN));
		if (!main || !depth)
			Fatal("kMAIN or its depth could not be imported for the post-water composite");
		const auto when = [](bool a_loaded, std::string_view a_id) { return a_loaded ? Bind::Published(a_id) : Bind::Unused(); };
		const bool fog = globals::features::exponentialHeightFog.loaded;
		const bool ibl = globals::features::ibl.loaded;
		const bool sky = globals::features::physicalSky.loaded;
		RenderGraph::AnchorPasses::Builder builder(Anchor::EngineDraws, kCompositeClientId, 0, compositeLatch, gate);
		builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = "dispatch",
			.program = program.Get(),
			.bindings = { Bind::Shared(), Bind::Handle(sampler.Index()), Bind::Srv(depth), Bind::Uav(main), Bind::Published(kLuminanceId),
				Bind::Published(kTransmittanceId), Bind::Published(kParametersId),
				Bind::Constants(0), when(fog, ExponentialHeightFogPasses::kNearIntegratedId), when(fog, ExponentialHeightFogPasses::kFarIntegratedId),
				when(ibl, IBLPasses::kEnvId), when(ibl, IBLPasses::kSkyId),
				when(fog && globals::features::dynamicCubemaps.loaded, DynamicCubemapsPasses::kEnvBC6HId),
				// Physical Sky's: the filtered cloud targets, not the reprojected ones. The shader reads them only once a cloud run wrote them.
				when(sky, VolumetricCloudsPasses::kVolAuxId), when(sky, PhysicalSkyPasses::kTransmittanceLutId), when(sky, VolumetricCloudsPasses::kVolTrId),
				when(sky, VolumetricCloudsPasses::kVolLumId), when(sky, VolumetricCloudsPasses::kLightningChannelsId) },
			.gate = 0u });
		a_client.id = kCompositeClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal("Atmosphere and Fog");
		a_client.commit = [this](const FrameAnchors::Point&) {
			if (!pendingGroups)
				return;
			gate->OpenDispatch(0, (*pendingGroups)[0], (*pendingGroups)[1]);
			compositeLatch->WriteValue(RenderGraph::RunGate::Current(), 0, committedParameters);
		};
	}

	RenderGraph::Frame::Dependencies CompositeDependencies() const
	{
		return RenderGraph::Frame::DependsOn(globals::features::exponentialHeightFog.settings.enabled, globals::features::physicalSky.settings.enabled, skyRenders.Var());
	}

	/** @brief While the fog is on or Physical Sky renders. */
	bool CompositeAt(const RenderGraph::Frame::Inputs& a_in) const
	{
		const auto& fog = globals::features::exponentialHeightFog;
		const auto* renders = skyRenders.Get(a_in);
		return renders && ((fog.loaded && a_in.Get(fog.settings.enabled)) || (*renders && a_in.Get(globals::features::physicalSky.settings.enabled)));
	}

	void DeclareClients()
	{
		using namespace RenderGraph::Frame;
		// Registered without the shared volume too, for the parameters copy.
		auto mediumDependencies = SharedVolumeDependencies();
		for (const auto& dependency : volume.Dependencies())
			mediumDependencies.push_back(dependency);
		medium = RenderGraph::Frame::DeclareClient<MediumKey, const MediumKey>(
			kMediumClientId, std::move(mediumDependencies),
			[this](const Inputs& a_in) -> std::optional<MediumKey> {
				MediumKey key;
				if (SharedVolumeAt(a_in))
					key.volume = volume.KeyAt(a_in);
				return key;
			},
			[this](const MediumKey& a_key, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const MediumKey> {
				MakeMediumClient(a_key, a_client);
				return std::make_shared<const MediumKey>(a_key);
			});
		composite = RenderGraph::Frame::DeclareClient<std::monostate, const std::monostate>(
			kCompositeClientId, CompositeDependencies(),
			[this](const Inputs& a_in) { return CompositeAt(a_in) ? std::optional(std::monostate{}) : std::nullopt; },
			[this](const std::monostate&, FrameAnchors::ClientDesc& a_client) {
				MakeComposite(a_client);
				return std::make_shared<const std::monostate>();
			},
			[](const std::monostate&, const std::monostate&) {
				logger::info("[ORG] Atmosphere and Fog: a post-water composite switches in with the revision adopted at frame {}; PostWaterComposite is on",
					RenderGraph::FrameClock::BeginFrame());
			});
	}
};

ViewAtmospherePasses::ViewAtmospherePasses() = default;
ViewAtmospherePasses::~ViewAtmospherePasses() = default;

void ViewAtmospherePasses::Setup()
{
	if (!BeginSetup())
		return;
	auto state = std::make_unique<Impl>();
	state->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
	state->latch = RenderGraph::MakeLatch("cs.view-atmosphere.latch", kParametersBytes);
	state->compositeLatch = RenderGraph::MakeLatch("cs.view-atmosphere.composite.latch", kParametersBytes);
	state->gate = RenderGraph::RunGate::Create("cs.view-atmosphere.composite.gate", 1);
	if (!state->sampler)
		Fatal("the sampler could not be made");
	// DCLF's draws read the published ids from their first frame on.
	state->MakeMedium();
	// The composite needs the fog or Physical Sky.
	if (globals::features::exponentialHeightFog.loaded || globals::features::physicalSky.loaded)
		state->program = RenderGraph::Programs::Queue("ViewAtmosphere", Impl::CompositeDesc());
	state->DeclareClients();
	impl = std::move(state);
}

void ViewAtmospherePasses::Prepass()
{
	if (!impl)
		return;
	// Noted every frame, so the registration that switches the shared volume on binds its inputs.
	impl->volume.Observe();
	impl->frameParameters = SharedVolumeActive() ? impl->volume.Stage() : ViewAtmosphere::Parameters{};
	const auto& sky = globals::features::physicalSky;
	impl->skyRenders.Observe(sky.loaded && sky.RendersWhenEnabled());
}

bool ViewAtmospherePasses::CompositeActive() const
{
	// A new registration switches in with its revision, so PostWaterComposite and the composite agree in every frame.
	return impl && impl->composite.Adopted();
}

void ViewAtmospherePasses::CompositeAfterWater()
{
	if (!CompositeActive() || !globals::state->inWorld)
		return;
	// Not for the reflection faces.
	const auto frame = RenderGraph::FrameClock::BeginFrame();
	if ((globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) != 0 ||
		impl->compositeFrame == frame)
		return;
	impl->compositeFrame = frame;
	const D3D11_TEXTURE2D_DESC desc = RenderGraph::Engine::Targets::Desc(RenderGraph::Engine::Targets::Colour(RE::RENDER_TARGETS::kMAIN));
	if (!desc.Width || !desc.Height)
		return;
	const auto scale = Snapshot::FrameCamera::Main().GetDynamicResolutionParams1();
	const auto width = static_cast<std::uint32_t>(std::clamp(desc.Width * scale.x, 1.f, float(desc.Width)));
	const auto height = static_cast<std::uint32_t>(std::clamp(desc.Height * scale.y, 1.f, float(desc.Height)));
	impl->pendingGroups = std::array{ (width + 7u) / 8u, (height + 7u) / 8u };
	const auto result = FrameAnchors::Tap(kCompositeClientId);
	impl->pendingGroups.reset();
	// The frame has no fog where this did not run.
	if (!result) {
		static Util::ReasonLog s_missed("[ORG] Atmosphere and Fog: the post-water composite did not run this frame, though PostWaterComposite is on");
		s_missed.Report(result.status == FrameAnchors::RunStatus::Idle    ? "idle (the schedule does not hold it)" :
						result.status == FrameAnchors::RunStatus::Refused ? "refused" :
																			"its epoch failed");
	}
}

bool ViewAtmospherePasses::SharedVolumeActive() const
{
	if (!impl)
		return false;
	const auto adopted = impl->medium.Adopted();
	return adopted && adopted->volume.has_value();
}

RenderGraph::Frame::Dependencies ViewAtmospherePasses::SharedVolumeDependencies() const
{
	return impl ? impl->SharedVolumeDependencies() : RenderGraph::Frame::Dependencies{};
}

bool ViewAtmospherePasses::SharedVolumeAt(const RenderGraph::Frame::Inputs& a_in) const
{
	return impl && impl->SharedVolumeAt(a_in);
}
