// A pass for each step of RenderWorldPostProcess (SE 100430 / AE 107148), in the engine's order. NativePost.cpp stages them.
// The chain works in place on two images: kMAIN before the tonemap and the final target after it. An effect that cannot write the image it reads
// draws into a scratch target, and a copy puts the result back. So a missing effect leaves the image as the step before it left it.

#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "Deferred.h"
#include "EnginePorts/Constants/EngineConstants.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/StepSource.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "EnginePorts/Targets/DisplayFill.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "EnginePorts/UiTargets.h"
#include "Features/PostProcessing.h"
#include "Features/PostProcessing/PostProcessingPasses.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RasterProgram.h"
#include "SceneRenderer/EngineAccess/Family/EngineDrawFamily.h"
#include "State.h"

#include <OpenRenderGraph/Host/HostOptions.h>
#include <rhi_helpers.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::ImageSpace
{
	namespace
	{
		constexpr std::array<PostPart, 3> kChainParts{ PostPart::Composites, PostPart::Hdr, PostPart::Final };
	}

	/**
	* @brief TAA and the depth of field cannot write the image they read. Direct, they draw into the LDR scratch and a copy puts it back. Routed, the
	* tonemap draws into the scratch, and the first of them reads that into the final target. A build holds one routing of the tonemap and TAA. The
	* direct depth of field is in both, since only a frame's first composite can be routed.
	*/
	namespace ChainRoute
	{
		namespace
		{
			constexpr std::uint8_t kAny = 0;
			constexpr std::uint8_t kDirect = 1;
			constexpr std::uint8_t kRouted = 2;
			constexpr std::uint8_t kDofRouted = 3;  // only in a routed build without TAA
		}
	}

	namespace
	{
		std::string ChainGroupName(std::uint8_t a_group)
		{
			using namespace ChainGroup;
			if (a_group >= kPreSlot && a_group < kLdrSlot)
				return fmt::format("slot {} before the tonemap", a_group - kPreSlot);
			if (a_group >= kLdrSlot && a_group < kHdrCopy)
				return fmt::format("slot {} after the tonemap", a_group - kLdrSlot + 3);
			if (a_group >= kBloom && a_group < kTonemap)
				return fmt::format("bloom radius index {}", a_group - kBloom);
			switch (a_group) {
			case kComposite:
				return "the VL composite";
			case kHdrCopy:
				return "the HDR copy";
			case kHdr:
				return "the HDR effect";
			case kHdrLum:
				return "the last luminance level";
			case kHdrAdapt:
				return "the light adaptation";
			case kTonemap:
				return "the tonemap";
			case kTonemapFade:
				return "the tonemap's fade form";
			case kTaa:
				return "TAA";
			case kScreenshot:
				return "the screenshot copy";
			case kCapture:
				return "the frozen background's copy";
			case kLensFlare:
				return "the lens flares";
			default:
				return fmt::format("group {}", a_group);
			}
		}

		struct Temporal
		{
			bool taa = false, taaWater = false;
		};

		/**
		* @brief The temporal steps that can run. The histories of the others are one texel, so no build may hold a pass that writes them. Without
		* Upscaling the game's setting decides, which nothing here follows.
		*/
		template <class Values>
		Temporal TemporalOf(const Values& a_values)
		{
			const auto shape = a_values.Get(Frame::Vars::EngineImageSpace());
			const bool taa = !globals::features::upscaling.loaded || a_values.Get(Frame::Vars::UpscaleMethod()) == Frame::Vars::Upscaler::TAA;
			return { .taa = taa, .taaWater = taa && shape.taaWater };
		}

		/** @brief None while the engine is not ready. */
		template <class Values>
		std::optional<ChainKey> ChainKeyOf(const Values& a_values)
		{
			const auto shape = ReadyShape(a_values);
			if (!shape || !IS().on)
				return std::nullopt;
			const auto temporal = TemporalOf(a_values);
			return ChainKey{ a_values.Get(Frame::Vars::DisplaySize()), Frame::Vars::WorldSize(a_values), Engine::UiTargets::With(a_values.Get(Frame::Vars::HdrEnabled())).hdr,
				shape->luminanceLevels, shape->effects, shape->states, temporal.taa, temporal.taaWater,
				Engine::Targets::DisplayFill::WorldAtDisplaySize(a_values) && a_values.Get(Frame::Vars::UpscaleMethod()) <= Frame::Vars::Upscaler::TAA,
				PostProcessingPasses::PostsScene(a_values) };
		}

		/** @brief a_target when the engine made it, else a_full. TAA's water targets exist only with bTAAWater at boot. */
		std::int32_t OwnedLike(std::int32_t a_target, std::int32_t a_full, const Frame::Inputs* a_in = ProgramInputs())
		{
			D3D11_TEXTURE2D_DESC desc{};
			return OwnedDescLike(a_target, desc, a_in) ? a_target : a_full;
		}

		/**
		* @brief The chain groups on for post fields read at Begin. Groups the engine can start later stay on. A group that is on but not drawn costs
		* nothing, as its passes are gated.
		*/
		std::array<bool, ChainGroup::kCount> ChainGroupsOn(const Frame::PostFields& a_post)
		{
			const auto& post = a_post;
			std::array<bool, ChainGroup::kCount> on{};
			on[ChainGroup::kComposite] = true;
			// On for the lights the frame sees, which Begin cannot know.
			on[ChainGroup::kLensFlare] = true;
			for (std::uint32_t slot = 0; slot < Slot::kCount; ++slot) {
				if (!(post.slots >> slot & 1u))
					continue;
				const bool ldr = post.ldr && Slot::AfterTonemap(slot);
				on[SlotGroup(slot, ldr)] = true;
			}
			on[ChainGroup::kHdrCopy] |= !post.hdr;
			on[ChainGroup::kHdr] |= post.hdr;
			on[ChainGroup::kBloom + (std::min)(post.bloom, std::uint8_t{ 6 })] |= post.hdr;
			on[ChainGroup::kTaa] |= post.taa;
			// A save can ask for it after Begin.
			on[ChainGroup::kScreenshot] = true;
			// The capture frame is only known at its own Begin, too late for a build.
			on[ChainGroup::kCapture] = true;
			// A background-freezing menu starts its radial blur in the capture frame itself.
			on[SlotGroup(Slot::kRadialBlur, post.ldr)] = true;
			// Refraction turns on when a refracting object is drawn.
			on[SlotGroup(Slot::kRefraction, false)] = true;
			// The tonemap form and the last luminance form are picked late, so both stay on. So does the game's tonemap while Effects11 owns it: a
			// frame that Effects11's chain lags draws it (Effects11::RenderTonemap).
			on[ChainGroup::kHdrLum] |= post.hdr;
			on[ChainGroup::kHdrAdapt] |= post.hdr;
			on[ChainGroup::kTonemap] |= post.hdr;
			on[ChainGroup::kTonemapFade] |= post.hdr;
			return on;
		}

		/**
		* @brief A key routes when the frame has TAA, or a depth of field after the tonemap, with the HDR effect and CS's tonemap. A frame uses the
		* routing its build holds.
		*/
		bool ChainRouted(const StepPart& a_part, const Frame::PostFields& a_post, bool a_key)
		{
			const bool ldrDof = a_post.ldr && (a_post.slots >> 3 & 1u);
			const bool wanted = (a_post.taa || ldrDof) && a_post.hdr && !a_post.effects11;
			if (a_key)
				return wanted;
			const auto& part = a_part;
			std::optional<bool> routed, direct;
			for (std::uint32_t entry = 0; entry < part.count && (!routed || !direct); ++entry) {
				if (part.route[entry] != ChainRoute::kDirect && part.route[entry] != ChainRoute::kRouted)
					continue;
				auto& known = part.route[entry] == ChainRoute::kRouted ? routed : direct;
				if (!known)
					known = FrameAnchors::DescribedBuildHasRow(part.rowBase + entry);
			}
			if (!routed || !direct)
				return wanted;
			return *routed && (wanted || !*direct);
		}

		/** @brief Variants picked late, such as the parities, are all on. TAA only gets the history that the described slot's parity selects. */
		void ChainRows(const StepPart& a_part, std::array<std::uint64_t, 4>& a_rows)
		{
			const auto& frame = Frame::Driver::Current();
			const bool key = FrameAnchors::DescribingKey();
			auto on = ChainGroupsOn(frame.post);
			// The world map's passes and the full-screen blur stay in every build, so opening the map or a menu that blurs the world asks for none.
			// The map's passes only use textures the stage always has. The blur adds two of its own, which can share the memory of other transients.
			if (key) {
				on[SlotGroup(Slot::kWorldMap, false)] = true;
				on[SlotGroup(Slot::kFullScreenBlur, frame.post.ldr)] = true;
			}
			const auto& part = a_part;
			const bool routed = ChainRouted(part, frame.post, key);
			for (std::uint32_t entry = 0; entry < part.count; ++entry) {
				const auto group = part.group[entry];
				if (!on[group])
					continue;
				const auto route = part.route[entry];
				if (route == ChainRoute::kDofRouted ? !routed || frame.post.taa : route != ChainRoute::kAny && (route == ChainRoute::kRouted) != routed)
					continue;
				// A frame slot writes one history and reads the other.
				if (group == ChainGroup::kTaa && !key && !part.copy[entry] && Variant::HighParity(part.keys[entry].variant) != FrameAnchors::DescribedParity())
					continue;
				const auto row = part.rowBase + entry;
				if (row < 256)
					a_rows[row / 64] |= 1ull << (row % 64);
			}
		}

		/**
		* @brief A transient of the engine target's size in the build's revision and its RTV format, so a texel copy works. Fatal when it cannot be
		* made.
		*/
		void MakeTransientLike(OwnedTarget& a_out, std::int32_t a_like, std::string_view a_name)
		{
			const auto index = a_like;
			const auto import = ImportOf(ImportOfName(index));
			if (!import || !import.Width() || !import.Height())
				RenderGraph::Fatal("ImageSpace", fmt::format("the texture {} is made like target {}, which has no import", a_name, index));
			D3D11_RENDER_TARGET_VIEW_DESC view{};
			if (index & kHdrSceneOutput)
				view.Format = Engine::UiTargets::With(true).sceneFormat;
			else if (auto* rtv = REX::W32::AsReal(globals::game::renderer->GetRuntimeData().renderTargets[IndexOfName(index)].RTV))
				rtv->GetDesc(&view);
			else
				RenderGraph::Fatal("ImageSpace", fmt::format("the texture {} is made like target {}, which has no RTV", a_name, index));
			D3D11_TEXTURE2D_DESC desc{};
			std::tie(desc.Width, desc.Height) = StepOutputExtent(StepTexture::Engine(index), import);
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = view.Format;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
			// A texel copy needs texels of the same size.
			const auto bytes = rhi::FormatByteSize(rhi::helpers::ToRHI(view.Format));
			if (!bytes || bytes != rhi::FormatByteSize(import.Format()))
				RenderGraph::Fatal("ImageSpace", fmt::format("{}: target {}'s view format {} and its import's format {} differ in size; no copy between them",
													 a_name, index, static_cast<std::uint32_t>(view.Format), static_cast<std::uint32_t>(import.Format())));
			MakeTransient(a_out, desc, a_name);
			a_out.format = RtvFormatOf(index, import);
		}

		/**
		* @brief Render thread. Null while the build's revision has no program: the build is then dropped, and the next revision makes it again
		* (StepGroup::For).
		*/
		std::shared_ptr<const RasterProgram> CaptureProgram(rhi::Format a_format)
		{
			return SpecProgram(CapturePrograms(), a_format);
		}

		/** @brief A drawn step, or a copy (desc.name only). */
		struct ChainStep
		{
			std::uint8_t part = 0;
			std::uint8_t group = 0;
			StepKey key;
			StepDesc desc;
			bool final = false;    // it writes the scratch target, which its group's next copy puts back
			bool copy = false;     // a copy of the scratch target back into its image
			bool ldr = false;      // a copy back into the final target, else kMAIN
			bool capture = false;  // the frozen background's copy into kMENUBG
			bool through = false;  // the pass-through copy of a routed build (ChainRoute)
			std::uint8_t route = ChainRoute::kAny;
		};

		/**
		* @brief The post chain's steps for a build, in the engine's order. Each Add appends one part of the chain. Part 0 is the composites
		* client's, part 1 the pre-tonemap client's and part 2 the final client's (kChainParts).
		*/
		class ChainStepList
		{
		public:
			ChainStepList(const ChainSteps& a_chain, const ChainKey& a_key) :
				chain(a_chain), key(a_key), kFinal(a_key.Final()) {}

			/** @brief Part 0. */
			void AddLensFlares()
			{
				// SE 100274, before the composites. The visibility pass writes a texel per light. One sprite pass draws all the frame's sprites
				// additively into kMAIN, each from its own latch record (StageLensFlareSprite).
				{
					// The visibility pass writes one channel of kLENSFLAREVIS a frame, in turn (write mode 5 + c). The sprites weigh the channels by
					// how many frames in a row their flare was seen.
					for (std::uint16_t c = 0; c < 4; ++c) {
						StepDesc v{ .name = fmt::format("lensflare.visibility.c{}", c), .output = Engine(T::kLENSFLAREVIS), .blend = PackBlend(0, 0, 5u + c, 0) };
						v.inputs[0] = mainDepth;
						v.samplers[0] = kPoint;
						Add(0, ChainGroup::kLensFlare, WorldScope::LensFlare, E::ISLensFlareVisibility, c, std::move(v));
					}
					// The sprite texture is clamped and trilinear (BSLensFlare's constructor). t1 is read by Load.
					StepDesc s{ .name = "lensflare.sprites", .output = Engine(T::kMAIN), .blend = PackBlend(5, 0, 2, 0), .latched = 0b01 };
					s.inputs[1] = Engine(T::kLENSFLAREVIS);
					s.samplers[0] = { 0, 2 };
					Add(0, ChainGroup::kLensFlare, WorldScope::LensFlare, E::ISLensFlare, 0, std::move(s));
				}
			}

			/** @brief Part 0. */
			void AddComposites()
			{
				// AE 107213, at the render size. t0 is the VL of the frame's parity.
				for (std::uint16_t p = 0; p < 2; ++p) {
					StepDesc d{ .name = fmt::format("composite.vl.p{}", p), .output = Engine(T::kMAIN), .blend = PackBlend(5, 0, 2, 0), .area = StepArea::Render };
					d.inputs[0] = Engine(T::kIMAGESPACE_VOLUMETRIC_LIGHTING + p);
					d.samplers[0] = kLinear;
					Add(0, ChainGroup::kComposite, WorldScope::Composite, E::ISCompositeVolumetricLighting, p, std::move(d));
				}
			}

			/** @brief Part 1. */
			void AddPreTonemapSlots()
			{
				Single(1, Slot::kWorldMap, false, E::ISWorldMap, "worldmap", kLinear, displayDepth, kPoint, StepArea::Render);
				Single(1, Slot::kWorldMap, false, E::ISWorldMapNoSkyBlur, "worldmap.nosky", kLinear, displayDepth, kPoint, StepArea::Render);
				SlotCopy(1, Slot::kWorldMap, false, "worldmap");
				Single(1, Slot::kRefraction, false, E::ISRefraction, "refraction", kLinear, Engine(T::kREFRACTION_NORMALS), kPoint, StepArea::Render);
				SlotCopy(1, Slot::kRefraction, false, "refraction");
				if (key.refractionDirect) {
					// Refraction writes every texel, so from kMAIN it needs no scratch target.
					StepDesc d{ .name = "refraction.direct", .output = displayMain, .area = StepArea::Render };
					d.inputs[0] = Engine(T::kMAIN);
					d.samplers[0] = kLinear;
					d.inputs[1] = Engine(T::kREFRACTION_NORMALS);
					d.samplers[1] = kPoint;
					Add(1, SlotGroup(Slot::kRefraction, false), WorldScope::PreSlot, E::ISRefraction, Variant::kRefractionDirect, std::move(d));
				}
				Single(1, Slot::kFxaa, false, E::ISFXAA, "fxaa", kLinear);
				SlotCopy(1, Slot::kFxaa, false, "fxaa");
				Dof(1, false);
				Radial(1, false);
				FullBlur(1, false);
				GetHit(1, false);
			}

			/** @brief Part 1. */
			void AddHdrCopy()
			{
				// For the HDR switch 513463 / 391301 off.
				{
					StepDesc d{ .name = "hdr.copy", .output = Engine(kFinal), .area = StepArea::Render };
					d.inputs[0] = displayMain;
					Add(1, ChainGroup::kHdrCopy, WorldScope::HdrCopy, E::ISCopy, 0, std::move(d));
				}
			}

			/** @brief Part 1. */
			void AddHdr()
			{
				// The luminance targets stay the engine's because DCLF's character light reads them.
				{
					StepDesc d{ .name = "hdr.downsample", .output = Engine(T::kHDR_DOWNSAMPLE0) };
					d.inputs[0] = displayMain;
					d.samplers[0] = kLinear;
					Add(1, ChainGroup::kHdr, WorldScope::Hdr, E::ISHDRDownSample4, 0, std::move(d));
				}
				const auto levels = key.levels;
				AddHdrSteps({}, levels, { .adapted = { Owned(chain.adapt[0]), Owned(chain.adapt[1]) }, .bloomSwap = Owned(chain.bloomSwap), .bloom = Owned(chain.bloom) },
					[&](const HdrStep& a_step, StepDesc a_desc) { Add(1, a_step.group, a_step.key.scope, a_step.key.effect, a_step.key.variant, std::move(a_desc)); });
			}

			/** @brief Part 2. */
			void AddTonemaps()
			{
				// t0 bloom, t1 kMAIN or the scene Post Processing left in chain.posted, t2 adapted luminance of the frame's parity.
				for (const bool posted : { false, true }) {
					if (posted && !key.posted)
						continue;
					for (const bool routed : { false, true })
						for (const bool fade : { false, true })
							for (std::uint16_t p = 0; p < 2; ++p) {
								StepDesc d{ .name = fmt::format("tonemap{}.p{}{}{}", fade ? ".fade" : "", p, routed ? ".taa" : "", posted ? ".posted" : ""),
									.output = routed ? Scratch(true) : Engine(kFinal),
									.area = StepArea::Render };
								d.inputs[0] = Owned(chain.bloom);
								d.inputs[1] = posted ? Owned(chain.posted) : displayMain;
								d.inputs[2] = Owned(chain.adapt[p]);
								d.samplers[0] = kLinear;
								d.samplers[2] = kLinear;
								Add(2, fade ? ChainGroup::kTonemapFade : ChainGroup::kTonemap, WorldScope::Tonemap, fade ? E::ISHDRTonemapBlendCinematicFade : E::ISHDRTonemapBlendCinematic,
									static_cast<std::uint16_t>(Variant::Tonemap(p) | (routed ? Variant::kTonemapRouted : 0) | (posted ? Variant::kTonemapPosted : 0)), std::move(d));
								steps.back().route = routed ? ChainRoute::kRouted : ChainRoute::kDirect;
							}
				}
			}

			/** @brief Part 2. */
			void AddTaa()
			{
				if (key.taa)
					AddTaaSteps();
				AddTaaThrough();
			}

			void AddTaaSteps()
			{
				// CS's history pair replaces kTEMPORAL_AA_ACCUMULATION_1/2. t2 motion vectors, t3 depth, t4 TAA mask, t5 the frame's normals target.
				// The water form (bTAAWater) replaces the world form.
				for (const bool routed : { false, true }) {
					for (const bool water : { false, true }) {
						if (water && !key.taaWater)
							continue;
						for (std::uint16_t h = 0; h < 2; ++h)
							for (std::uint16_t n = 0; n < 2; ++n) {
								StepDesc d{ .name = fmt::format("taa{}.h{}.n{}{}", water ? ".water" : "", h, n, routed ? ".routed" : ""),
									.output = routed ? Engine(kFinal) : Scratch(true),
									.output1 = Owned(chain.taaHistory[h]) };
								d.inputs[0] = routed ? Scratch(true) : Engine(kFinal);
								d.inputs[1] = Owned(chain.taaHistory[1 - h]);
								d.inputs[2] = Engine(T::kMOTION_VECTOR);
								d.inputs[3] = displayDepth;
								d.inputs[4] = Engine(T::kTEMPORAL_AA_MASK);
								d.inputs[5] = Engine(n ? T::kNORMAL_TAAMASK_SSRMASK_SWAP : T::kNORMAL_TAAMASK_SSRMASK);
								d.samplers[1] = kLinear;
								d.samplers[4] = kWrapPoint;
								d.samplers[5] = kWrapPoint;
								if (water) {
									// At history parity h the engine writes kTEMPORAL_AA_WATER_1 + h and reads the other, wrapped and linear.
									d.output2 = Owned(chain.taaWaterHistory[h]);
									d.inputs[6] = Owned(chain.taaWaterHistory[1 - h]);
									d.samplers[6] = { 3, 1 };
								}
								Add(2, ChainGroup::kTaa, WorldScope::Taa, water ? E::ISTemporalAA_Water : E::ISTemporalAA,
									static_cast<std::uint16_t>(Variant::Taa(h, n) | (routed ? Variant::kTaaRouted : 0)), std::move(d), !routed);
								steps.back().route = routed ? ChainRoute::kRouted : ChainRoute::kDirect;
							}
					}
					if (!routed) {
						CopyBack(2, ChainGroup::kTaa, true, "taa.copyback");
						steps.back().route = ChainRoute::kDirect;
					}
				}
			}

			/** @brief Part 2. For a routed frame where nothing read the scratch into the final target. */
			void AddTaaThrough()
			{
				{
					ChainStep pending{ .part = 2, .group = ChainGroup::kTonemap, .key = { WorldScope::None, E::ISCopy, 2 }, .copy = true, .ldr = true, .through = true, .route = ChainRoute::kRouted };
					pending.desc.name = "taa.through";
					steps.push_back(std::move(pending));
				}
			}

			/** @brief Part 2. */
			void AddScreenshot()
			{
				// As the engine does, copies the final target after TAA and before the post-tonemap slots.
				{
					StepDesc d{ .name = "screenshot", .output = Engine(T::kSAVE_GAME_SCREENSHOT) };
					d.inputs[0] = Engine(kFinal);
					Add(2, ChainGroup::kScreenshot, WorldScope::Screenshot, E::ISCopy, 0, std::move(d));
				}
			}

			/** @brief Part 2 (usesLDR). */
			void AddPostTonemapSlots()
			{
				Dof(2, true);
				Radial(2, true);
				FullBlur(2, true);
				GetHit(2, true);
			}

			/** @brief Last in part 2, where the image is final. */
			void AddCapture()
			{
				{
					ChainStep pending{ .part = 2, .group = ChainGroup::kCapture, .key = { WorldScope::None, E::ISCopy, 1 }, .capture = true };
					pending.desc.name = "capture.menubg";
					steps.push_back(std::move(pending));
				}
			}

			std::vector<ChainStep> steps;

		private:
			using E = Effects;
			using T = RE::RENDER_TARGET;
			static constexpr StepSampler kPoint{ 0, 0 }, kLinear{ 0, 1 }, kWrapPoint{ 3, 0 };

			static StepTexture Engine(std::int32_t a_target, std::uint32_t a_mip = AnchorPasses::kAllMips)
			{
				return StepTexture::Engine(a_mip == AnchorPasses::kAllMips ? a_target : WithMip(a_target, a_mip));
			}

			static StepTexture Owned(const OwnedTarget& a_target) { return StepTexture::Owned(a_target); }

			/** @brief The image a slot works on. */
			StepTexture Image(bool a_ldr) const { return a_ldr ? Engine(kFinal) : displayMain; }

			/** @brief For an effect that cannot write its image. */
			StepTexture Scratch(bool a_ldr) const { return Owned(a_ldr ? chain.ldrScratch : chain.hdrScratch); }

			void Add(std::uint8_t a_part, std::uint8_t a_group, WorldScope a_scope, E::ImageSpaceEffectEnum a_effect, std::uint16_t a_variant, StepDesc a_desc,
				bool a_final = false)
			{
				a_desc.effect = a_effect;
				steps.push_back({ .part = a_part, .group = a_group, .key = { a_scope, a_effect, a_variant }, .desc = std::move(a_desc), .final = a_final });
			}

			/** @brief Goes after the group's writers. */
			void CopyBack(std::uint8_t a_part, std::uint8_t a_group, bool a_ldr, std::string a_name)
			{
				ChainStep step{ .part = a_part, .group = a_group, .key = { WorldScope::None, E::ISCopy, 0 }, .copy = true, .ldr = a_ldr };
				step.desc.name = std::move(a_name);
				steps.push_back(std::move(step));
			}

			void Single(std::uint8_t a_part, std::uint32_t a_slot, bool a_ldr, E::ImageSpaceEffectEnum a_effect, const char* a_name, StepSampler a_sampler,
				StepTexture a_second = {}, StepSampler a_secondSampler = {}, StepArea a_area = StepArea::Full)
			{
				StepDesc d{ .name = a_name, .output = Scratch(a_ldr), .area = a_area };
				d.inputs[0] = Image(a_ldr);
				d.samplers[0] = a_sampler;
				if (a_second) {
					d.inputs[1] = a_second;
					d.samplers[1] = a_secondSampler;
				}
				Add(a_part, SlotGroup(a_slot, a_ldr), a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot, a_effect, 0, std::move(d), true);
			}
			void SlotCopy(std::uint8_t a_part, std::uint32_t a_slot, bool a_ldr, const char* a_name)
			{
				CopyBack(a_part, SlotGroup(a_slot, a_ldr), a_ldr, fmt::format("{}.copyback", a_name));
			}
			// The masked composites (under water) read the underwater mask at t4. The raster blur has no CS pass.
			void Dof(std::uint8_t a_part, bool a_ldr)
			{
				const auto scope = a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot;
				const auto group = SlotGroup(Slot::kDepthOfField, a_ldr);
				// After the tonemap the routed form comes first (ChainRoute): a frame's later composites are direct.
				constexpr std::array<bool, 2> kRoutedFirst{ true, false };
				const auto forms = std::span(kRoutedFirst).subspan(a_ldr ? 0 : 1);
				const auto addForm = [&](E::ImageSpaceEffectEnum a_effect, bool a_routed, StepDesc a_desc, bool a_final) {
					Add(a_part, group, scope, a_effect, a_routed ? Variant::kDofRouted : std::uint16_t{ 0 }, std::move(a_desc), a_final);
					if (a_routed)
						steps.back().route = ChainRoute::kDofRouted;
				};
				for (const bool routed : forms) {
					StepDesc d{ .name = routed ? "dof.downsample.routed" : "dof.downsample", .output = Owned(chain.dofDown), .area = StepArea::Render };
					d.inputs[0] = routed ? Scratch(true) : Image(a_ldr);
					d.samplers[0] = kLinear;
					addForm(E::ISHDRDownSample4, routed, std::move(d), false);
				}
				{
					StepDesc h{ .name = "dof.blur.h", .output = Owned(chain.dofSwap) };
					h.inputs[0] = Owned(chain.dofDown);
					h.inputs[1] = displayDepth;
					Add(a_part, group, scope, E::ISDepthOfFieldBlurHCS, 0, std::move(h));
					StepDesc v{ .name = "dof.blur.v", .output = Owned(chain.dofDown) };
					v.inputs[0] = Owned(chain.dofSwap);
					v.inputs[1] = displayDepth;
					Add(a_part, group, scope, E::ISDepthOfFieldBlurVCS, 0, std::move(v));
				}
				constexpr std::array<E::ImageSpaceEffectEnum, 4> kComposites{ E::ISDepthOfField, E::ISDepthOfFieldFogged, E::ISDistantBlur, E::ISDistantBlurFogged };
				// t3 is kSAO_CAMERAZ_MIP_LEVEL_10 in the engine, whose first texel is the dynamic depth of field's focus distance. CS computes it
				// into WorldSteps::focus. Below 1024 pixels wide there is no mip 10. The slot then reads zero, as the engine's black texture does.
				const auto farDepth = EngineSaoLevels() > kFocusLevel ? Owned(World().focus) : StepTexture::Engine(kDefaultTextureInput | 0);
				constexpr std::array<E::ImageSpaceEffectEnum, 2> kMaskedComposites{ E::ISDepthOfFieldMaskedFogged, E::ISDistantBlurMaskedFogged };
				const auto composite = [&](E::ImageSpaceEffectEnum a_effect, bool a_masked, bool a_routed) {
					StepDesc d{ .name = fmt::format("dof.composite{}{}", static_cast<std::uint32_t>(a_effect), a_routed ? ".routed" : ""),
						.output = a_routed ? Image(a_ldr) : Scratch(a_ldr),
						.area = StepArea::Render };
					d.inputs[0] = a_routed ? Scratch(a_ldr) : Image(a_ldr);
					d.inputs[1] = Owned(chain.dofDown);
					d.inputs[2] = displayDepth;
					d.inputs[3] = farDepth;
					d.samplers[1] = kLinear;
					if (a_masked) {
						d.inputs[4] = Engine(T::kUNDERWATER_MASK);
						d.samplers[4] = kLinear;
					}
					addForm(a_effect, a_routed, std::move(d), !a_routed);
				};
				for (const bool routed : forms) {
					for (const auto effect : kComposites)
						composite(effect, false, routed);
					for (const auto effect : kMaskedComposites)
						composite(effect, true, routed);
				}
				CopyBack(a_part, group, a_ldr, "dof.copyback");
			}
			void Radial(std::uint8_t a_part, bool a_ldr)
			{
				Single(a_part, Slot::kRadialBlur, a_ldr, E::ISRadialBlur, "radialblur", kPoint, {}, {}, StepArea::Render);
				Single(a_part, Slot::kRadialBlur, a_ldr, E::ISRadialBlurMedium, "radialblur.medium", kPoint, {}, {}, StepArea::Render);
				Single(a_part, Slot::kRadialBlur, a_ldr, E::ISRadialBlurHigh, "radialblur.high", kPoint, {}, {}, StepArea::Render);
				SlotCopy(a_part, Slot::kRadialBlur, a_ldr, "radialblur");
			}
			void Inner(std::uint8_t a_part, std::uint32_t a_slot, bool a_ldr, E::ImageSpaceEffectEnum a_effect, std::uint32_t a_occurrence, bool a_blended,
				StepDesc a_desc, bool a_final = false)
			{
				const auto variant = Variant::Inner(a_slot, a_occurrence, a_blended);
				Add(a_part, SlotGroup(a_slot, a_ldr), a_ldr ? WorldScope::LdrSlot : WorldScope::PreSlot, a_effect, variant, std::move(a_desc),
					a_final);
			}
			void GetHit(std::uint8_t a_part, bool a_ldr)
			{
				{
					StepDesc d{ .name = "gethit.copy", .output = Owned(chain.getHitA) };
					d.inputs[0] = Image(a_ldr);
					Inner(a_part, Slot::kGetHit, a_ldr, E::ISCopy, 0, false, std::move(d));
				}
				const auto blur = SlotBlurOf(1);
				const std::array<std::pair<const OwnedTarget*, const OwnedTarget*>, 4> kBlurs{ { { &chain.getHitA, &chain.getHitB }, { &chain.getHitB, &chain.getHitSwap },
					{ &chain.getHitSwap, &chain.getHitB }, { &chain.getHitB, &chain.getHitA } } };
				for (std::uint32_t k = 0; k < kBlurs.size(); ++k) {
					StepDesc d{ .name = fmt::format("gethit.blur{}", k), .output = Owned(*kBlurs[k].second) };
					d.inputs[0] = Owned(*kBlurs[k].first);
					Inner(a_part, Slot::kGetHit, a_ldr, blur, k, false, std::move(d));
				}
				{
					StepDesc d{ .name = "gethit.doublevision", .output = Scratch(a_ldr), .area = StepArea::Render };
					d.inputs[0] = Image(a_ldr);
					d.inputs[1] = Owned(chain.getHitA);
					Inner(a_part, Slot::kGetHit, a_ldr, E::ISDoubleVision, 0, false, std::move(d), true);
				}
				SlotCopy(a_part, Slot::kGetHit, a_ldr, "gethit");
			}
			// In place, so the engine's copy of the input before the blend has no pass.
			void FullBlur(std::uint8_t a_part, bool a_ldr)
			{
				{
					StepDesc d{ .name = "fullblur.down", .output = Owned(chain.fullBlurDown) };
					d.inputs[0] = Image(a_ldr);
					d.samplers[0] = kLinear;
					Inner(a_part, Slot::kFullScreenBlur, a_ldr, E::ISHDRDownSample4, 0, false, std::move(d));
				}
				for (std::uint32_t r = 0; r < 7; ++r) {
					StepDesc h{ .name = fmt::format("fullblur.blur{}.h", r), .output = Owned(chain.fullBlurSwap) };
					h.inputs[0] = Owned(chain.fullBlurDown);
					Inner(a_part, Slot::kFullScreenBlur, a_ldr, SlotBlurOf(r), 0, false, std::move(h));
					StepDesc v{ .name = fmt::format("fullblur.blur{}.v", r), .output = Owned(chain.fullBlurDown) };
					v.inputs[0] = Owned(chain.fullBlurSwap);
					Inner(a_part, Slot::kFullScreenBlur, a_ldr, SlotBlurOf(r), 1, false, std::move(v));
				}
				for (const bool blended : { false, true }) {
					// Below radius 1 the engine alpha blends (mode 1).
					StepDesc d{ .name = fmt::format("fullblur.up{}", blended ? ".blend" : ""), .output = Image(a_ldr), .blend = PackBlend(blended ? 1 : 0, 0, 2, 0) };
					d.inputs[0] = Owned(chain.fullBlurDown);
					d.samplers[0] = kLinear;
					Inner(a_part, Slot::kFullScreenBlur, a_ldr, E::ISHDRDownSample4, 1, blended, std::move(d));
				}
			}

			const ChainSteps& chain;
			const ChainKey& key;
			const std::int32_t kFinal;
			const StepTexture mainDepth = StepTexture::Engine(kDepthInput | 0);
			// The scene after the upscale, or the main depth where it has the display's size.
			const StepTexture displayMain = StepTexture::Engine(kDisplayMain);
			const StepTexture displayDepth = key.world == key.display ? mainDepth : StepTexture::Engine(kDisplayMainDepth);
		};

		/** @brief Sets a_build's sizes, transient textures and blur forms. False when the chain has no passes for its key. */
		bool MakeChainTargets(ChainBuild& a_build)
		{
			auto& chain = Chain();
			const auto& a_key = a_build.key;
			const auto& targets = globals::game::renderer->GetRuntimeData().renderTargets;
			if (!targets[RE::RENDER_TARGET::kMAIN].texture)
				return false;
			a_build.levels = a_key.levels;
			using T = RE::RENDER_TARGET;
			if (!HdrLevelsFit(a_key.levels)) {
				// The pair is one texel then.
				logger::error("[ORG] ImageSpace: the luminance chain has {} levels, which the adapted pair cannot follow; the post chain has no CS passes", a_key.levels);
				return false;
			}
			for (std::uint32_t parity = 0; parity < 2; ++parity)
				KeptExtentLike(chain.adapt[parity], HdrLastTarget(a_key.levels, parity));
			KeptExtentLike(chain.bloom, T::kHDR_BLOOM);
			for (auto& history : chain.taaHistory)
				KeptExtentLike(history, T::kTEMPORAL_AA_ACCUMULATION_1);
			for (std::uint32_t i = 0; i < chain.taaWaterHistory.size(); ++i)
				KeptExtentLike(chain.taaWaterHistory[i], OwnedLike(static_cast<std::int32_t>(T::kTEMPORAL_AA_WATER_1) + static_cast<std::int32_t>(i), T::kTEMPORAL_AA_ACCUMULATION_1));
			MakeTransient(chain.bloomSwap, T::kHDR_BLURSWAP, "ImageSpace::BloomSwap");
			MakeTransient(chain.dofDown, T::kLDR_DOWNSAMPLE0, "ImageSpace::DofDownsample");
			MakeTransient(chain.dofSwap, T::kLDR_BLURSWAP, "ImageSpace::DofBlurSwap");
			MakeTransient(chain.getHitA, T::kGETHIT_BUFFER, "ImageSpace::GetHitA");
			MakeTransient(chain.getHitB, T::kGETHIT_BUFFER, "ImageSpace::GetHitB");
			MakeTransient(chain.getHitSwap, T::kGETHIT_BLURSWAP, "ImageSpace::GetHitSwap");
			MakeTransient(chain.fullBlurDown, T::kHDR_BLURSWAP, "ImageSpace::FullBlurDown");
			MakeTransient(chain.fullBlurSwap, T::kHDR_DOWNSAMPLE0, "ImageSpace::FullBlurSwap");
			MakeTransientLike(chain.hdrScratch, kDisplayMain, "ImageSpace::HdrScratch");
			MakeTransientLike(chain.ldrScratch, a_key.Final(), "ImageSpace::LdrScratch");
			chain.posted.width = a_key.display.width;
			chain.posted.height = a_key.display.height;

			// ISBlurN with the HDR flag at +0x95, else ISNonHDRBlurN.
			if (auto* manager = RE::ImageSpaceManager::GetSingleton())
				for (std::uint32_t r = 0; r < 7; ++r) {
					const auto index = Slot::kFirstBlur + r;
					auto* blur = index < manager->effects.free_idx() ? manager->effects[static_cast<std::uint16_t>(index)] : nullptr;
					chain.blurHdr[r] = !blur || *reinterpret_cast<const bool*>(reinterpret_cast<std::uintptr_t>(blur) + 0x95);
					if (blur && *reinterpret_cast<const bool*>(reinterpret_cast<std::uintptr_t>(blur) + 0x94))
						logger::warn("[ORG] ImageSpace: the blur effect of radius {} is a bright pass; the full-screen blur and get-hit passes assume it is not", 3 + 2 * r);
				}
			return true;
		}

		struct ChainPartBuild
		{
			ChainBuild& build;
			std::uint8_t p = 0;
			PostClient& client;
			StepPart& part;
			std::vector<FrameAnchors::PassDesc> passes;

			/**
			* @brief Adds a copy pass, from a_op (an AnchorPasses::Copy or Draw for the entry). Returns the entry, or none after logging that a_step
			* has no pass and a_without.
			*/
			template <class Op>
			std::optional<std::uint32_t> AddCopy(const ChainStep& a_step, Op a_op, std::string_view a_without)
			{
				const auto at = part.count;
				AnchorPasses::Builder builder(Anchor::ImageSpace, client.id, static_cast<std::int32_t>(at), client.latch, client.gate);
				a_op.name = a_step.desc.name;
				a_op.gate = at;
				builder.Add(std::move(a_op));
				auto made = builder.Take();
				if (builder.Failed() || made.size() != 1) {
					logger::error("[ORG] ImageSpace: post step {} has no pass ({}); {}", a_step.desc.name, builder.Failure(), a_without);
					return std::nullopt;
				}
				const auto entry = AddStep(*build.table, p, a_step.key, nullptr, false);
				part.group[entry] = a_step.group;
				part.copy[entry] = true;
				part.route[entry] = a_step.route;
				part.made[entry].store(true, std::memory_order_release);
				auto pass = std::move(made.front());
				pass.order = static_cast<std::int32_t>(entry);
				pass.row = static_cast<std::int16_t>(part.RowOf(entry));
				passes.push_back(std::move(pass));
				return entry;
			}
		};

		/** @brief A texel load per pixel of the final target into kMENUBG, since the formats may differ. */
		void AddCaptureCopy(ChainPartBuild& a_part, const ChainStep& a_step, std::int32_t a_final)
		{
			using T = RE::RENDER_TARGET;
			const auto source = ImportOf(ImportOfName(a_final));
			const auto target = ImportOf(ImportOfName(T::kMENUBG));
			const auto program = source && target ? CaptureProgram(RtvFormatOf(T::kMENUBG, target)) : nullptr;
			if (source && target && !program)
				return;
			// No copy if the sizes differ in the build's revision. The imports still have the adopted one's, where HDR Display's scene texture is one
			// texel until HDR is on.
			if (!program || StepOutputExtent(StepTexture::Engine(a_final), source) != StepOutputExtent(StepTexture::Engine(T::kMENUBG), target)) {
				logger::error(
					"[ORG] ImageSpace: the final target and kMENUBG differ in size, or the copy's program could not be built; a frozen "
					"world's capture frame has no frozen background");
				return;
			}
			// A zero viewport is the whole target of the version bound at preparation.
			const auto added = a_part.AddCopy(a_step, AnchorPasses::Draw{ .program = program, .bindings = { AnchorPasses::Bind::Srv(source) }, .target = target },
				"a frozen world's capture frame has no frozen background");
			if (added)
				a_part.build.captureEntry = static_cast<std::uint16_t>(*added);
		}

		/** @brief Registers part a_p's client with a pass per step, in order. Its rows start at a_rowBase, which moves past them. */
		void RegisterChainPart(ChainBuild& a_build, std::uint8_t a_p, const std::vector<ChainStep>& a_steps, std::uint32_t& a_rowBase)
		{
			auto& chain = Chain();
			const auto& table = a_build.table;
			const auto partIndex = static_cast<std::size_t>(kChainParts[a_p]);
			ChainPartBuild build{ .build = a_build, .p = a_p, .client = IS().post[partIndex], .part = table->parts[a_p] };
			auto& client = build.client;
			auto& part = build.part;
			client.batch.clear();
			part.rowBase = a_rowBase;
			const std::int32_t kFinal = a_build.key.Final();
			const auto image = [&](bool a_ldr) { return ImportOf(ImportOfName(a_ldr ? kFinal : kDisplayMain)); };
			std::vector<std::uint32_t> finals;
			for (const auto& step : a_steps) {
				if (step.part != a_p)
					continue;
				const auto entry = part.count;
				if (step.capture) {
					AddCaptureCopy(build, step, kFinal);
					continue;
				}
				if (step.copy) {
					// The draw that writes the scratch opens this copy's gate entry. The size is the smaller of the versions bound: on a resize the
					// image's new version can be adopted while the scratch still has the old size.
					const auto& from = step.ldr ? chain.ldrScratch : chain.hdrScratch;
					const auto added = build.AddCopy(step, AnchorPasses::Copy{ .source = AnchorPasses::TextureOf(*from.texture), .target = image(step.ldr) },
						"the effects before it draw nothing");
					if (added && step.through)
						a_build.throughEntry = static_cast<std::uint16_t>(*added);
					else if (added)
						for (const auto writer : finals)
							if (part.group[writer] == step.group)
								part.copyBack[writer] = static_cast<std::uint16_t>(*added);
					finals.clear();
					continue;
				}
				std::string error;
				auto spec = MakeStepSpec(step.desc, entry, error);
				if (!spec) {
					logger::info("[ORG] ImageSpace: post step {} has no pass in this setup ({})", step.desc.name, error);
					continue;
				}
				if (table->entries.contains(step.key))
					RenderGraph::Fatal("ImageSpace", fmt::format("post step {} has the key of an earlier step (variant {:#x}), so the hook would only find that one",
														 step.desc.name, step.key.variant));
				AddStep(*table, a_p, step.key, spec);
				part.group[entry] = step.group;
				part.route[entry] = step.route;
				if (step.final)
					finals.push_back(entry);
				build.passes.push_back(StepPassDesc(table, a_p, entry, client, spec));
			}
			a_rowBase += part.count;
			auto desc = PartClientDesc(partIndex, std::move(build.passes));
			if (a_p == 1)
				// A registered resource gets a backing in every graph that holds the client.
				desc.registerResources = [posted = a_build.key.posted](org::RenderGraph& a_graph) {
					const auto& current = Chain();
					for (const auto* target : { &current.bloom, &current.taaHistory[0], &current.taaHistory[1], &current.adapt[0], &current.adapt[1] })
						if (*target)
							target->texture->Register(a_graph);
					if (posted)
						current.posted.texture->Register(a_graph);
				};
			// The registration's own table, never a newer one's.
			desc.rows = [rows = std::shared_ptr<const StepTable<3>>(table), a_p](std::array<std::uint64_t, 4>& a_rows) { ChainRows(rows->parts[a_p], a_rows); };
			desc.repeats = true;
			desc.segmentOnly = true;
			if (!desc.passes.empty())
				a_build.descs[a_p] = std::move(desc);
		}
		void BuildChainSteps(ChainBuild& a_build)
		{
			if (!MakeChainTargets(a_build))
				return;
			const auto& chain = Chain();
			ChainStepList list(chain, a_build.key);
			list.AddLensFlares();
			list.AddComposites();
			list.AddPreTonemapSlots();
			list.AddHdrCopy();
			list.AddHdr();
			list.AddTonemaps();
			list.AddTaa();
			list.AddScreenshot();
			list.AddPostTonemapSlots();
			list.AddCapture();
			const auto& table = a_build.table;
			std::uint32_t rowBase = 0;
			for (std::uint8_t p = 0; p < 3; ++p)
				RegisterChainPart(a_build, p, list.steps, rowBase);
			const auto [finalWidth, finalHeight] = StepOutputExtent(StepTexture::Engine(a_build.key.Final()), ImportOf(ImportOfName(a_build.key.Final())));
			logger::info(
				"[ORG] ImageSpace: the post chain is CS passes: {} composite, {} pre-tonemap and {} post-tonemap passes ({} luminance levels), for {}x{} "
				"into {}x{} (render-size viewports latched per draw), built for the revision starting now",
				table->parts[0].count, table->parts[1].count, table->parts[2].count, a_build.key.levels, a_build.key.display.width, a_build.key.display.height, finalWidth, finalHeight);
		}

		/**
		* @brief Latch entries of the composites client past its passes, one per sprite, for the sprite pass to read. Their gate entries stay closed.
		*/
		constexpr std::uint32_t kLensFlareSprites = 128;
		constexpr std::uint32_t kLensFlareRecordFirst = kGateEntries - kLensFlareSprites;

		/** @brief Mirrors LensFlareSpritesAt in ISLensFlare.hlsl. */
		struct LensFlareSpritesAt
		{
			std::uint32_t recordOffset = 0;  // bytes from this region to the first sprite's record
			std::uint32_t recordStride = kLatchStride;
			std::uint32_t sprites = 0;
			std::uint32_t verticesPerSprite = 0;
			std::array<float, 4> viewport{ 1.0f, 1.0f, 0.0f, 0.0f };  // the viewport as fractions of kMAIN: scale xy, offset xy
			std::array<std::uint32_t, 24> unused{};
		};
		static_assert(sizeof(LensFlareSpritesAt) == kLatchStride);

		/** @brief Mirrors LensFlareSpriteRecord in ISLensFlare.hlsl. */
		struct LensFlareSpriteRecord
		{
			std::uint32_t pixelSrv = 0, pixelOffset = 0, pixelSize = 0, texture = 0;                         // PS b2, then t0's heap index
			std::uint32_t vertexSrv = 0, vertexOffset = 0, vertexSize = 0, firstIndex = 0;                   // VS b2, then the first index
			std::uint32_t vertexBuffer = 0, vertexBufferOffset = 0, indexBuffer = 0, indexBufferOffset = 0;  // buffer view refs
			std::uint32_t layoutLow = 0, layoutHigh = 0, stride = 0, unusedWord = 0;
			std::array<std::uint32_t, 16> unused{};
		};
		static_assert(sizeof(LensFlareSpriteRecord) == kLatchStride);

		/**
		* @brief Stages a sprite's record, and opens the sprite pass for every sprite so far. The batch stays open across the sprites' scopes
		* (LeaveScope), so the pass opens once a run with all of them.
		*/
		void StageLensFlareSprite(PostClient& a_client, std::uint32_t a_entry, std::uint32_t a_passes)
		{
			auto& state = IS();
			auto& chain = Chain();
			constexpr auto segment = Frame::SegmentId::Ui;
			const auto frame = Frame::Driver::Current().frame;
			if (chain.lensFrame != frame) {
				chain.lensFrame = frame;
				chain.lensSprites = 0;
				chain.lensVerticesPerSprite = 0;
			}
			const auto isPass = [a_entry](const Pending& a_pending) { return a_pending.entry == a_entry && a_pending.open; };
			// This frame's sprite pass has already run.
			if (chain.lensSprites > 0 && std::ranges::none_of(a_client.batch, isPass)) {
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("lens flare sprite {} of the frame came after the batch with its sprite pass ran; it draws nothing", chain.lensSprites));
				return;
			}
			const auto sprite = chain.lensSprites;
			if (sprite >= kLensFlareSprites || a_passes > kLensFlareRecordFirst) {
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("lens flare sprite {} of the frame is past the sprite pass's {} records; it draws nothing", sprite, kLensFlareSprites));
				return;
			}
			Constants::Location pixelAt, vertexAt;
			if (const char* why = StepSource::SpriteConstants(pixelAt, vertexAt)) {
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment, why);
				return;
			}
			const auto draw = StepSource::DrawGeometry();
			const auto* shape = static_cast<const SceneRenderer::Family::TriShape*>(draw.shape);
			ID3D11ShaderResourceView* view = nullptr;
			std::int32_t input = -1;
			StepSource::SpriteTexture(input, view);
			SceneRenderer::Family::Geometry geometry;
			auto owners = std::make_shared<SceneRenderer::Family::Owners>();
			std::string detail;
			const auto result = SceneRenderer::Family::LatchGeometry(shape, 0, draw.triangles, SceneRenderer::Family::kEveryAttribute, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, geometry, *owners, &detail);
			if (result != SceneRenderer::Family::GeometryResult::Ok) {
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("a lens flare sprite's quad could not be staged: {} ({}); it draws nothing", SceneRenderer::Family::ReasonOf(result), detail));
				return;
			}
			// The vertex stage finds a vertex's sprite by dividing by one vertex count.
			if (chain.lensVerticesPerSprite && geometry.indexCount != chain.lensVerticesPerSprite) {
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, segment,
					fmt::format("lens flare sprite {} draws {} vertices, and the frame's first sprite drew {}; it draws nothing", sprite, geometry.indexCount,
						chain.lensVerticesPerSprite));
				return;
			}
			// The engine binds none for a flare without a texture, and D3D11 then reads zero.
			auto& textures = ::DCLF::GpuTextures::Get();
			const bool target = input >= 0;
			::DCLF::GpuTextures::Binding binding;
			const auto outcome = textures.OrNull(textures.ResolveBinding(target ? nullptr : view, kImageSpaceTag)).Take(binding);
			// A texture that is still loading.
			if (outcome.Waits())
				return;
			if (!outcome.Ready())
				RenderGraph::Fatal("ISLensFlare", "the zero Texture2D view could not be made");
			if (binding.owner)
				owners->push_back(std::move(binding.owner));
			const LensFlareSpriteRecord record{ .pixelSrv = pixelAt.srvIndex,
				.pixelOffset = pixelAt.offset,
				.pixelSize = pixelAt.size,
				.texture = binding.index,
				.vertexSrv = vertexAt.srvIndex,
				.vertexOffset = vertexAt.offset,
				.vertexSize = vertexAt.size,
				.firstIndex = geometry.firstIndex,
				.vertexBuffer = geometry.vertexRef.viewSlot,
				.vertexBufferOffset = geometry.vertexRef.byteOffset,
				.indexBuffer = geometry.indexRef.viewSlot,
				.indexBufferOffset = geometry.indexRef.byteOffset,
				.layoutLow = static_cast<std::uint32_t>(geometry.layout),
				.layoutHigh = static_cast<std::uint32_t>(geometry.layout >> 32),
				.stride = geometry.stride };
			a_client.batch.push_back(
				Pending{ .entry = kLensFlareRecordFirst + sprite, .source = std::move(owners), .record = std::bit_cast<LatchWords>(record), .open = false });
			chain.lensSprites = sprite + 1;
			chain.lensVerticesPerSprite = geometry.indexCount;
			const LensFlareSpritesAt at{ .recordOffset = (kLensFlareRecordFirst - a_entry) * kLatchStride,
				.sprites = chain.lensSprites,
				.verticesPerSprite = chain.lensVerticesPerSprite,
				.viewport = { 1.0f, 1.0f, 0.0f, 0.0f } };
			Pending pass{ .entry = a_entry, .vertices = chain.lensSprites * chain.lensVerticesPerSprite, .record = std::bit_cast<LatchWords>(at) };
			if (const auto staged = std::ranges::find_if(a_client.batch, isPass); staged != a_client.batch.end())
				*staged = std::move(pass);
			else
				a_client.batch.push_back(std::move(pass));
			state.postKeep.push_back(pixelAt.owner);
			state.postKeep.push_back(vertexAt.owner);
			++state.taken;
		}
	}

	ChainSteps& Chain()
	{
		static ChainSteps chain;
		return chain;
	}

	std::uint8_t SlotGroup(std::uint32_t a_slot, bool a_ldr)
	{
		return static_cast<std::uint8_t>(a_ldr ? ChainGroup::kLdrSlot + (a_slot - Slot::kDepthOfField) : ChainGroup::kPreSlot + a_slot);
	}

	void DeclareChainSteps()
	{
		using T = RE::RENDER_TARGET;
		auto& chain = Chain();
		// Kept, so a frame whose bloom lags reads the last bloom.
		DeclareKept(chain.bloom, T::kHDR_BLOOM, "ImageSpace::Bloom");
		const auto temporalDependencies = Frame::DependsOn(Frame::Vars::DisplaySize(), Frame::Vars::EngineTargetShapes(), Frame::Vars::EngineImageSpace(), Frame::Vars::UpscaleMethod());
		for (std::uint32_t i = 0; i < chain.taaHistory.size(); ++i)
			DeclareKept(chain.taaHistory[i], fmt::format("ImageSpace::TAAHistory{}", i), temporalDependencies,
				[](const Frame::Inputs& a_in, D3D11_TEXTURE2D_DESC& a_desc) {
					return HistoryDescLike(static_cast<std::int32_t>(T::kTEMPORAL_AA_ACCUMULATION_1), TemporalOf(a_in).taa, a_desc, a_in);
				});
		for (std::uint32_t i = 0; i < chain.taaWaterHistory.size(); ++i) {
			const auto like = static_cast<std::int32_t>(T::kTEMPORAL_AA_WATER_1) + static_cast<std::int32_t>(i);
			DeclareKept(chain.taaWaterHistory[i], fmt::format("ImageSpace::TAAWaterHistory{}", i), temporalDependencies,
				[like](const Frame::Inputs& a_in, D3D11_TEXTURE2D_DESC& a_desc) {
					return HistoryDescLike(OwnedLike(like, T::kTEMPORAL_AA_ACCUMULATION_1, &a_in), TemporalOf(a_in).taaWater, a_desc, a_in);
				});
		}
		// The pair follows the luminance chain's last level. One texel while the levels have no pair.
		for (std::uint32_t parity = 0; parity < 2; ++parity)
			DeclareKept(chain.adapt[parity], kAdaptedIds[parity], Frame::DependsOn(Frame::Vars::DisplaySize(), Frame::Vars::EngineTargetShapes(), Frame::Vars::EngineImageSpace()),
				[parity](const Frame::Inputs& a_in, D3D11_TEXTURE2D_DESC& a_desc) {
					const auto levels = a_in.Get(Frame::Vars::EngineImageSpace()).luminanceLevels;
					if (HdrLevelsFit(levels))
						return OwnedDescLike(HdrLastTarget(levels, parity), a_desc, &a_in);
					if (!OwnedDescLike(T::kHDR_DOWNSAMPLE1, a_desc, &a_in))
						return false;
					a_desc.Width = a_desc.Height = 1;
					return true;
				});
		// A frame that reads it writes it first (TonemapReadsPosted), so it is transient.
		if (globals::features::postProcessing.loaded) {
			D3D11_TEXTURE2D_DESC desc{};
			if (!OwnedDescLike(T::kMAIN, desc))
				RenderGraph::Fatal("ImageSpace", "kMAIN has no description for the scene Post Processing leaves");
			chain.posted.format = rhi::helpers::ToRHI(desc.Format);
			chain.posted.declared = Frame::DeclareTexture2D("ImageSpace::PostedScene", Frame::DependsOn(Frame::Vars::DisplaySize()), [desc](const Frame::Inputs& a_in) {
					auto sized = desc;
					const auto display = a_in.Get(Frame::Vars::DisplaySize());
					sized.Width = (std::max)(display.width, 1u);
					sized.Height = (std::max)(display.height, 1u);
					return sized; }, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Transient, .versioned = true });
			chain.posted.texture = chain.posted.declared.Get();
			if (!chain.posted)
				RenderGraph::Fatal("ImageSpace", "the scene Post Processing leaves could not be declared");
		}
		// Published once: a new level count is a new version of each slot. DCLF's graphs read it by id.
		for (const auto& target : chain.adapt)
			PublishedResources::Publish(*target.texture);
		// The steps that write kMAIN before the upscale have the render size. The ratios are no dependency: the VL composite's viewport is latched at
		// each draw.
		auto dependencies = Frame::DependsOn(Frame::Vars::DisplaySize(), Frame::Vars::RenderSize(), Frame::Vars::EngineTargetShapes(), Frame::Vars::HdrEnabled(), Frame::Vars::EngineImageSpace(), Frame::Vars::UpscaleMethod());
		dependencies.push_back(PostProcessingPasses::PostsSceneDependency());
		chain.group.Declare(kChainParts, dependencies, [](const Frame::Inputs& a_in) { return ChainKeyOf(a_in); }, [](ChainBuild& a_build) { BuildChainSteps(a_build); });
	}

	std::int32_t BloomRadiusOf(Effects::ImageSpaceEffectEnum a_effect, bool& a_bright)
	{
		for (std::int32_t r = 0; r < static_cast<std::int32_t>(kBrightPasses.size()); ++r) {
			if (a_effect == kBrightPasses[r] || a_effect == kBloomBlurs[r]) {
				a_bright = a_effect == kBrightPasses[r];
				return r;
			}
		}
		return -1;
	}

	std::optional<HdrStep> HdrStepOf(const HdrPlace& a_place, Effects::ImageSpaceEffectEnum a_effect, std::uint32_t a_parity, std::uint32_t a_level,
		std::uint32_t a_levels, std::optional<bool> a_last)
	{
		using E = Effects;
		const auto scope = [&](WorldScope a_world) { return a_place.menu ? WorldScope::MenuHdr : a_world; };
		switch (a_effect) {
		case E::ISHDRDownSample4:
			return HdrStep{ { scope(WorldScope::Hdr), a_effect, a_place.menu ? Variant::InOut(a_place.source, 0) : std::uint16_t{ 0 } }, ChainGroup::kHdr };
		case E::ISHDRDownSample4RGB2Lum:
		case E::ISHDRDownSample16Lum:
		case E::ISHDRDownSample16LightAdapt:
			{
				const bool last = a_last.value_or(a_level + 1 == a_levels);
				const auto group = last ? (a_effect == E::ISHDRDownSample16LightAdapt ? ChainGroup::kHdrAdapt : ChainGroup::kHdrLum) : ChainGroup::kHdr;
				return HdrStep{ { scope(WorldScope::Hdr), a_effect, Variant::Luminance(a_level, a_levels, a_parity) }, group };
			}
		case E::ISHDRTonemapBlendCinematic:
		case E::ISHDRTonemapBlendCinematicFade:
			return HdrStep{ { scope(WorldScope::Tonemap), a_effect,
								a_place.menu ? Variant::MenuParity(a_parity, a_place.source, a_place.final) : Variant::Tonemap(a_parity) },
				a_effect == E::ISHDRTonemapBlendCinematicFade ? ChainGroup::kTonemapFade : ChainGroup::kTonemap };
		default:
			break;
		}
		bool bright = false;
		const auto radius = BloomRadiusOf(a_effect, bright);
		if (radius < 0)
			return std::nullopt;
		return HdrStep{ { scope(WorldScope::Hdr), a_effect, bright ? Variant::BrightPass(a_parity) : std::uint16_t{ 0 } }, static_cast<std::uint8_t>(ChainGroup::kBloom + radius) };
	}

	const GraphResources::Resource* PostedScene()
	{
		return Chain().posted.texture;
	}

	bool TonemapReadsPosted()
	{
		const auto& chain = Chain();
		if (!IS().on || !chain.inEndOfFrame || !chain.group.Registered())
			return false;
		// The display colour keeps the captured frame while the world is frozen, and the menu's own steps can read it there.
		if (Frame::Driver::Current().kind == Frame::Kind::FrozenWorld)
			return false;
		// A build holds both parities and the fade form, in one route.
		for (const auto route : { std::uint16_t{ 0 }, Variant::kTonemapRouted }) {
			const auto found = chain.group.Find({ WorldScope::Tonemap, Effects::ISHDRTonemapBlendCinematic,
				static_cast<std::uint16_t>(Variant::Tonemap(0) | Variant::kTonemapPosted | route) });
			if (found.found == StepFound::Draw && RowOn(Frame::SegmentId::Ui, found.Part().RowOf(found.at.entry)))
				return true;
		}
		return false;
	}

	bool StageChainKey(StepKey a_key, std::uint8_t a_group, std::size_t a_effect, std::array<std::uint32_t, 3> a_groups)
	{
		auto& state = IS();
		auto& chain = Chain();
		const auto segment = Frame::SegmentId::Ui;
		auto key = a_key;
		const auto group = a_group;
		// The held build's schedule says whether the routed form runs.
		const auto heldOn = [&](const StepKey& a_key) {
			const auto found = chain.group.Find(a_key);
			return found.found == StepFound::Draw && RowOn(segment, found.Part().RowOf(found.at.entry));
		};
		bool routedTonemap = false, routedReader = false, direct = false;
		if (key.scope == WorldScope::PreSlot && key.effect == Effects::ISRefraction && key.variant == Variant::kRefractionDirect) {
			direct = heldOn(key);
			if (!direct)
				key.variant = 0;
		} else if (key.scope == WorldScope::Tonemap) {
			if (PostProcessingPasses::Get().Posted())
				key.variant |= Variant::kTonemapPosted;
			auto routedKey = key;
			routedKey.variant |= Variant::kTonemapRouted;
			if (heldOn(routedKey)) {
				key = routedKey;
				routedTonemap = true;
			}
		} else if (key.scope == WorldScope::Taa) {
			auto routedKey = key;
			routedKey.variant |= Variant::kTaaRouted;
			// Without the routed tonemap's scratch, draw no TAA.
			if (heldOn(routedKey)) {
				if (!chain.scratchWritten) {
					return false;
				}
				key = routedKey;
				routedReader = true;
			}
		} else if (key.scope == WorldScope::LdrSlot && !kEffects[a_effect].compute && chain.scratchWritten && !chain.scratchRead) {
			auto routedKey = key;
			routedKey.variant |= Variant::kDofRouted;
			// The downsample only reads the scratch, and the composite after it writes the final target. Any other effect reads the final target, so
			// the image goes there first.
			if (a_group == SlotGroup(Slot::kDepthOfField, true) && heldOn(routedKey)) {
				key = routedKey;
				routedReader = key.effect != Effects::ISHDRDownSample4;
			} else {
				QueueThrough();
			}
		}
		const auto what = [&] { return fmt::format("post step {} (variant {:#x}, {})", kEffects[a_effect].effectName, key.variant, ChainGroupName(group)); };
		const auto find = chain.group.Find(key);
		// Behind: such as new luminance levels.
		if (!chain.group.Draws(find, segment, what, "in the world post chain"))
			return false;
		const auto entry = find.at.entry;
		const auto& part = find.Part();
		auto& client = state.post[static_cast<std::size_t>(chain.group.PartOf(find.at.part))];
		if (!RowOn(segment, part.RowOf(entry))) {
			// The description at Begin has the group on, so the build was made for a key without it: lag. Else a mismatch.
			if (ChainGroupsOn(Frame::Driver::Current().post)[group])
				Frame::Driver::NoteStepLag(segment, client.id, what());
			else
				Frame::Driver::NoteTapError(Frame::Driver::TapError::NotInDescription, segment,
					fmt::format("{} is drawn, and the frame's description at Begin has its group off", what()));
			return false;
		}
		if (!part.Made(entry)) {
			Frame::Driver::NoteStepLag(segment, client.id, what());
			return false;
		}
		// The save screenshot copies the final target, so a routed image has to go there first.
		const bool saveShot = key.scope == WorldScope::Screenshot;
		if (saveShot)
			QueueThrough();
		StageStep(client, entry, part.SpecOf(entry), a_effect, a_groups);
		if (saveShot)
			client.batch.back().shot = &NativePost::SaveShot();
		if (part.copyBack[entry] != kNoCopy)
			client.batch.push_back({ .entry = part.copyBack[entry] });
		// Only a routed tonemap that drew wrote the scratch.
		chain.scratchWritten |= routedTonemap;
		chain.scratchRead |= routedReader;
		if (direct)
			Engine::Targets::DisplayFill::ColourDrawn();
		return true;
	}

	void TakeLensFlareStep(std::size_t a_effect)
	{
		auto& state = IS();
		auto& chain = Chain();
		const auto id = kEffects[a_effect].id;
		constexpr auto segment = Frame::SegmentId::Ui;
		const StepKey key{ WorldScope::LensFlare, id, id == Effects::ISLensFlareVisibility ? chain.lensVisibilityChannel : std::uint16_t{ 0 } };
		const auto what = [&] { return fmt::format("lens flare step {}", kEffects[a_effect].effectName); };
		const auto find = chain.group.Find(key);
		// Behind: such as a new size.
		if (!chain.group.Draws(find, segment, what, "in the world post chain"))
			return;
		const auto entry = find.at.entry;
		const auto& part = find.Part();
		auto& client = state.post[static_cast<std::size_t>(chain.group.PartOf(find.at.part))];
		// The group is always on: a build without its row or pass lags.
		if (!RowOn(segment, part.RowOf(entry)) || !part.Made(entry) || !part.SpecOf(entry)) {
			Frame::Driver::NoteStepLag(segment, client.id, what());
			return;
		}
		if (id == Effects::ISLensFlareVisibility)
			StageStep(client, entry, part.SpecOf(entry), a_effect, {});
		else
			StageLensFlareSprite(client, entry, part.count);
	}

	Effects::ImageSpaceEffectEnum SlotBlurOf(std::uint32_t a_radiusIndex)
	{
		using E = Effects;
		constexpr std::array<E::ImageSpaceEffectEnum, 7> kHdr{ E::ISBlur3, E::ISBlur5, E::ISBlur7, E::ISBlur9, E::ISBlur11, E::ISBlur13, E::ISBlur15 };
		constexpr std::array<E::ImageSpaceEffectEnum, 7> kLdr{ E::ISNonHDRBlur3, E::ISNonHDRBlur5, E::ISNonHDRBlur7, E::ISNonHDRBlur9, E::ISNonHDRBlur11,
			E::ISNonHDRBlur13, E::ISNonHDRBlur15 };
		return Chain().blurHdr[a_radiusIndex] ? kHdr[a_radiusIndex] : kLdr[a_radiusIndex];
	}

	void OpenThrough()
	{
		if (QueueThrough() && Usable())
			Flush();
	}

	bool QueueThrough()
	{
		auto& chain = Chain();
		const bool written = std::exchange(chain.scratchWritten, false);
		const bool read = std::exchange(chain.scratchRead, false);
		if (!written || read)
			return false;
		constexpr std::size_t p = 2;
		auto& client = IS().post[static_cast<std::size_t>(kChainParts[p])];
		// The routed tonemap drew from the held build, so that build has the copy.
		const auto held = chain.group.Held(p);
		const auto entry = held ? held->throughEntry : kNoCopy;
		if (entry == kNoCopy || !RowOn(Frame::SegmentId::Ui, held->table->parts[p].RowOf(entry)) || !held->table->parts[p].Made(entry)) {
			Frame::Driver::NoteTapError(Frame::Driver::TapError::NotInDescription, Frame::SegmentId::Ui,
				"the routed tonemap wrote the LDR scratch, and the pass-through copy is not in the frame's schedule");
			return false;
		}
		client.batch.push_back({ .entry = entry });
		return true;
	}

	void OpenCapture()
	{
		auto& chain = Chain();
		auto& state = IS();
		auto& background = Frame::PostChain::MenuBackground();
		background.Offer();
		constexpr auto segment = Frame::SegmentId::Ui;
		constexpr std::size_t p = 2;
		auto& client = state.post[static_cast<std::size_t>(kChainParts[p])];
		const auto held = chain.group.Held(p);
		const auto entry = held ? held->captureEntry : kNoCopy;
		const auto row = entry == kNoCopy ? 256u : held->table->parts[p].RowOf(entry);
		const bool made = entry != kNoCopy && held->table->parts[p].Made(entry);
		if (!RowOn(segment, row) || !made) {
			static std::uint64_t missed = 0;
			if (missed++ < 16)
				logger::warn("[ORG] ImageSpace: the frozen background's copy is not in frame {}'s schedule (made {}, row {}); the next frozen frame tries again",
					Frame::Driver::Current().frame, made, row);
			return;
		}
		client.batch.push_back({ .entry = entry, .shot = &background });
		if (Usable())
			Flush();
		static std::uint64_t logged = 0;
		if (logged++ < 4)
			logger::info("[ORG] ImageSpace: frame {} is a frozen world's capture frame: the post stage copies the final target into kMENUBG",
				Frame::Driver::Current().frame);
	}

	std::array<const GraphResources::Resource*, 2> AdaptedPairOf()
	{
		const auto& chain = Chain();
		if (!IS().on || !chain.adapt[0] || !chain.adapt[1])
			return {};
		return { chain.adapt[0].texture, chain.adapt[1].texture };
	}
}
