#include "SunRaysPasses.h"

#include "RenderGraph/Fatal.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramBuild.h"
#include "RenderGraph/RasterProgram.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "SceneDepth.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/Logging.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>
#include <rhi_helpers.h>

#include <cstddef>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
	constexpr const char* kClientId = "cs.e11-rays";
	constexpr const char* kShaderDir = "Effects11/";
	constexpr std::int32_t kOrder = 100;

	// The commit opens the entries of the effects the frame draws.
	constexpr std::uint32_t kVolumetricDraws = 0;  // the raymarch and the apply pass
	constexpr std::uint32_t kBlurH = 1;
	constexpr std::uint32_t kBlurV = 2;
	constexpr std::uint32_t kSunDraws = 3;  // the mask, the blurs and the composite
	constexpr std::uint32_t kGateEntries = 4;

	using RenderGraph::AnchorPasses::Bind;
	using ShaderBindings::Handle;
	namespace RF = RenderGraph::Frame;
	namespace AP = RenderGraph::AnchorPasses;

	// BlurVolumetricRaysCS's TG_DIM - WINDOW * 2.
	constexpr std::uint32_t kBlurGroupPixels = 256 - 12 * 2;

	/** @brief Mirrors VLData in Effects11/VolumetricRaysData.hlsli. */
	struct VLData
	{
		std::int32_t screenX, screenY, screenXMin1, screenYMin1;
	};
	static_assert(sizeof(VLData) == 16);

	struct LatchData
	{
		VLData vl;
		std::array<Effects11::SunRaysData, SunRaysPasses::kSunRaysPasses> sun;
	};
	static_assert(offsetof(LatchData, sun) % 16 == 0 && sizeof(Effects11::SunRaysData) % 16 == 0);

	constexpr std::uint32_t kVLOffset = static_cast<std::uint32_t>(offsetof(LatchData, vl));

	constexpr std::uint32_t SunOffset(std::uint32_t a_pass)
	{
		return static_cast<std::uint32_t>(offsetof(LatchData, sun) + a_pass * sizeof(Effects11::SunRaysData));
	}

	struct RaymarchBlock
	{
		SharedConstants::Handles shared;
		Handle sampler, depth, shadowHeights, cloudShadows;
	};
	static_assert(sizeof(RaymarchBlock) == 28);

	struct BlurBlock
	{
		Handle input, linearDepth, output;
		ShaderBindings::Latch vl;
	};
	static_assert(sizeof(BlurBlock) == 20);

	struct ApplyBlock
	{
		SharedConstants::Handles shared;
		Handle scattering, raymarchDepth;
		ShaderBindings::Latch vl;
		Handle depth;
	};
	static_assert(sizeof(ApplyBlock) == 32);

	struct SunRaysBlock
	{
		SharedConstants::Handles shared;
		Handle sampler, rays;
		ShaderBindings::Latch data;
		Handle depth, cloudShadows;
	};
	static_assert(sizeof(SunRaysBlock) == 36);

	struct RaysPrograms
	{
		std::shared_ptr<const RasterProgram> raymarch, apply, sunMask, sunBlur, sunComposite;
		std::shared_ptr<const ComputeProgram> blurH, blurV;
		rhi::Format mainFormat = rhi::Format::Unknown;
	};

	struct ProgramKey
	{
		rhi::Format format = rhi::Format::Unknown;
		std::uint32_t clears = 0;

		bool operator==(const ProgramKey&) const = default;
	};

	struct Fixed
	{
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding linearSampler;
		// Volumetric scattering, the blur's other half and the raymarch depth, then the sun rays' ping-pong pair.
		RF::DeclaredTexture2D vlScattering, vlBlur, vlDepth, sunA, sunB;
	};

	/** @brief What the client is made for. */
	struct Shape
	{
		FrameAnchors::Texture main;
		std::string depth, shadowHeights, cloudShadows;  // published textures' ids, empty for none
		std::shared_ptr<const RaysPrograms> programs;
		bool volumetric = false;  // the volumetric rays' passes are in the client
		bool sun = false;         // the sun rays' passes are

		bool operator==(const Shape&) const = default;
	};

	struct RaysState
	{
		Shape shape;
		std::shared_ptr<const Fixed> fixed;
	};

	using DefineList = std::vector<std::pair<std::wstring, std::wstring>>;

	DefineList Defines(const std::vector<std::string>& a_names)
	{
		std::vector<std::pair<std::string, std::string>> defines;
		for (const auto& name : a_names)
			defines.emplace_back(name, "");
		return AP::Defines(defines);
	}

	/** @brief The programs' descriptions. Their defines are resolved ahead, since CS's common defines read State, which the programs lane must not. */
	struct ProgramDescs
	{
		RasterProgram::Desc raymarch, apply, sunMask, sunBlur, sunComposite;
		ComputeProgram::Desc blurH, blurV;
	};

	RasterProgram::Desc RasterDesc(const char* a_source, const std::vector<std::string>& a_defines, std::vector<RasterProgram::Target> a_targets, std::uint32_t a_words)
	{
		RasterProgram::Desc desc{};
		desc.pixelSource = std::string(kShaderDir) + a_source;
		desc.constantWords = a_words;
		desc.defines = Defines(a_defines);
		desc.targets = std::move(a_targets);
		desc.vertexStageDefines = RenderGraph::ProgramBuild::WithCommonDefines(desc.defines, L"vs_6_6");
		desc.pixelStageDefines = RenderGraph::ProgramBuild::WithCommonDefines(desc.defines, L"ps_6_6");
		desc.commonDefines = false;
		return desc;
	}

	ComputeProgram::Desc ComputeDesc(const char* a_source, const std::vector<std::string>& a_defines, std::uint32_t a_words)
	{
		ComputeProgram::Desc desc{ .source = std::string(kShaderDir) + a_source, .constantWords = a_words, .defines = Defines(a_defines) };
		desc.defines = RenderGraph::ProgramBuild::WithCommonDefines(desc.defines, L"cs_6_6");
		desc.commonDefines = false;
		return desc;
	}

	/** @brief Colour added, the target's alpha kept. */
	rhi::BlendAttachment AdditiveBlend()
	{
		rhi::BlendAttachment blend{};
		blend.enable = true;
		blend.srcColor = rhi::BlendFactor::One;
		blend.dstColor = rhi::BlendFactor::One;
		blend.colorOp = rhi::BlendOp::Add;
		blend.srcAlpha = rhi::BlendFactor::Zero;
		blend.dstAlpha = rhi::BlendFactor::One;
		blend.alphaOp = rhi::BlendOp::Add;
		blend.writeMask = static_cast<rhi::ColorWriteEnable>(rhi::ColorWriteEnable::R | rhi::ColorWriteEnable::G | rhi::ColorWriteEnable::B);
		return blend;
	}

	ProgramDescs ResolveDescs()
	{
		std::vector<std::string> raymarchDefines;
		if (globals::features::cloudShadows.loaded)
			raymarchDefines.emplace_back("CLOUD_SHADOWS");
		if (globals::features::terrainShadows.loaded)
			raymarchDefines.emplace_back("TERRAIN_SHADOWS");
		std::vector<std::string> maskDefines{ "MASK" };
		if (globals::features::cloudShadows.loaded)
			maskDefines.emplace_back("CLOUD_SHADOWS");
		const RasterProgram::Target half{ .format = rhi::Format::R16_Float };
		const RasterProgram::Target halfDepth{ .format = rhi::Format::R32_Float };
		// The additive targets' format is set at each build.
		const RasterProgram::Target additive{ .blend = AdditiveBlend() };
		ProgramDescs descs;
		descs.raymarch = RasterDesc("RaymarchVolumetricRaysPS.hlsl", raymarchDefines, { half, halfDepth }, ShaderBindings::Words<RaymarchBlock>());
		descs.apply = RasterDesc("ApplyVolumetricRaysPS.hlsl", {}, { additive }, ShaderBindings::Words<ApplyBlock>());
		descs.blurH = ComputeDesc("BlurVolumetricRaysCS.hlsl", { "HORIZONTAL" }, ShaderBindings::Words<BlurBlock>());
		descs.blurV = ComputeDesc("BlurVolumetricRaysCS.hlsl", {}, ShaderBindings::Words<BlurBlock>());
		descs.sunMask = RasterDesc("SunRaysPS.hlsl", maskDefines, { half }, ShaderBindings::Words<SunRaysBlock>());
		descs.sunBlur = RasterDesc("SunRaysPS.hlsl", { "BLUR" }, { half }, ShaderBindings::Words<SunRaysBlock>());
		descs.sunComposite = RasterDesc("SunRaysPS.hlsl", { "COMPOSITE" }, { additive }, ShaderBindings::Words<SunRaysBlock>());
		return descs;
	}

	/** @brief The descriptions the next build takes: the render thread sets them, the programs lane reads them. */
	class DescsSlot
	{
	public:
		void Set(ProgramDescs a_descs)
		{
			auto descs = std::make_shared<const ProgramDescs>(std::move(a_descs));
			std::scoped_lock lock(mutex);
			current = std::move(descs);
		}

		std::shared_ptr<const ProgramDescs> Get() const
		{
			std::scoped_lock lock(mutex);
			return current;
		}

	private:
		mutable std::mutex mutex;
		std::shared_ptr<const ProgramDescs> current;
	};

	/** @brief Null, logged, when one fails. */
	std::shared_ptr<const RaysPrograms> BuildPrograms(rhi::Device a_device, const ProgramDescs& a_descs, const ProgramKey& a_key)
	{
		auto programs = std::make_shared<RaysPrograms>();
		programs->mainFormat = a_key.format;
		auto apply = a_descs.apply;
		auto composite = a_descs.sunComposite;
		apply.targets[0].format = programs->mainFormat;
		composite.targets[0].format = programs->mainFormat;
		programs->raymarch = RasterProgram::Load(a_device, a_descs.raymarch);
		programs->apply = RasterProgram::Load(a_device, apply);
		programs->blurH = ComputeProgram::Load(a_device, a_descs.blurH);
		programs->blurV = ComputeProgram::Load(a_device, a_descs.blurV);
		programs->sunMask = RasterProgram::Load(a_device, a_descs.sunMask);
		programs->sunBlur = RasterProgram::Load(a_device, a_descs.sunBlur);
		programs->sunComposite = RasterProgram::Load(a_device, composite);
		if (!programs->raymarch || !programs->apply || !programs->blurH || !programs->blurV || !programs->sunMask || !programs->sunBlur || !programs->sunComposite) {
			logger::error("[ORG] Effects11 rays: a program could not be built for kMAIN format {}", static_cast<std::uint32_t>(a_key.format));
			return nullptr;
		}
		return programs;
	}

	/** @brief What the last frame that wanted rays found. Not frame variables: the client's key reads it from the revision. */
	struct RaysSeen
	{
		std::string depth, shadowHeights, cloudShadows;  // as in Shape. No depth: nothing was observed yet

		bool operator==(const RaysSeen&) const = default;
	};

	/** @brief kMAIN's RTV format, fixed for the session. */
	rhi::Format MainFormat()
	{
		namespace Targets = RenderGraph::Engine::Targets;
		const auto format = rhi::helpers::ToRHI(Targets::ViewFormat(Targets::Colour(static_cast<std::uint32_t>(RE::RENDER_TARGETS::kMAIN), Targets::View::Rtv)));
		return format != rhi::Format::Unknown ? format : rhi::Format::R16G16B16A16_Float;
	}
}

