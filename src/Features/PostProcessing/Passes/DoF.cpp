// volk must precede every Vulkan header in this translation unit.
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/Frame/Variables.h"
#include <rhi_interop_vulkan.h>

#include "Features/PostProcessing/PostEffect.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "Features/PostProcessing.h"
#include "Features/PostProcessing/DoF.h"
#include "Globals.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ShaderBindings.h"
#include "State.h"

#include <Resources/ExternalTextureResource.h>

#include <algorithm>
#include <format>

namespace PostChain
{
	namespace
	{
		constexpr const char* kShader = "PostProcessing/DoF/dof.cs.hlsl";
		// CoC in R16F, tiles in RGBA16F, focus distance in R32F.
		// The setup colour and the near layer carry near coverage in alpha, so they are RGBA16F too.
		// A scene format such as R11G11B10F drops alpha and reads 1, and the near layer then covers every pixel.
		constexpr DXGI_FORMAT kLayerFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
		constexpr DXGI_FORMAT kCoCFormat = DXGI_FORMAT_R16_FLOAT;
		constexpr DXGI_FORMAT kTileFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
		constexpr DXGI_FORMAT kFocusFormat = DXGI_FORMAT_R32_FLOAT;
		constexpr std::size_t kPyramidLevels = 3;

		// DOF_RESOURCES, then the DoFFrame latch, then the BokehSamples latch region.
		struct DoFBlock
		{
			ShaderBindings::Handle shared[4];
			ShaderBindings::Handle rwTexOut, rwFocus, rwTexCoC, rwTexCoCTile, linearSampler;
			ShaderBindings::Handle texColor, texPreviousFocus, depthTexture, texCoCInput, texFarBlur, texNearBlur, texPostSmoothInput,
				texBokehShape, texCoCHalf, texCoCTile, texCoCTileDilated;
			ShaderBindings::Handle texGatherColor[kPyramidLevels], texGatherCoC[kPyramidLevels], texReduceCoCInput;
			ShaderBindings::Latch dofFrame, bokehSamples;
		};

		// DoFCB, then OrgResetFocus and its row's padding.
		struct DoFLatch
		{
			DoF::DoFCB cb;
			std::uint32_t resetFocus = 0;
			std::uint32_t pad[3]{};
		};
		static_assert(sizeof(DoFLatch) == sizeof(DoF::DoFCB) + 16);

		using SampleTable = std::array<BokehResources::ShapeSample, BokehResources::GATHER_SAMPLE_COUNT>;

		/** @brief An empty slot is a handle the entry never reads. */
		struct Slots
		{
			Bind out, focus, coc, tile;  // u0..u3
			Bind color, previousFocus, depth, cocInput, farBlur, nearBlur, postSmoothInput, bokehShape, cocHalf, cocTile, cocTileDilated;
			std::array<Bind, kPyramidLevels> gatherColor, gatherCoC;
			Bind reduceCoCInput;
		};

		std::uint32_t Groups(std::uint32_t a_size) { return (a_size + 7) >> 3; }
		std::uint32_t Half(std::uint32_t a_size) { return (std::max)(1u, a_size / 2); }
		std::uint32_t HalfUp(std::uint32_t a_size) { return (std::max)(1u, (a_size + 1) / 2); }

		/** @brief What one build's passes are: the gather path, its ring count, post smoothing and whether it binds a custom shape. */
		struct DoFShape
		{
			bool adaptiveGather = false;
			bool postSmoothing = false;
			bool customShape = false;
			std::size_t gatherQuality = 0;
		};

		class DoFEffect;

		/**
		* @brief The gates of one build's dispatches, one for each group count they have. A frame opens either the blur's or untouched, which
		* copies the image: DoF::Frame::run says which.
		*/
		struct DoFGates
		{
			struct Blur
			{
				GateEntry entry;
				std::uint32_t x = 1, y = 1;
			};
			std::vector<Blur> blur;
			GateEntry focus, untouched;
			std::uint32_t untouchedX = 1, untouchedY = 1;

			GateEntry For(Builder& a_builder, std::uint32_t a_x, std::uint32_t a_y)
			{
				for (const auto& gate : blur)
					if (gate.x == a_x && gate.y == a_y)
						return gate.entry;
				return blur.emplace_back(Blur{ a_builder.Gate(), a_x, a_y }).entry;
			}
		};

