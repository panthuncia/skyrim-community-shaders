
#include "ScreenSpaceGIPasses.h"

#include "Deferred.h"
#include "Features/ScreenSpaceGI.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FileTexture.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"
#include "Utils/Game.h"

#include <Render/LatchBlock.h>
#include <Render/OwnedDescriptorBinding.h>
#include <Resources/ExternalTextureResource.h>

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	namespace AnchorPasses = RenderGraph::AnchorPasses;
	namespace Frame = RenderGraph::Frame;
	namespace Vars = RenderGraph::Frame::Vars;
	using AnchorPasses::Bind;

	constexpr const char* kClientId = "cs.ssgi";
	constexpr std::string_view kNoiseId = "SSGI::Noise";
	constexpr std::uint32_t kMips = 5;
	// Below Subsurface Scattering's keys (199-202): SSGI runs first.
	constexpr std::int32_t kOrderFirst = 100;

	/** @brief In the order they run. Also each step's run gate entry. */
	enum Step : std::uint32_t
	{
		kPrefilterDepths,
		kRadianceDisocc,
		kPrefilterRadiance,
		kPrefilterNormal,
		kGi,
		kBlur,
		kUpsample,
		kSteps
	};

	struct StepInfo
	{
		const char* name;
		const char* source;
		std::uint32_t views;  // SRV and UAV entries after the SHARED, latch and sampler entries
	};

	constexpr std::array<StepInfo, kSteps> kStepInfo{ {
		{ "prefilter-depths", "ScreenSpaceGI/prefilterDepths.cs.hlsl", 1 + kMips },
		{ "radiance-disocc", "ScreenSpaceGI/radianceDisocc.cs.hlsl", 11 + 6 },
		{ "prefilter-radiance", "ScreenSpaceGI/prefilterRadiance.cs.hlsl", 1 + kMips },
		{ "prefilter-normal", "ScreenSpaceGI/prefilterNormal.cs.hlsl", 1 + kMips },
		{ "gi", "ScreenSpaceGI/gi.cs.hlsl", 10 + 6 },
		{ "blur", "ScreenSpaceGI/blur.cs.hlsl", 5 + 3 },
		{ "upsample", "ScreenSpaceGI/upsample.cs.hlsl", 5 + 4 },
	} };

	// The shared handles, the constants' handle, point and linear samplers, then the views.
	constexpr std::uint32_t kFixedWords = SharedConstants::kWords + 1 + 2;

	/** @brief One revision's shape settings. */
	struct Config
	{
		int resolutionMode = 0;
		bool enabled = false;
		bool gi = false;
		bool specular = false;
		bool temporal = false;
		bool blur = false;

		bool operator==(const Config&) const = default;

		bool FullRes() const { return resolutionMode == 0; }
		static Config For(const Frame::Inputs& a_in)
		{
			const auto& settings = globals::features::screenSpaceGI.settings;
			return { std::clamp(a_in.Get(settings.ResolutionMode), 0, 2), a_in.Get(settings.Enabled), a_in.Get(settings.EnableGI),
				a_in.Get(settings.EnableExperimentalSpecularGI), a_in.Get(settings.EnableTemporalDenoiser), a_in.Get(settings.EnableBlur) };
		}
	};

	/** @brief What the programs' defines come from. Enabled and blur add none. */
	struct ProgramConfig
	{
		int resolutionMode = 0;
		bool temporal = false;
		bool gi = false;
		bool specular = false;

		bool operator==(const ProgramConfig&) const = default;

		static ProgramConfig Of(const Config& a_config) { return { a_config.resolutionMode, a_config.temporal, a_config.gi, a_config.specular }; }
	};

	std::vector<std::pair<std::string, std::string>> StepDefines(Step a_step, const ProgramConfig& a_config)
	{
		std::vector<std::pair<std::string, std::string>> defines;
		if (a_step == kPrefilterDepths)
			defines.emplace_back("LINEAR_FILTER", "");
		if (a_config.resolutionMode == 1)
			defines.emplace_back("HALF_RES", "");
		if (a_config.resolutionMode == 2)
			defines.emplace_back("QUARTER_RES", "");
		if (a_config.temporal)
			defines.emplace_back("TEMPORAL_DENOISER", "");
		if (a_config.gi)
			defines.emplace_back("GI", "");
		if (a_config.specular)
			defines.emplace_back("GI_SPECULAR", "");
		return defines;
	}

	/** @brief The upsample only below full resolution. The blur is built always, since blur adds no define. */
	bool BuildsStep(const ProgramConfig& a_config, std::uint32_t a_step)
	{
		return !(a_step == kUpsample && a_config.resolutionMode == 0);
	}

	/** @brief Only gi.cs's GI path reads the prefiltered radiance. */
	bool UsesStep(const Config& a_config, std::uint32_t a_step)
	{
		return !(a_step == kBlur && !a_config.blur) && !(a_step == kUpsample && a_config.FullRes()) && !(a_step == kPrefilterRadiance && !a_config.gi);
	}

	/** @brief The chain's programs for one define set. Null where a step is not built. */
	struct ChainPrograms
	{
		std::array<std::shared_ptr<const ComputeProgram>, kSteps> steps;
	};

	/** @brief On the programs lane. Null, logged, on failure. */
	std::shared_ptr<const ChainPrograms> LoadPrograms(const ProgramConfig& a_config)
	{
		auto programs = std::make_shared<ChainPrograms>();
		for (std::uint32_t step = 0; step < kSteps; ++step) {
			if (!BuildsStep(a_config, step))
				continue;
			programs->steps[step] = RenderGraph::Programs::Load(ComputeProgram::Desc{ .source = kStepInfo[step].source,
				.constantWords = kFixedWords + kStepInfo[step].views,
				.defines = AnchorPasses::Defines(StepDefines(static_cast<Step>(step), a_config)) });
			if (!programs->steps[step]) {
				logger::error("[ORG] Screen Space GI: {} could not be built", kStepInfo[step].source);
				return nullptr;
			}
		}
		return programs;
	}

	/** @brief What the chain reads. */
	struct EngineInputs
	{
		FrameAnchors::Texture depth, main, normalRoughness, motionVectors, noise;

		bool operator==(const EngineInputs&) const = default;
		explicit operator bool() const { return depth && main && normalRoughness && motionVectors && noise; }
	};

	/** @brief a_main is Deferred's forward colour target. */
	EngineInputs InputsWith(const FrameAnchors::Texture& a_noise, std::uint32_t a_main)
	{
		EngineInputs inputs;
		// The final opaque depth, which DeferredPasses copies before its anchor.
		inputs.depth = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY));
		inputs.main = FrameAnchors::EngineTexture(FrameAnchors::Colour(a_main));
		inputs.normalRoughness = FrameAnchors::EngineTexture(FrameAnchors::Colour(NORMALROUGHNESS));
		inputs.motionVectors = FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGET::kMOTION_VECTOR));
		inputs.noise = a_noise;
		return inputs;
	}

	/** @brief The render size, which is the world's engine targets' size too. */
	Vars::Extent2D RenderSizeFor(const Frame::Inputs& a_in)
	{
		const auto size = a_in.Get(Vars::RenderSize());
		return { (std::max)(size.width, 1u), (std::max)(size.height, 1u) };
	}

	/** @brief The render size shifted down by the resolution mode, as INTERNAL_TEX_DIM in common.hlsli. */
	Vars::Extent2D InternalSize(const Vars::Extent2D& a_render, int a_resolutionMode)
	{
		const auto shift = static_cast<std::uint32_t>(a_resolutionMode);
		return { (std::max)(a_render.width >> shift, 1u), (std::max)(a_render.height >> shift, 1u) };
	}

	constexpr Vars::Extent2D kTexel{ 1, 1 };
	/** @brief The extent of a declared texture of kMips mips while it does not exist: one texel at its last mip. */
	constexpr Vars::Extent2D kSmallestMipped{ 1u << (kMips - 1), 1u << (kMips - 1) };

	/**
	* @brief Whether the declared radiance chain holds a_config's content. A declared texture's mip count is fixed, so a render size
	* too small for kMips levels (a minimized window) uses a transient of the registration in its place.
	*/
	bool RadianceDeclared(const Config& a_config, const Vars::Extent2D& a_internal)
	{
		return a_config.enabled && a_config.gi && Util::MipChainLength(a_internal.width, a_internal.height, kMips) == kMips;
	}

	D3D11_TEXTURE2D_DESC TextureDesc(DXGI_FORMAT a_format, UINT a_mips, const Vars::Extent2D& a_size)
	{
		return { .Width = a_size.width,
			.Height = a_size.height,
			.MipLevels = a_mips,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
			.CPUAccessFlags = 0,
			.MiscFlags = 0 };
	}

	/** @brief The composite's inputs, and the order of their published ids. */
	enum Output : std::uint32_t
	{
		kAo,
		kY,
		kCoCg,
		kSpecular,
		kOutputs
	};

	struct OutputInfo
	{
		const char* name;         // the published texture
		const char* partnerName;  // its partner: the history below full resolution, and AO's history at it too
		const char* scratchName;  // the scratch at full resolution, a declared transient
		DXGI_FORMAT format;
		std::string_view id;
	};

	constexpr std::array<OutputInfo, kOutputs> kOutputInfo{ {
		// 8-bit history stalls the temporal AO blend.
		{ "SSGI::AO", "SSGI::AOPartner", "SSGI::AOScratch", DXGI_FORMAT_R16_UNORM, ScreenSpaceGIPasses::kAoId },
		{ "SSGI::IlY", "SSGI::IlYPartner", "SSGI::IlYScratch", DXGI_FORMAT_R16G16B16A16_FLOAT, ScreenSpaceGIPasses::kYId },
		{ "SSGI::IlCoCg", "SSGI::IlCoCgPartner", "SSGI::IlCoCgScratch", DXGI_FORMAT_R16G16_FLOAT, ScreenSpaceGIPasses::kCoCgId },
		{ "SSGI::GiSpecular", "SSGI::GiSpecularPartner", "SSGI::GiSpecularScratch", DXGI_FORMAT_R16G16B16A16_FLOAT, ScreenSpaceGIPasses::kSpecularId },
	} };

	/**
	* @brief Declared at setup and kept. A texture whose settings are off is one texel.
	*
	* At full resolution each published output is also the history, and the chain reprojects into a scratch, which the disocclusion pass
	* writes and GI reads. Below it the partner is the history and the upsample writes the output. AO's history is linear and its output is
	* resolved, so its partner is the history at every resolution, and GI writes the resolved output. The accumulation, the previous
	* geometry and the partners are InternalSize, the outputs and the scratch render size.
	* The radiance and the blur's inputs are declared too, since transients of the registration would get new descriptor slots with each
	* size, which NVIDIA's D3D12 driver does not follow (OpenRenderGraph/DriverWorkarounds.h).
	*/
	struct Fixed
	{
		Frame::DeclaredTexture2D accum, prevGeo;
		std::array<Frame::DeclaredTexture2D, kOutputs> outputs, partners, scratch;
		Frame::DeclaredTexture2D radianceTemp, radiance, yBlurInput, coCgBlurInput;
		std::shared_ptr<org::LatchBlock> latch;      // SSGICB, written by the commit each run
		std::shared_ptr<RenderGraph::RunGate> gate;  // one entry per step
		org::OwnedDescriptorBinding pointSampler, linearSampler;

		std::vector<const Frame::DeclaredTexture2D*> All() const
		{
			std::vector<const Frame::DeclaredTexture2D*> all{ &accum, &prevGeo, &radianceTemp, &radiance, &yBlurInput, &coCgBlurInput };
			for (std::uint32_t i = 0; i < kOutputs; ++i) {
				all.push_back(&outputs[i]);
				all.push_back(&partners[i]);
				all.push_back(&scratch[i]);
			}
			return all;
		}
	};

	/** @brief What the client is made for. There is none while SSGI is off or before its inputs are found. */
	struct Shape
	{
		Config config;
		Vars::Extent2D render{};
		std::shared_ptr<const ChainPrograms> programs;
		EngineInputs inputs;

		bool operator==(const Shape&) const = default;
	};

	using Texture = std::shared_ptr<GraphResources::Texture2D>;

	/** @brief One registration's textures: transients made at its size, and the roles of the declared ones. Null where its permutation has none. */
	struct GiState
	{
		Shape shape;
		std::shared_ptr<const Fixed> fixed;

		// Aliasable, made for this registration.
		Texture workingDepth, normal, accumScratch;
		// The radiance chain of a size the declared one does not hold (RadianceDeclared).
		Texture smallRadiance;
		// The mips the working depth (render size) and the normal and radiance chains (internal size) hold, and one-texel
		// targets for the prefilter writes past them, made only when that is under kMips.
		std::uint32_t depthMips = kMips, internalMips = kMips;
		Texture workingDepthPad, normalPad, radiancePad;
		const GraphResources::Texture2D *radianceTemp = nullptr, *radiance = nullptr, *yBlurInput = nullptr, *coCgBlurInput = nullptr;
		// Read by the next frame's disocclusion pass.
		const GraphResources::Texture2D *accum = nullptr, *prevGeo = nullptr, *ao = nullptr, *y = nullptr, *coCg = nullptr, *spec = nullptr;
		// Written by the disocclusion pass and, below full resolution, by the upsample.
		const GraphResources::Texture2D *aoScratch = nullptr, *yScratch = nullptr, *coCgScratch = nullptr, *specScratch = nullptr;
		// The resolved AO GI writes at full resolution. Below it the upsample resolves AO into its output.
		const GraphResources::Texture2D* aoResolved = nullptr;

		std::vector<const Texture*> Transients() const
		{
			return { &workingDepth, &normal, &accumScratch, &smallRadiance, &workingDepthPad, &normalPad, &radiancePad };
		}
	};

	/** @brief Handle 0 for an input the permutation does not touch. */
	Bind Srv(const FrameAnchors::Texture& a_texture) { return a_texture ? Bind::Srv(a_texture) : Bind::Unused(); }

	Bind Srv(const GraphResources::Texture2D* a_texture) { return a_texture ? Bind::Srv(*a_texture) : Bind::Unused(); }
	Bind Uav(const GraphResources::Texture2D* a_texture) { return a_texture ? Bind::Uav(*a_texture) : Bind::Unused(); }

	/** @brief The kMips prefilter outputs. Mips past a_mips write a_pad: the shaders' size guards leave them its one texel. */
	std::vector<Bind> UavMips(const GraphResources::Texture2D* a_texture, const GraphResources::Texture2D* a_pad, std::uint32_t a_mips)
	{
		std::vector<Bind> mips;
		for (std::uint32_t mip = 0; mip < kMips; ++mip) {
			if (!a_texture)
				mips.push_back(Bind::Unused());
			else
				mips.push_back(mip < a_mips ? Bind::Uav(*a_texture, mip) : Bind::Uav(*a_pad));
		}
		return mips;
	}

	/** @brief In the shader's list order after the fixed entries. */
	std::vector<Bind> StepBinds(const GiState& a_state, Step a_step)
	{
		const auto& s = a_state;
		const auto& in = s.shape.inputs;
		// With the blur, GI writes scratch that the blur reads, and the blur writes the history.
		const bool blur = s.shape.config.blur;
		const auto* yBlurInput = s.yBlurInput;
		const auto* coCgBlurInput = s.coCgBlurInput;
		std::vector<Bind> binds;
		const auto add = [&](std::vector<Bind> a_more) { binds.insert(binds.end(), a_more.begin(), a_more.end()); };
		switch (a_step) {
		case kPrefilterDepths:
			add({ Srv(in.depth) });
			add(UavMips(s.workingDepth.get(), s.workingDepthPad.get(), s.depthMips));
			break;
		case kRadianceDisocc:
			// The scene depth masks the sky out of the radiance.
			add({ Srv(in.main), Srv(s.workingDepth.get()), Srv(in.normalRoughness), Srv(s.prevGeo), Srv(in.motionVectors),
				Srv(s.accum), Srv(s.ao), Srv(s.y), Srv(s.coCg), Srv(s.spec), Srv(in.depth),
				Uav(s.radianceTemp), Uav(s.accumScratch.get()), Uav(s.aoScratch), Uav(s.yScratch),
				Uav(s.coCgScratch), Uav(s.specScratch) });
			break;
		case kPrefilterRadiance:
			add({ Srv(s.radianceTemp) });
			add(UavMips(s.radiance, s.radiancePad.get(), s.internalMips));
			break;
		case kPrefilterNormal:
			add({ Srv(in.normalRoughness) });
			add(UavMips(s.normal.get(), s.normalPad.get(), s.internalMips));
			break;
		case kGi:
			add({ Srv(s.workingDepth.get()), Srv(in.normalRoughness), Srv(s.radiance), Srv(in.noise), Srv(s.accumScratch.get()),
				Srv(s.yScratch), Srv(s.coCgScratch), Srv(s.specScratch), Srv(s.normal.get()), Srv(s.aoScratch),
				Uav(s.ao), Uav(blur ? yBlurInput : s.y), Uav(blur ? coCgBlurInput : s.coCg), Uav(s.spec),
				Uav(s.prevGeo), Uav(s.aoResolved) });
			break;
		case kBlur:
			add({ Srv(s.workingDepth.get()), Srv(in.normalRoughness), Srv(s.accumScratch.get()), Srv(yBlurInput),
				Srv(coCgBlurInput), Uav(s.accum), Uav(s.y), Uav(s.coCg) });
			break;
		case kUpsample:
			add({ Srv(s.workingDepth.get()), Srv(s.ao), Srv(s.y), Srv(s.coCg), Srv(s.spec),
				Uav(s.aoScratch), Uav(s.yScratch), Uav(s.coCgScratch), Uav(s.specScratch) });
			break;
		}
		return binds;
	}

	Texture MakeTransient(DXGI_FORMAT a_format, UINT a_mips, const char* a_name, const Vars::Extent2D& a_size)
	{
		return std::make_shared<GraphResources::Texture2D>(TextureDesc(a_format, a_mips, a_size), a_name, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient });
	}

	std::function<void(org::RenderGraph&)> Registrar(std::shared_ptr<const GiState> a_state)
	{
		return [a_state](org::RenderGraph& a_graph) {
			for (const auto* texture : a_state->fixed->All())
				(*texture)->Register(a_graph);
			for (const auto* texture : a_state->Transients())
				if (*texture)
					(*texture)->Register(a_graph);
		};
	}
}