struct SunRaysPasses::Impl
{
	std::shared_ptr<Fixed> fixed;
	RF::DeclaredProgram<RaysPrograms> programs;
	std::shared_ptr<DescsSlot> descs;
	RF::DeclaredClientOf<const RaysState> client;
	// Made before the client, whose key reads it.
	RF::Observed<RaysSeen> observed{ "Effects11.Rays.Sources" };
	// What this frame's schedule holds, or null while the rays' client lags.
	std::shared_ptr<const RaysState> frameState;
	// Gathered by VolumetricRays and SunRays, latched by the commit of the registration the run holds.
	LatchData pending{};
	bool pendingVolumetric = false, pendingSun = false;
	std::uint32_t preparedFrame = UINT32_MAX;
	// Why a frame drew no rays.
	Util::ReasonLog frameReasons{ "[ORG] Effects11 rays" };

	/** @brief The run's values. */
	void Commit(const std::shared_ptr<const RaysState>& a_state)
	{
		const auto& shape = a_state->shape;
		const bool volumetric = pendingVolumetric && shape.volumetric;
		const bool sun = pendingSun && shape.sun;
		pendingVolumetric = pendingSun = false;
		if (!volumetric && !sun)
			return;
		const auto size = Util::RenderSize();
		const std::uint32_t halfWidth = (static_cast<std::uint32_t>(size.x) + 1) / 2, halfHeight = (static_cast<std::uint32_t>(size.y) + 1) / 2;
		LatchData data = pending;
		const auto width = static_cast<std::int32_t>(halfWidth), height = static_cast<std::int32_t>(halfHeight);
		data.vl = { width, height, width - 1, height - 1 };
		for (auto& pass : data.sun) {
			pass.uvScale = float2{ 1.0f, 1.0f };
			pass.uvMax = float2{ 1.0f, 1.0f };
			pass.invScreenWidth = 1.0f / size.x;
		}
		const auto& gate = *a_state->fixed->gate;
		a_state->fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, data);
		if (volumetric) {
			gate.OpenDraw(kVolumetricDraws);
			gate.OpenDispatch(kBlurH, Util::DivideRoundUp(halfWidth, kBlurGroupPixels), halfHeight);
			gate.OpenDispatch(kBlurV, halfWidth, Util::DivideRoundUp(halfHeight, kBlurGroupPixels));
		}
		if (sun)
			gate.OpenDraw(kSunDraws);
	}

	std::shared_ptr<const RaysState> MakeClient(const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		auto state = std::make_shared<RaysState>();
		state->shape = a_shape;
		state->fixed = fixed;
		const std::shared_ptr<const RaysState> shared = state;
		const auto& f = *fixed;
		const auto& p = *a_shape.programs;
		const auto sampler = Bind::Handle(f.linearSampler.Index());
		const auto depth = Bind::Published(a_shape.depth);
		const auto published = [](const std::string& a_id) { return a_id.empty() ? Bind::Unused() : Bind::Published(a_id); };
		const auto clouds = published(a_shape.cloudShadows);
		const auto vl = Bind::Latch(kVLOffset);

		AP::Builder builder(FrameAnchors::Anchor::PostComposite, kClientId, kOrder, f.latch, f.gate);
		// The half-size draws write every texel, so they load nothing. The last draw of each effect adds to kMAIN.
		if (a_shape.volumetric) {
			builder.Add(AP::Draw{ .name = "volumetric.raymarch",
				.program = p.raymarch,
				.bindings = { Bind::Shared(), sampler, depth, published(a_shape.shadowHeights), clouds },
				.target = AP::TextureOf(*f.vlScattering),
				.extraTargets = { AP::TextureOf(*f.vlDepth) },
				.load = rhi::LoadOp::DontCare,
				.gate = kVolumetricDraws });
			builder.Add(AP::Dispatch{ .name = "volumetric.blur-h",
				.program = p.blurH,
				.bindings = { Bind::Srv(*f.vlScattering), Bind::Srv(*f.vlDepth), Bind::Uav(*f.vlBlur), vl },
				.gate = kBlurH });
			builder.Add(AP::Dispatch{ .name = "volumetric.blur-v",
				.program = p.blurV,
				.bindings = { Bind::Srv(*f.vlBlur), Bind::Srv(*f.vlDepth), Bind::Uav(*f.vlScattering), vl },
				.gate = kBlurV });
			builder.Add(AP::Draw{ .name = "volumetric.apply",
				.program = p.apply,
				.bindings = { Bind::Shared(), Bind::Srv(*f.vlScattering), Bind::Srv(*f.vlDepth), vl, depth },
				.target = a_shape.main,
				.gate = kVolumetricDraws });
		}
		if (a_shape.sun) {
			struct Step
			{
				const char* name;
				std::shared_ptr<const RasterProgram> program;
				Bind rays;
				FrameAnchors::Texture target;
			};
			const auto a = AP::TextureOf(*f.sunA), b = AP::TextureOf(*f.sunB);
			const std::array<Step, kSunRaysPasses> steps{ {
				{ "sun.mask", p.sunMask, Bind::Unused(), a },
				{ "sun.blur-1", p.sunBlur, Bind::Srv(a), b },
				{ "sun.blur-2", p.sunBlur, Bind::Srv(b), a },
				{ "sun.blur-3", p.sunBlur, Bind::Srv(a), b },
				{ "sun.composite", p.sunComposite, Bind::Srv(b), a_shape.main },
			} };
			for (std::uint32_t i = 0; i < kSunRaysPasses; ++i) {
				const bool mask = i == 0, composite = i == kSunRaysPasses - 1;
				builder.Add(AP::Draw{ .name = steps[i].name,
					.program = steps[i].program,
					.bindings = { Bind::Shared(), sampler, steps[i].rays, Bind::Latch(SunOffset(i)), mask ? depth : Bind::Unused(), mask ? clouds : Bind::Unused() },
					.target = steps[i].target,
					.load = composite ? rhi::LoadOp::Load : rhi::LoadOp::DontCare,
					.gate = kSunDraws });
			}
		}
		a_client.id = kClientId;
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.passes = builder.TakeOrFatal(kName);
		a_client.registerResources = [shared](org::RenderGraph& a_graph) {
			const auto& fixedState = *shared->fixed;
			if (shared->shape.volumetric)
				for (const auto* texture : { &fixedState.vlScattering, &fixedState.vlBlur, &fixedState.vlDepth })
					(*texture)->Register(a_graph);
			if (shared->shape.sun)
				for (const auto* texture : { &fixedState.sunA, &fixedState.sunB })
					(*texture)->Register(a_graph);
		};
		// The newest registration's commit runs for the one the schedule holds (it taps by id), so it commits the held state.
		a_client.commit = [this](const FrameAnchors::Point&) {
			if (frameState)
				Commit(frameState);
		};
		logger::info("[ORG] Effects11 rays: client for the next revision (volumetric {}, sun {}, kMAIN format {}, terrain shadows {}, cloud shadows {})",
			a_shape.volumetric ? "on" : "off", a_shape.sun ? "on" : "off", static_cast<std::uint32_t>(p.mainFormat),
			a_shape.shadowHeights.empty() ? "off" : "on", a_shape.cloudShadows.empty() ? "off" : "on");
		return shared;
	}

	/** @brief No client while both effects are off or the inputs are missing. */
	std::optional<Shape> KeyFor(const RF::Inputs& a_in) const
	{
		const auto toggles = a_in.Get(globals::features::effects11.raysToggles);
		Shape shape;
		shape.volumetric = (toggles & Effects11::kVolumetricRaysBit) != 0;
		shape.sun = (toggles & (Effects11::kSunRaysBit | Effects11::kMoonRaysBit)) != 0;
		if (!shape.volumetric && !shape.sun)
			return std::nullopt;
		const auto* seen = observed.Get(a_in);
		if (!seen || seen->depth.empty())
			return std::nullopt;
		// kMAIN's slot is stable for the session.
		shape.main = FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN));
		if (!shape.main)
			return std::nullopt;
		shape.programs = programs.For(a_in);
		if (!shape.programs)
			return std::nullopt;
		shape.depth = seen->depth;
		shape.shadowHeights = seen->shadowHeights;
		shape.cloudShadows = seen->cloudShadows;
		return shape;
	}

	/** @brief A missing input is fatal. */
	static RaysSeen Observe()
	{
		RaysSeen now;
		if (!FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN)))
			Fatal("an input is missing: kMAIN has no slot");
		now.depth = SceneDepth::NotedId();
		if (now.depth.empty())
			Fatal("an input is missing: the scene depth at t17 is missing or not published");
		auto& terrainShadows = globals::features::terrainShadows;
		// Before a heightmap the shared constants turn terrain shadows off (EnableTerrainShadow), so the raymarch reads nothing.
		if (terrainShadows.loaded && TerrainShadowsPasses::Get().HasHeightmap())
			now.shadowHeights = TerrainShadowsPasses::kShadowHeightId;
		if (globals::features::cloudShadows.loaded)
			now.cloudShadows = CloudShadowsPasses::kOcclusionId;
		return now;
	}
};