		/** @brief One build's latch regions and pass list. Its commit keeps the frame's constants to what the build binds. */
		class DoFRun final : public Run
		{
		public:
			DoFRun(DoFEffect& a_effect, DoFShape a_shape, LatchRegion<DoFLatch> a_constants, LatchRegion<SampleTable> a_samples,
				DoFGates a_gates, std::shared_ptr<GraphResources::Texture2D> a_boundShape) :
				effect(a_effect), shape(a_shape), constants(a_constants), samples(a_samples), gates(std::move(a_gates)), boundShape(std::move(a_boundShape)) {}

			void Commit(const CommitContext& a_commit, PostProcessFeature& a_feature) override;

		private:
			DoFEffect& effect;
			DoFShape shape;
			LatchRegion<DoFLatch> constants;
			LatchRegion<SampleTable> samples;
			DoFGates gates;
			std::shared_ptr<GraphResources::Texture2D> boundShape;  // the custom aperture, held while the build runs
		};

		/**
		* @brief 11 to 18 dispatches, or one copy while Target Focus has no target.
		* Only what changes the pass list is in the key: the gather settings and the
		* bokeh mode from the revision (CS::Setting variables), and what is no variable yet (a Cinematic Camera lens, post smoothing,
		* the custom aperture's texture) observed by Update. The rest, including the sample table, is latched, so a blade or shape
		* change needs no build. The focus history stays on the GPU in a 1x1 texture owned here. The custom aperture textures are
		* BokehResources' graph textures.
		* The ring count is a define (GATHER_RING_COUNT). Its programs are listed in Programs and built on the programs lane.
		*/
		class DoFEffect final : public Effect
		{
		public:
			void Declare(PostProcessFeature& a_feature, RenderGraph::Frame::Dependencies& a_dependencies) override
			{
				const auto& settings = static_cast<DoF&>(a_feature).settings;
				for (const auto& dependency : RenderGraph::Frame::DependsOn(settings.UseAdaptiveGather, settings.GatherQuality, settings.BokehMode, settings.HighlightShape))
					a_dependencies.push_back(dependency);
			}

			void Key(const RenderGraph::Frame::Inputs& a_values, const PostProcessFeature& a_feature, std::vector<std::uint64_t>& a_key) override
			{
				const auto& settings = static_cast<const DoF&>(a_feature).settings;
				a_key.push_back(a_values.Get(settings.UseAdaptiveGather) ? 1u : 0u);
				a_key.push_back(static_cast<std::uint64_t>(std::clamp(a_values.Get(settings.GatherQuality), 0, 1)));
				a_key.push_back(static_cast<std::uint64_t>(std::clamp(a_values.Get(settings.BokehMode), 0, 1)));
				a_key.push_back(static_cast<std::uint64_t>(static_cast<std::uint32_t>(a_values.Get(settings.HighlightShape))));
			}

			const char* Update(PostProcessFeature& a_feature, std::vector<std::uint64_t>& a_key) override
			{
				auto& dof = static_cast<DoF&>(a_feature);
				// Sized for the image the chain draws: the display's adopted size.
				const auto display = RenderGraph::Frame::Vars::Adopted(RenderGraph::Frame::Vars::DisplaySize());
				if (!display.width || !display.height)
					return "the display size is not known yet";
				// Target Focus without a target gives whole constants too, but the frame then runs only the copy (Commit).
				frame = dof.PrepareFrame(static_cast<float>(display.width), static_cast<float>(display.height));

				std::shared_ptr<GraphResources::Texture2D> custom;
				if (frame.constants.BokehMode == 1) {
					// PrepareFrame names only a loaded shape.
					custom = dof.owner->bokehResources.GetShape(frame.customShapeIndex);
					shape = custom;
				}

				// The settings come from the revision (Key). These are not frame variables.
				for (const std::uint64_t word : { std::uint64_t(frame.cameraLens), std::uint64_t(frame.postSmoothing),
						 std::uint64_t(reinterpret_cast<std::uintptr_t>(custom.get())) })
					a_key.push_back(word);
				return nullptr;
			}