struct ScreenSpaceGIPasses::Impl
{
	std::shared_ptr<const Fixed> fixed;
	Frame::DeclaredProgram<ChainPrograms> programs;
	Frame::DeclaredClient client;
	std::unique_ptr<GraphResources::Texture2D> noiseTexture;
	FrameAnchors::Texture noise;
	// Deferred's forward colour target, once a world frame's StartDeferred captured it.
	Frame::Observed<std::uint32_t> forwardMain{ "ScreenSpaceGI.ForwardMain" };
	// The snapshot's map menu is open over a flat world map. SSGI is off while it is.
	Frame::Observed<bool> flatWorldMap{ "ScreenSpaceGI.FlatWorldMap" };
	Frame::TemporalHistory history;
	std::optional<Frame::TemporalHistory::Key> committedHistory;  // the last commit's, until its stage is submitted
	// Set by the first Prepass.
	bool frameReady = false;

	std::optional<Shape> KeyFor(const Frame::Inputs& a_in) const
	{
		Shape shape;
		const auto config = Config::For(a_in);
		// Off, or no inputs yet: no client (the anchors take none without passes), and the outputs read their zero birth.
		const auto* seenMain = forwardMain.Get(a_in);
		const auto* flatMap = flatWorldMap.Get(a_in);
		if (!config.enabled || !seenMain || (flatMap && *flatMap))
			return std::nullopt;
		auto inputs = InputsWith(noise, *seenMain);
		if (!inputs)
			return std::nullopt;
		shape.config = config;
		shape.render = RenderSizeFor(a_in);
		shape.programs = programs.For(a_in);
		shape.inputs = std::move(inputs);
		return shape;
	}