SunRaysPasses::SunRaysPasses() = default;
SunRaysPasses::~SunRaysPasses() = default;

void SunRaysPasses::Setup()
{
	auto* host = BeginSetup();
	if (!host)
		return;
	auto& effects11 = globals::features::effects11;
	auto state = std::make_unique<Impl>();
	auto fixed = std::make_shared<Fixed>();
	fixed->latch = RenderGraph::MakeLatch("cs.e11-rays.latch", static_cast<std::uint32_t>(sizeof(LatchData)));
	fixed->gate = RenderGraph::RunGate::Create("cs.e11-rays.gate", kGateEntries);
	fixed->linearSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
	if (!fixed->linearSampler)
		Fatal("the sampler could not be made");

	// Declared textures keep their own memory, so Persistent. They are half the render size. A new size, or an effect turned on or off, is a
	// new version of the same slot.
	{
		const GraphResources::Options own{ .lifetime = GraphResources::Lifetime::Persistent };
		constexpr UINT kTarget = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		constexpr UINT kStorage = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		constexpr std::uint32_t kVolumetric = Effects11::kVolumetricRaysBit;
		constexpr std::uint32_t kSun = Effects11::kSunRaysBit | Effects11::kMoonRaysBit;
		// Each is one texel while its effect is off (the existence rule).
		const auto declare = [&](const char* a_name, std::uint32_t a_bits, DXGI_FORMAT a_format, UINT a_bind) {
			return RF::DeclareTexture2D(
				a_name, RF::RenderSized(CD3D11_TEXTURE2D_DESC(a_format, 1, 1, 1, 1, a_bind), 2), own,
				RF::ExistsWhen(RF::DependsOn(effects11.raysToggles),
					[a_bits](const RF::Inputs& a_in) { return (a_in.Get(globals::features::effects11.raysToggles) & a_bits) != 0; }));
		};
		fixed->vlScattering = declare("Effects11::VLTexA", kVolumetric, DXGI_FORMAT_R16_FLOAT, kTarget | kStorage);
		fixed->vlBlur = declare("Effects11::VLTexB", kVolumetric, DXGI_FORMAT_R16_FLOAT, kStorage);
		fixed->vlDepth = declare("Effects11::VLDepthHalf", kVolumetric, DXGI_FORMAT_R32_FLOAT, kTarget);
		fixed->sunA = declare("Effects11::SunRaysTexA", kSun, DXGI_FORMAT_R16_FLOAT, kTarget);
		fixed->sunB = declare("Effects11::SunRaysTexB", kSun, DXGI_FORMAT_R16_FLOAT, kTarget);
		for (const auto* texture : { &fixed->vlScattering, &fixed->vlBlur, &fixed->vlDepth, &fixed->sunA, &fixed->sunB }) {
			if (!*texture || !**texture)
				Fatal("the half-res textures could not be made");
		}
	}

	// kMAIN's format is fixed for the session, so only a shader cache clear builds the programs again.
	state->descs = std::make_shared<DescsSlot>();
	state->descs->Set(ResolveDescs());
	state->programs = RF::DeclareProgram("Effects11::Rays", RF::DependsOn(effects11.shaderCacheClears), [](const RF::Inputs& a_in) { return ProgramKey{ MainFormat(), a_in.Get(globals::features::effects11.shaderCacheClears) }; }, [device = org::host::Device(*host), descs = state->descs](const ProgramKey& a_key) { return BuildPrograms(device, *descs->Get(), a_key); });
	if (!state->programs)
		Fatal("the programs could not be built");
	state->fixed = fixed;

	auto* self = state.get();
	state->client = RF::DeclareClient<Shape, const RaysState>(kClientId, RF::DependsOn(effects11.raysToggles, effects11.shaderCacheClears, state->observed.Var()), [self](const RF::Inputs& a_in) { return self->KeyFor(a_in); }, [self](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) -> std::shared_ptr<const RaysState> { return self->MakeClient(a_shape, a_client); });
	impl = std::move(state);
	logger::info("[ORG] Effects11 rays run on the render graph; their textures, programs and client follow the frame revisions");
}