			void Programs(ProgramSource& a_programs, const EffectInputs& a_inputs) override
			{
				// The build fails on an incomplete key.
				if (a_inputs.key.size() < 4 || a_inputs.observed.size() < 3)
					return;
				LoadPrograms(a_programs, Built(a_inputs));
				a_programs.Publishes(Published::kDoFFocus);
			}

			std::shared_ptr<Run> BuildRun(Builder& a_builder, const EffectInputs& a_inputs) override
			{
				if (a_inputs.key.size() < 4 || a_inputs.observed.size() < 3) {
					a_builder.Fail("its key is incomplete");
					return nullptr;
				}
				const DoFShape built = Built(a_inputs);
				if (!sampler) {
					// Linear, mirrored, every mip.
					sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearMirror);
					if (!sampler) {
						a_builder.Fail("its sampler could not be made");
						return nullptr;
					}
				}
				if (!focus) {
					D3D11_TEXTURE2D_DESC desc{};
					desc.Width = desc.Height = 1;
					desc.MipLevels = 1;
					desc.ArraySize = 1;
					desc.Format = kFocusFormat;
					desc.SampleDesc = { 1, 0 };
					desc.Usage = D3D11_USAGE_DEFAULT;
					desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
					focus = std::make_unique<GraphResources::Texture2D>(desc, "PostProcessing::DoF::Focus",
						GraphResources::Options{ .lifetime = GraphResources::Lifetime::History });
				}
				a_builder.Register(*focus);
				a_builder.Publish(Published::kDoFFocus, Image{ focus->Graph(), kFocusFormat });

				const auto& size = a_builder.GetShape();
				const DXGI_FORMAT colorFormat = size.mainCopyFormat;  // kMAIN_COPY's
				const std::uint32_t width = size.width, height = size.height;
				const std::uint32_t halfWidth = Half(width), halfHeight = Half(height);
				const std::uint32_t tileWidth = (std::max)(1u, (halfWidth + 7) / 8), tileHeight = (std::max)(1u, (halfHeight + 7) / 8);
				constexpr UINT uav = D3D11_BIND_UNORDERED_ACCESS;
				const auto image = [&](const char* a_name, DXGI_FORMAT a_format, std::uint32_t a_width, std::uint32_t a_height) {
					return a_builder.CreateImage(std::format("PostProcessing::DoF::{}", a_name), a_format, uav, a_width, a_height);
				};

				const Image input = a_builder.Current();
				const Image output = image("Output", colorFormat, width, height);
				const Image coc = image("FullCoC", kCoCFormat, width, height);
				const Image setupColor = image("SetupColor", kLayerFormat, halfWidth, halfHeight);
				const Image setupCoC = image("SetupCoC", kCoCFormat, halfWidth, halfHeight);
				const Image farLayer = image("FarLayer", colorFormat, halfWidth, halfHeight);
				const Image nearLayer = image("NearLayer", kLayerFormat, halfWidth, halfHeight);
				const Image farFiltered = image("FarFiltered", colorFormat, halfWidth, halfHeight);
				const Image cocTile = image("CoCTile", kTileFormat, tileWidth, tileHeight);
				const Image cocTileTemporary = image("CoCTileTemporary", kTileFormat, tileWidth, tileHeight);
				const Image cocTileDilated = image("CoCTileDilated", kTileFormat, tileWidth, tileHeight);
				std::array<Image, kPyramidLevels> gatherColor, gatherCoC;
				std::array<std::array<std::uint32_t, 2>, kPyramidLevels> gatherSize{};
				if (built.adaptiveGather) {
					std::uint32_t levelWidth = halfWidth, levelHeight = halfHeight;
					for (std::size_t i = 0; i < kPyramidLevels; ++i) {
						levelWidth = HalfUp(levelWidth);
						levelHeight = HalfUp(levelHeight);
						gatherSize[i] = { levelWidth, levelHeight };
						gatherColor[i] = image(std::format("GatherColor{}", i + 1).c_str(), colorFormat, levelWidth, levelHeight);
						gatherCoC[i] = image(std::format("GatherCoC{}", i + 1).c_str(), kCoCFormat, levelWidth, levelHeight);
					}
				}