	bool MakeClient(const Shape& a_shape, FrameAnchors::ClientDesc& a_client)
	{
		auto state = std::make_shared<GiState>();
		state->shape = a_shape;
		state->fixed = fixed;
		const auto& config = a_shape.config;

		const auto& history = config.FullRes() ? fixed->outputs : fixed->partners;
		const auto& scratch = config.FullRes() ? fixed->scratch : fixed->outputs;
		state->accum = fixed->accum.Get();
		state->prevGeo = fixed->prevGeo.Get();
		state->ao = fixed->partners[kAo].Get();
		if (config.FullRes())
			state->aoResolved = fixed->outputs[kAo].Get();
		state->y = history[kY].Get();
		state->coCg = history[kCoCg].Get();
		state->aoScratch = scratch[kAo].Get();
		state->yScratch = scratch[kY].Get();
		state->coCgScratch = scratch[kCoCg].Get();
		if (config.specular) {
			state->spec = history[kSpecular].Get();
			state->specScratch = scratch[kSpecular].Get();
		}
		// The working depth's mip 0 is the full-resolution depth (the depth prefilter runs at full resolution). Everything
		// else the chain makes is internal size.
		const auto& render = a_shape.render;
		const auto internal = InternalSize(render, config.resolutionMode);
		// A minimized window can shrink the display below kMips levels.
		state->depthMips = Util::MipChainLength(render.width, render.height, kMips);
		state->internalMips = Util::MipChainLength(internal.width, internal.height, kMips);
		state->workingDepth = MakeTransient(DXGI_FORMAT_R16_FLOAT, state->depthMips, "SSGI::WorkingDepth", render);
		state->normal = MakeTransient(DXGI_FORMAT_R8G8_UNORM, state->internalMips, "SSGI::Normal", internal);
		if (RadianceDeclared(config, internal)) {
			state->radiance = fixed->radiance.Get();
		} else if (config.gi) {
			state->smallRadiance = MakeTransient(DXGI_FORMAT_R11G11B10_FLOAT, state->internalMips, "SSGI::SmallRadiance", internal);
			state->radiance = state->smallRadiance.get();
		}
		if (state->depthMips < kMips)
			state->workingDepthPad = MakeTransient(DXGI_FORMAT_R16_FLOAT, 1, "SSGI::WorkingDepthPad", kTexel);
		if (state->internalMips < kMips) {
			state->normalPad = MakeTransient(DXGI_FORMAT_R8G8_UNORM, 1, "SSGI::NormalPad", kTexel);
			if (config.gi)
				state->radiancePad = MakeTransient(DXGI_FORMAT_R11G11B10_FLOAT, 1, "SSGI::RadiancePad", kTexel);
		}
		state->radianceTemp = fixed->radianceTemp.Get();
		state->accumScratch = MakeTransient(DXGI_FORMAT_R8_UNORM, 1, "SSGI::AccumFramesScratch", internal);
		if (config.blur) {
			state->yBlurInput = fixed->yBlurInput.Get();
			state->coCgBlurInput = fixed->coCgBlurInput.Get();
		}

		AnchorPasses::Builder builder(FrameAnchors::Anchor::DeferredPasses, kClientId, kOrderFirst, fixed->latch, fixed->gate);
		for (std::uint32_t step = 0; step < kSteps; ++step) {
			if (!UsesStep(config, step))
				continue;
			std::vector<Bind> binds{ Bind::Shared(), Bind::Constants(0), Bind::Handle(fixed->pointSampler.Index()), Bind::Handle(fixed->linearSampler.Index()) };
			for (auto& bind : StepBinds(*state, static_cast<Step>(step)))
				binds.push_back(std::move(bind));
			builder.Add(AnchorPasses::Dispatch{ .name = kStepInfo[step].name, .program = a_shape.programs->steps[step], .bindings = std::move(binds), .gate = step });
		}
		// Without the blur, the next frame reads counts the disocclusion pass cannot write in place.
		if (!config.blur)
			builder.Add(AnchorPasses::CopyOf("keep-accumulation", *state->accumScratch, *state->accum, internal.width, internal.height));
		a_client.id = kClientId;
		a_client.passes = builder.TakeOrFatal("Screen Space GI");
		a_client.sharedConstants = builder.ReadsSharedConstants();
		a_client.registerResources = Registrar(state);
		a_client.commit = [this, state](const FrameAnchors::Point&) { Commit(*state); };
		a_client.executed = [this](const FrameAnchors::Point&) {
			if (const auto key = std::exchange(committedHistory, std::nullopt))
				this->history.Written(*key);
		};
		a_client.active = [this] { return frameReady; };
		logger::info("[ORG] Screen Space GI: a client for the next revision (render {}x{}, internal textures {}x{}, resolution mode {}, GI {}, specular {}, temporal {}, blur {})",
			render.width, render.height, internal.width, internal.height, config.resolutionMode, config.gi, config.specular, config.temporal, config.blur);
		return true;
	}