void SunRaysPasses::ResolveDefines()
{
	if (impl)
		impl->descs->Set(ResolveDescs());
}

void SunRaysPasses::PrepareFrame()
{
	const std::uint32_t frame = globals::state->frameCount;
	if (impl->preparedFrame == frame)
		return;
	impl->preparedFrame = frame;
	impl->pendingVolumetric = impl->pendingSun = false;

	impl->observed.Observe(Impl::Observe());
	const auto held = impl->client.Held(FrameAnchors::Anchor::PostComposite);
	if (held.Lagging() && !held.Placement().MayLag())
		Fatal(fmt::format("the stage will never hold the rays ({})", FrameAnchors::ReasonName(held.Reason())));
	impl->frameState = held.Shared();
	// Without a registration the client comes with the next revision.
	if (held.Reason() != FrameAnchors::Reason::Unregistered && !held.Placement().InStage())
		impl->frameReasons.Report("this frame draws no rays (no stage holds them)");
	else if (!impl->frameState)
		impl->frameReasons.Report("this frame draws no rays (the client lags behind a revision)");
}

void SunRaysPasses::VolumetricRays()
{
	if (!IsActive())
		return;
	PrepareFrame();
	// The registration the schedule holds can lag behind the settings.
	if (impl->frameState && impl->frameState->shape.volumetric)
		impl->pendingVolumetric = true;
}

void SunRaysPasses::SunRays(const std::array<Effects11::SunRaysData, kSunRaysPasses>& a_passes)
{
	if (!IsActive())
		return;
	PrepareFrame();
	if (impl->frameState && impl->frameState->shape.sun) {
		impl->pending.sun = a_passes;
		impl->pendingSun = true;
	}
}