				const auto constants = a_builder.Latch<DoFLatch>();
				const auto samples = a_builder.Latch<SampleTable>();
				const auto programs = LoadPrograms(a_builder, built);
				DoFGates gates;
				gates.focus = a_builder.Gate();
				gates.untouched = a_builder.Gate();
				gates.untouchedX = Groups(width);
				gates.untouchedY = Groups(height);
				const auto gatedDispatch = [&](const char* a_name, std::shared_ptr<const ComputeProgram> a_program, const Slots& a_slots, GateEntry a_gate) {
					std::vector<Bind> bindings{ Bind::Shared(), a_slots.out, a_slots.focus, a_slots.coc, a_slots.tile, Bind::Handle(sampler.Index()),
						a_slots.color, a_slots.previousFocus, a_slots.depth, a_slots.cocInput, a_slots.farBlur, a_slots.nearBlur,
						a_slots.postSmoothInput, a_slots.bokehShape, a_slots.cocHalf, a_slots.cocTile, a_slots.cocTileDilated };
					bindings.insert(bindings.end(), a_slots.gatherColor.begin(), a_slots.gatherColor.end());
					bindings.insert(bindings.end(), a_slots.gatherCoC.begin(), a_slots.gatherCoC.end());
					bindings.push_back(a_slots.reduceCoCInput);
					bindings.push_back(Bind::Latch(constants));
					bindings.push_back(Bind::Latch(samples));
					a_builder.Dispatch({ .name = a_name, .program = std::move(a_program), .bindings = std::move(bindings), .gate = a_gate });
				};
				const auto dispatch = [&](const char* a_name, std::shared_ptr<const ComputeProgram> a_program, const Slots& a_slots,
										  std::uint32_t a_groupsX, std::uint32_t a_groupsY) {
					gatedDispatch(a_name, std::move(a_program), a_slots, gates.For(a_builder, a_groupsX, a_groupsY));
				};
				const auto boundShape = built.customShape ? shape : nullptr;
				if (boundShape)
					a_builder.Register(*boundShape);
				const Bind shapeBind = boundShape ? Bind::Srv(*boundShape) : Bind::Unused();
				const auto gatherInputs = [&](Slots& a_slots) {
					if (!built.adaptiveGather)
						return;
					for (std::size_t i = 0; i < kPyramidLevels; ++i) {
						a_slots.gatherColor[i] = Bind::Srv(gatherColor[i]);
						a_slots.gatherCoC[i] = Bind::Srv(gatherCoC[i]);
					}
				};