	/** @brief This frame's constants and group counts. A frame whose history does not fit accumulates nothing. */
	void Commit(const GiState& a_state)
	{
		const auto& adopted = Frame::Revision::Adopted();
		auto& feature = globals::features::screenSpaceGI;
		committedHistory.reset();

		// The shaders size the internal textures from FrameDim (INTERNAL_TEX_DIM), so it must be exactly the size they were made at.
		const auto& shape = a_state.shape;
		const float2 texDim{ static_cast<float>(shape.render.width), static_cast<float>(shape.render.height) };
		const auto extent = adopted.Extent(fixed->outputs[kY]);
		const std::array<uint, 2> full{ extent[0], extent[1] };
		const Frame::TemporalHistory::Key historyKey{ full[0], full[1] };
		const auto constants = feature.BuildConstants(texDim, float2{ static_cast<float>(full[0]), static_cast<float>(full[1]) }, history.Valid(historyKey));
		committedHistory = historyKey;
		fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, constants);
		const auto shift = static_cast<uint>(shape.config.resolutionMode);
		const std::array<uint, 2> internal{ full[0] >> shift, full[1] >> shift };
		const auto open = [&](Step a_step, const std::array<uint, 2>& a_size, uint a_tile) {
			if (UsesStep(shape.config, a_step))
				fixed->gate->OpenDispatch(a_step, Util::DivideRoundUp(a_size[0], a_tile), Util::DivideRoundUp(a_size[1], a_tile));
		};
		open(kPrefilterDepths, full, 16);
		open(kRadianceDisocc, internal, 8);
		open(kPrefilterRadiance, internal, 16);
		open(kPrefilterNormal, internal, 16);
		open(kGi, internal, 8);
		open(kBlur, internal, 8);
		open(kUpsample, full, 8);
	}
};

ScreenSpaceGIPasses::ScreenSpaceGIPasses() = default;
ScreenSpaceGIPasses::~ScreenSpaceGIPasses() = default;

void ScreenSpaceGIPasses::Setup()
try {
	if (!BeginSetup())
		return;
	using Frame::DependsOn;
	const auto& feature = globals::features::screenSpaceGI;
	const auto& s = feature.settings;
	auto fixed = std::make_shared<Fixed>();
	fixed->pointSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointClamp);
	fixed->linearSampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
	fixed->latch = RenderGraph::MakeLatch("cs.ssgi.latch", static_cast<std::uint32_t>(sizeof(ScreenSpaceGI::SSGICB)));
	fixed->gate = RenderGraph::RunGate::Create("cs.ssgi.gate", kSteps);

	// What Config::For and RenderSizeFor read.
	const auto shapeInputs = DependsOn(Vars::RenderSize(), s.Enabled, s.EnableGI, s.EnableExperimentalSpecularGI, s.ResolutionMode, s.EnableTemporalDenoiser, s.EnableBlur);

	// A partner exists only below full resolution, where it is the history. AO's partner always exists.
	// a_internal: the texture holds the chain's internal-size content (InternalSize). Otherwise it is render size.
	const auto declareHistory = [&](const char* a_name, DXGI_FORMAT a_format, bool a_specular, bool a_partner, bool a_internal) {
		auto dependencies = shapeInputs;
		dependencies.push_back(Frame::DependencyOf(feature.historyResets));
		const GraphResources::Options options{ .lifetime = GraphResources::Lifetime::History, .birth = Frame::Birth::Zero() };
		return Frame::DeclareTexture2D(
			a_name, std::move(dependencies),
			[=](const Frame::Inputs& a_in) {
				const auto config = Config::For(a_in);
				const auto render = RenderSizeFor(a_in);
				if (!config.enabled || (a_specular && !config.specular) || (a_partner && config.FullRes()))
					return TextureDesc(a_format, 1, kTexel);
				return TextureDesc(a_format, 1, a_internal ? InternalSize(render, config.resolutionMode) : render);
			},
			options,
			// A new configuration or reset count renews the history at the same size.
			[&feature](const Frame::Inputs& a_in) -> std::uint64_t {
				const auto config = Config::For(a_in);
				std::uint64_t key = a_in.Get(feature.historyResets);
				key = key * 31u + static_cast<std::uint64_t>(config.resolutionMode);
				for (const bool on : { config.enabled, config.gi, config.specular, config.temporal, config.blur })
					key = key * 2u + on;
				return key;
			});
	};
	// a_size: the extent from the configuration, the render size and the internal size.
	const auto declareTransient = [&](const char* a_name, DXGI_FORMAT a_format, UINT a_mips, auto a_size) {
		return Frame::DeclareTexture2D(
			a_name, shapeInputs,
			[=](const Frame::Inputs& a_in) {
				const auto config = Config::For(a_in);
				const auto render = RenderSizeFor(a_in);
				return TextureDesc(a_format, a_mips, a_size(config, render, InternalSize(render, config.resolutionMode)));
			},
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient });
	};
	using Extent = Vars::Extent2D;
	const auto blurInput = [](const Config& a_config, const Extent&, const Extent& a_internal) { return a_config.enabled && a_config.blur ? a_internal : kTexel; };
	fixed->radianceTemp = declareTransient("SSGI::RadianceTemp", DXGI_FORMAT_R11G11B10_FLOAT, 1,
		[](const Config& a_config, const Extent&, const Extent& a_internal) { return a_config.enabled ? a_internal : kTexel; });
	fixed->yBlurInput = declareTransient("SSGI::IlYBlurInput", DXGI_FORMAT_R16G16B16A16_FLOAT, 1, blurInput);
	fixed->coCgBlurInput = declareTransient("SSGI::IlCoCgBlurInput", DXGI_FORMAT_R16G16_FLOAT, 1, blurInput);
	fixed->radiance = declareTransient("SSGI::Radiance", DXGI_FORMAT_R11G11B10_FLOAT, kMips,
		[](const Config& a_config, const Extent&, const Extent& a_internal) { return RadianceDeclared(a_config, a_internal) ? a_internal : kSmallestMipped; });
	fixed->accum = declareHistory("SSGI::AccumFrames", DXGI_FORMAT_R8_UNORM, false, false, true);
	fixed->prevGeo = declareHistory("SSGI::PrevGeo", DXGI_FORMAT_R11G11B10_FLOAT, false, false, true);
	for (std::uint32_t i = 0; i < kOutputs; ++i) {
		const auto& info = kOutputInfo[i];
		const bool specular = i == kSpecular;
		fixed->outputs[i] = declareHistory(info.name, info.format, specular, false, false);
		fixed->partners[i] = declareHistory(info.partnerName, info.format, specular, i != kAo, true);
		fixed->scratch[i] = declareTransient(info.scratchName, info.format, 1, [specular](const Config& a_config, const Extent& a_render, const Extent&) {
			return a_config.enabled && a_config.FullRes() && (!specular || a_config.specular) ? a_render : kTexel;
		});
	}

	auto next = std::make_unique<Impl>();
	next->fixed = fixed;
	next->noiseTexture = RenderGraph::PublishFileTexture("Data\\Shaders\\ScreenSpaceGI\\fast_2uges.dds", kNoiseId);
	next->noise = AnchorPasses::TextureOf(*next->noiseTexture);
	next->programs = Frame::DeclareProgram(
		"ScreenSpaceGI::Chain", DependsOn(s.ResolutionMode, s.Enabled, s.EnableGI, s.EnableExperimentalSpecularGI, s.EnableTemporalDenoiser, s.EnableBlur),
		[](const Frame::Inputs& a_in) { return ProgramConfig::Of(Config::For(a_in)); }, LoadPrograms);
	auto* self = next.get();
	auto clientInputs = shapeInputs;
	clientInputs.push_back(Frame::DependencyOf(Vars::DisplaySize()));
	clientInputs.push_back(Frame::DependencyOf(next->forwardMain.Var()));
	clientInputs.push_back(Frame::DependencyOf(next->flatWorldMap.Var()));
	next->client = Frame::DeclareClient<Shape>(
		kClientId, std::move(clientInputs), [self](const Frame::Inputs& a_in) { return self->KeyFor(a_in); },
		[self](const Shape& a_shape, FrameAnchors::ClientDesc& a_client) { return self->MakeClient(a_shape, a_client); });
	for (std::uint32_t i = 0; i < kOutputs; ++i)
		PublishedResources::Publish(kOutputInfo[i].id, *fixed->outputs[i]);
	impl = std::move(next);
	const auto config = Config::For(Frame::Inputs(nullptr));
	const auto render = RenderSizeFor(Frame::Inputs(nullptr));
	logger::info(
		"[ORG] Screen Space GI runs on the render graph ({}x{}, {}, resolution mode {}, blur {}); its textures, programs and client "
		"follow the frame revisions",
		render.width, render.height, config.enabled ? "on" : "off", config.resolutionMode, config.blur);
} catch (const std::exception& e) {
	Fatal(fmt::format("setup threw: {}", e.what()));
}