				gatedDispatch("untouched", programs.untouched, { .out = Bind::Uav(output), .color = Bind::Srv(input) }, gates.untouched);
				gatedDispatch("focus", programs.focus, { .focus = Bind::Uav(focus->Graph()), .color = Bind::Srv(input), .depth = Bind::Srv(a_inputs.depth) },
					gates.focus);
				dispatch("coc", programs.coc,
					{ .coc = Bind::Uav(coc), .color = Bind::Srv(input), .previousFocus = Bind::Srv(focus->Graph()), .depth = Bind::Srv(a_inputs.depth) },
					Groups(width), Groups(height));
				dispatch("downsample", programs.downsample,
					{ .out = Bind::Uav(setupColor), .coc = Bind::Uav(setupCoC), .color = Bind::Srv(input), .cocInput = Bind::Srv(coc) },
					Groups(halfWidth), Groups(halfHeight));
				// The CoC-aware colour pyramid for the fixed gather.
				if (built.adaptiveGather) {
					const auto& reduce = programs.reduceColorCoC;
					for (std::size_t i = 0; i < kPyramidLevels; ++i) {
						dispatch(std::format("reduce-{}", i + 1).c_str(), reduce,
							{ .out = Bind::Uav(gatherColor[i]), .coc = Bind::Uav(gatherCoC[i]), .color = Bind::Srv(i == 0 ? setupColor : gatherColor[i - 1]), .reduceCoCInput = Bind::Srv(i == 0 ? setupCoC : gatherCoC[i - 1]) },
							Groups(gatherSize[i][0]), Groups(gatherSize[i][1]));
					}
				}
				// Flatten, then the separable dilation.
				dispatch("tile-flatten", programs.tileFlatten, { .tile = Bind::Uav(cocTile), .cocInput = Bind::Srv(coc) }, Groups(tileWidth), Groups(tileHeight));
				dispatch("tile-dilate-h", programs.tileDilateH, { .tile = Bind::Uav(cocTileTemporary), .cocTile = Bind::Srv(cocTile) },
					Groups(tileWidth), Groups(tileHeight));
				dispatch("tile-dilate-v", programs.tileDilateV, { .tile = Bind::Uav(cocTileDilated), .cocTile = Bind::Srv(cocTileTemporary) },
					Groups(tileWidth), Groups(tileHeight));
				{
					Slots slots{ .out = Bind::Uav(farLayer), .color = Bind::Srv(setupColor), .bokehShape = shapeBind, .cocHalf = Bind::Srv(setupCoC), .cocTile = Bind::Srv(cocTile) };
					gatherInputs(slots);
					dispatch("far", programs.farPass, slots, Groups(halfWidth), Groups(halfHeight));
				}
				// The near gather reads a colour-only pyramid of the far result.
				if (built.adaptiveGather) {
					const auto& reduce = programs.reduceColor;
					for (std::size_t i = 0; i < kPyramidLevels; ++i) {
						dispatch(std::format("reduce-near-{}", i + 1).c_str(), reduce,
							{ .out = Bind::Uav(gatherColor[i]), .color = Bind::Srv(i == 0 ? farLayer : gatherColor[i - 1]) }, Groups(gatherSize[i][0]),
							Groups(gatherSize[i][1]));
					}
				}
				{
					Slots slots{ .out = Bind::Uav(nearLayer), .color = Bind::Srv(farLayer), .bokehShape = shapeBind, .cocHalf = Bind::Srv(setupCoC), .cocTileDilated = Bind::Srv(cocTileDilated) };
					gatherInputs(slots);
					dispatch("near", programs.nearPass, slots, Groups(halfWidth), Groups(halfHeight));
				}
				// The setup colour takes the filtered near layer.
				dispatch("postfilter", programs.postfilter,
					{ .out = Bind::Uav(farFiltered), .tile = Bind::Uav(setupColor), .color = Bind::Srv(farLayer), .nearBlur = Bind::Srv(nearLayer) },
					Groups(halfWidth), Groups(halfHeight));
				// Straight into the output unless post smoothing follows.
				const Image smooth = built.postSmoothing ? image("PostSmooth", colorFormat, width, height) : Image{};
				dispatch("combine", programs.combine,
					{ .out = Bind::Uav(built.postSmoothing ? smooth : output), .color = Bind::Srv(input), .cocInput = Bind::Srv(coc), .farBlur = Bind::Srv(farFiltered), .nearBlur = Bind::Srv(setupColor) },
					Groups(width), Groups(height));
				if (built.postSmoothing) {
					const Image smooth2 = image("PostSmooth2", colorFormat, width, height);
					dispatch("smooth-1", programs.smooth1, { .out = Bind::Uav(smooth2), .color = Bind::Srv(smooth), .cocInput = Bind::Srv(coc) },
						Groups(width), Groups(height));
					dispatch("smooth-2", programs.smooth2,
						{ .out = Bind::Uav(output), .color = Bind::Srv(smooth), .cocInput = Bind::Srv(coc), .postSmoothInput = Bind::Srv(smooth2) },
						Groups(width), Groups(height));
				}
				a_builder.SetCurrent(output);
				return std::make_shared<DoFRun>(*this, built, constants, samples, std::move(gates), boundShape);
			}

		private:
			friend class DoFRun;

			/** @brief The programs one build's passes use. Those its shape does not use stay null. */
			struct DoFPrograms
			{
				std::shared_ptr<const ComputeProgram> untouched, focus, coc, downsample, reduceColorCoC, tileFlatten, tileDilateH, tileDilateV, farPass, reduceColor, nearPass,
					postfilter, combine, smooth1, smooth2;
			};

			/** @brief The build's passes, from Key's 4 words and Update's 3. */
			static DoFShape Built(const EffectInputs& a_inputs)
			{
				// As DoF::PrepareFrame: a Cinematic Camera lens always gathers and draws no custom shape.
				DoFShape built;
				const bool cameraLens = a_inputs.observed[0] != 0;
				built.adaptiveGather = cameraLens || a_inputs.key[0] != 0;
				built.gatherQuality = static_cast<std::size_t>(a_inputs.key[1]);
				built.postSmoothing = a_inputs.observed[1] != 0;
				built.customShape = !cameraLens && a_inputs.key[2] == 1 && a_inputs.observed[2] != 0;
				return built;
			}

			/** @brief Listed in Programs and built on the programs lane, for the passes a_built has. */
			static DoFPrograms LoadPrograms(ProgramSource& a_programs, const DoFShape& a_built)
			{
				const auto program = [&](const wchar_t* a_entry, bool a_gather = false) {
					std::vector<std::pair<std::string, std::string>> defines;
					if (a_gather)
						defines.emplace_back("GATHER_RING_COUNT", a_built.gatherQuality == 0 ? "4" : "5");
					return a_programs.Compute(kShader, ShaderBindings::Words<DoFBlock>(), std::move(defines), a_entry);
				};
				DoFPrograms programs;
				const bool gather = a_built.adaptiveGather;
				programs.untouched = program(L"CS_Untouched");
				programs.focus = program(L"CS_UpdateFocus");
				programs.coc = program(L"CS_CalculateCoC");
				programs.downsample = program(gather ? L"CS_Downsample" : L"CS_DownsampleLegacy");
				if (gather)
					programs.reduceColorCoC = program(L"CS_ReduceColorCoC");
				programs.tileFlatten = program(L"CS_CoCTileFlatten");
				programs.tileDilateH = program(L"CS_CoCTileDilateH");
				programs.tileDilateV = program(L"CS_CoCTileDilateV");
				programs.farPass = gather ? program(L"CS_FarGather", true) : program(L"CS_FarBlur");
				if (gather)
					programs.reduceColor = program(L"CS_ReduceColor");
				programs.nearPass = gather ? program(L"CS_NearGather", true) : program(L"CS_NearBlur");
				programs.postfilter = program(L"CS_GatherPostfilter");
				programs.combine = program(L"CS_Combiner");
				if (a_built.postSmoothing) {
					programs.smooth1 = program(L"CS_PostSmoothing1");
					programs.smooth2 = program(L"CS_PostSmoothing2AndFocusing");
				}
				return programs;
			}

			std::shared_ptr<GraphResources::Texture2D> shape;  // the last custom aperture. Kept while none is used, since a build may be for older words
			// Focus distance in km, updated in place each frame. It is no declared texture: Physical Lens reads it as a plain
			// resource (its focus readback), and it never changes size.
			std::unique_ptr<GraphResources::Texture2D> focus;
			org::OwnedDescriptorBinding sampler;
			DoF::Frame frame;                                  // this frame's, from Update
			RenderGraph::Frame::TemporalHistory focusHistory;  // the last commit's focus, for the focus snap
		};

		void DoFRun::Commit(const CommitContext& a_commit, PostProcessFeature& a_feature)
		{
			// The chain commits only frames it runs, after Update. Until the revision with a new build is adopted, the frame's
			// constants may name a shape this build does not bind, so they keep to the build's.
			DoF::Frame frame = effect.frame;
			if (!shape.customShape) {
				frame.constants.BokehMode = 0;
				frame.constants.HighlightShape = 0;
			}
			// The focus snaps when DoF did not run the previous frame or the history resets.
			const bool resetFocus = !effect.focusHistory.Valid();
			effect.focusHistory.Written();
			// Without a target the focus stays where it was, so a new target eases in from there. Physical Lens may read it before the first
			// target, so a reset always writes it.
			if (frame.run || resetFocus)
				a_commit.Open(gates.focus, 1);
			if (frame.run)
				for (const auto& gate : gates.blur)
					a_commit.Open(gate.entry, gate.x, gate.y);
			else
				a_commit.Open(gates.untouched, gates.untouchedX, gates.untouchedY);
			a_commit.Write(constants, DoFLatch{ .cb = frame.constants, .resetFocus = resetFocus ? 1u : 0u });
			a_commit.Write(samples, static_cast<DoF&>(a_feature).BokehSamples(frame));
		}
	}

	std::unique_ptr<Effect> MakeDoF() { return std::make_unique<DoFEffect>(); }
}