void ScreenSpaceGIPasses::Prepass()
{
	if (!IsActive())
		return;
	// A loading screen or shader reload asked for a history reset: the next revision makes new versions of the history, born zero.
	auto& feature = globals::features::screenSpaceGI;
	bool reset = feature.queuedResetHistory.exchange(false);
	// Opening a flat world map turns SSGI off, and its reset makes the outputs zero.
	const auto& snapshot = Snapshot::Current();
	const bool flatMap = snapshot && snapshot->menus.map && globals::state->flatWorldMapLoaded;
	if (impl->flatWorldMap.Observe(flatMap) && flatMap)
		reset = true;
	if (reset) {
		// The old versions are used until then.
		impl->history.Clear();
		feature.historyResets = feature.historyResets.Get() + 1u;
	}
	// Deferred names its forward target in StartDeferred; kFRAMEBUFFER (0) means no world frame captured one yet.
	const auto main = globals::deferred ? static_cast<std::uint32_t>(globals::deferred->forwardRenderTargets[0]) : 0u;
	if (!InputsWith(impl->noise, main ? main : static_cast<std::uint32_t>(RE::RENDER_TARGET::kMAIN)))
		Fatal("an input has no slot or could not be imported");
	if (main)
		impl->forwardMain.Observe(main);
	impl->frameReady = true;
}
