
#include "Features/PostProcessing/PostEffect.h"

#include "Features/PostProcessing.h"
#include "Features/PostProcessing/ColorGrading.h"
#include "Globals.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ShaderBindings.h"
#include "State.h"

#include <DirectXPackedVector.h>
#include <rhi_helpers.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>

namespace PostChain
{
	namespace
	{
		constexpr const char* kShader = "PostProcessing/ColorGrading/colorgrading.hlsl";
		constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
		constexpr std::uint32_t kLutGroups = ColorGrading::LUTDim >> 3;
		constexpr std::size_t kExternalSlots = ColorGrading::kMaxExternalLuts * 2;

		// COLOR_GRADING_RESOURCES, then ColorGradingFrame.
		struct ColorBlock
		{
			ShaderBindings::Handle texColor, texLUT, rwLUT, linearSampler;
			std::array<ShaderBindings::Handle, kExternalSlots> externalLuts;  // TexDisplayLut0-3, then TexFinishingLut0-3
			ShaderBindings::Handle colorGradingFrame;
		};

		using ExternalTwins = std::array<std::shared_ptr<GraphResources::Texture3D>, kExternalSlots>;
		using ExternalVersions = std::array<std::uint64_t, kExternalSlots>;

		/** @brief Calls a_use(slot, LUT) for each active external LUT in shader slot order: display slots, then finishing slots. */
		void ForEachActiveLut(const ColorGrading& a_grading, const auto& a_use)
		{
			for (std::size_t i = 0; i < a_grading.activeDisplayLuts.size(); ++i)
				a_use(i, a_grading.activeDisplayLuts[i]);
			for (std::size_t i = 0; i < a_grading.activeFinishingLuts.size(); ++i)
				a_use(ColorGrading::kMaxExternalLuts + i, a_grading.activeFinishingLuts[i]);
		}

		/** @brief The active external LUTs' resource versions by slot. 0 is an empty slot. */
		ExternalVersions ActiveExternalVersions(const ColorGrading& a_grading)
		{
			ExternalVersions versions{};
			ForEachActiveLut(a_grading, [&](std::size_t a_slot, const auto& a_lut) { versions[a_slot] = a_lut.resourceVersion; });
			return versions;
		}

		std::shared_ptr<GraphResources::Texture3D> MakeExternalLut(const ColorGrading::LutVolume& a_volume, std::uint64_t a_version)
		{
			CD3D11_TEXTURE3D_DESC desc(a_volume.format, a_volume.width, a_volume.height, a_volume.depth, 1);
			auto twin = std::make_shared<GraphResources::Texture3D>(desc, std::format("PostProcessing::ColorGrading::ExternalLUT{}", a_version),
				GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
			std::vector<GraphResources::SubresourceData> slices(a_volume.depth);
			for (std::uint32_t z = 0; z < a_volume.depth; ++z)
				slices[z] = { a_volume.bytes.data() + static_cast<std::size_t>(z) * a_volume.slicePitch, a_volume.rowPitch, a_volume.slicePitch };
			twin->Upload(slices);
			return twin;
		}

		/** @brief The built-in grading at full weight, so a build that never ran with the active LUTs never samples a slot it left empty. */
		void DropExternalLuts(ColorGrading::ColorCB& a_data)
		{
			a_data.builtinGradingWeight = 1.0f;
			a_data.displayLutCount = 0;
			a_data.finishingIdentityWeight = 1.0f;
			a_data.finishingLutCount = 0;
		}

		// The curve preview's ramp: one row of CurveSamples RGBA16F texels, read back whole.
		constexpr std::uint32_t kCurveBytes = ColorGrading::CurveSamples * 4 * sizeof(std::uint16_t);
		// A texture readback reserves 16 bytes a texel in its part.
		constexpr std::uint32_t kCurvePartBytes = ColorGrading::CurveSamples * 16;

		/** @brief The curve preview's input: a row of greys from 0 to CurveMaxInput, linear. */
		std::shared_ptr<GraphResources::Texture2D> MakeCurveRamp()
		{
			using DirectX::PackedVector::XMConvertFloatToHalf;
			const CD3D11_TEXTURE2D_DESC desc(kFormat, ColorGrading::CurveSamples, 1, 1, 1);
			std::array<DirectX::PackedVector::XMHALF4, ColorGrading::CurveSamples> texels;
			for (int i = 0; i < ColorGrading::CurveSamples; ++i) {
				const auto grey = XMConvertFloatToHalf(static_cast<float>(i) / static_cast<float>(ColorGrading::CurveSamples - 1) * ColorGrading::CurveMaxInput);
				texels[i] = { grey, grey, grey, XMConvertFloatToHalf(1.0f) };
			}
			auto twin = std::make_shared<GraphResources::Texture2D>(desc, "PostProcessing::ColorGrading::CurveRamp",
				GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
			const GraphResources::SubresourceData row{ texels.data(), sizeof(texels), sizeof(texels) };
			twin->Upload({ &row, 1 });
			return twin;
		}

		/** @brief The preview's R, G and B from the halves of each texel. */
		void TakeCurve(ColorGrading& a_grading, const std::vector<std::byte>& a_bytes)
		{
			if (a_bytes.size() < kCurveBytes)
				return;
			const auto* pixels = reinterpret_cast<const std::uint16_t*>(a_bytes.data());
			for (int i = 0; i < ColorGrading::CurveSamples; ++i) {
				a_grading.curveR[i] = DirectX::PackedVector::XMConvertHalfToFloat(pixels[i * 4 + 0]);
				a_grading.curveG[i] = DirectX::PackedVector::XMConvertHalfToFloat(pixels[i * 4 + 1]);
				a_grading.curveB[i] = DirectX::PackedVector::XMConvertHalfToFloat(pixels[i * 4 + 2]);
			}
		}

		/** @brief A bake repeats until a frame with it reached the GPU with this build. A new build or a new LUT version bakes again. */
		class ColorGradingRun final : public Run
		{
		public:
			ColorGradingRun(const RenderGraph::Frame::DeclaredTexture3D& a_lut, LatchRegion<ColorGrading::ColorCB> a_constants, GateEntry a_bakeGate,
				std::shared_ptr<RunReadback> a_curve, LatchRegion<org::RunReadback::Stamp> a_curveStamp, ExternalTwins a_external,
				ExternalVersions a_externalVersions, std::uint32_t a_tonemapId) :
				lut(a_lut), constants(a_constants), bakeGate(a_bakeGate), curve(std::move(a_curve)), curveStamp(a_curveStamp),
				external(std::move(a_external)), externalVersions(a_externalVersions), tonemapId(a_tonemapId) {}

			void Commit(const CommitContext& a_commit, PostProcessFeature& a_feature) override
			{
				auto& grading = static_cast<ColorGrading&>(a_feature);
				auto data = grading.BuildConstants();
				// This build has its own LUTs bound and its own tonemapper compiled in. Until the build for new ones runs, it keeps the
				// constants it last drew with: the tonemap parameters mean something else to each tonemapper.
				const bool sameLuts = ActiveExternalVersions(grading) == externalVersions;
				if (sameLuts && grading.TonemapId() == tonemapId)
					lastData = data;
				else if (lastData)
					data = *lastData;
				else if (!sameLuts)
					DropExternalLuts(data);
				a_commit.Write(constants, data);
				if (curve) {
					curve->Commit(a_commit, curveStamp);
					TakeCurve(grading, curve->Take(0));
				}
				pending = false;
				// A new LUT version holds only its birth until a bake of it was submitted.
				const auto& adopted = RenderGraph::Frame::Revision::Adopted();
				if (!adopted.Written(lut))
					lutValid = false;
				pendingVersion = adopted.Version(lut);
				// The LUT depends only on the constants, the program and the external LUTs, and a build binds one set of those.
				const bool bake = !data.skipLUT && (!lutValid || std::memcmp(&data, lutKey.data(), sizeof(data)) != 0);
				if (bake) {
					a_commit.Open(bakeGate, kLutGroups, kLutGroups, kLutGroups);
					std::memcpy(pendingKey.data(), &data, sizeof(data));
					pending = true;
				}
			}

			void Executed() override
			{
				if (curve)
					curve->Executed();
				if (!pending)
					return;
				lutKey = pendingKey;
				lutValid = true;
				pending = false;
				RenderGraph::Frame::NoteWritten(lut, pendingVersion);
			}

		private:
			const RenderGraph::Frame::DeclaredTexture3D& lut;  // the effect's, for the session
			LatchRegion<ColorGrading::ColorCB> constants;
			GateEntry bakeGate;
			std::shared_ptr<RunReadback> curve;  // the effect's, null in a build without the curve preview
			LatchRegion<org::RunReadback::Stamp> curveStamp;
			ExternalTwins external;                         // held while the build runs
			ExternalVersions externalVersions;              // what external binds, 0 for an empty slot
			std::uint32_t tonemapId;                        // the tonemapper the programs were compiled with
			std::optional<ColorGrading::ColorCB> lastData;  // the last constants that fit this build's LUTs and tonemapper
			std::array<char, sizeof(ColorGrading::ColorCB)> lutKey{};
			bool lutValid = false;
			// Until Executed.
			std::array<char, sizeof(ColorGrading::ColorCB)> pendingKey{};
			bool pending = false;
			const void* pendingVersion = nullptr;  // the LUT version the bake writes
		};

		/**
		* @brief A gated LUT bake when the constants changed, then the grading draw. With Fusion::Graded Composite draws the grading from the LUT
		* and constants published here. The external LUTs are observed, so a new set builds again, and so is the tonemapper, which is a define.
		*/
		class ColorGradingEffect final : public Effect
		{
		public:
			void Declare(PostProcessFeature& a_feature, RenderGraph::Frame::Dependencies&) override
			{
				using namespace RenderGraph::Frame;
				lut = DeclareTexture3D("PostProcessing::ColorGrading::LUT", DependsOn(), [](const Inputs&) {
						const UINT size = ColorGrading::LUTDim;
						return CD3D11_TEXTURE3D_DESC(kFormat, size, size, size, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS); }, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent }, ExistsWhen(a_feature.enabled));
			}

			const char* Update(PostProcessFeature& a_feature, std::vector<std::uint64_t>& a_observed) override
			{
				auto& grading = static_cast<ColorGrading&>(a_feature);
				UpdateExternalLuts(grading);
				std::ranges::copy(boundVersions, std::back_inserter(a_observed));
				// The curve preview's passes exist only while the menu shows it.
				a_observed.push_back(grading.curvePreviewFrame >= static_cast<std::int64_t>(globals::state->frameCount) - 1 ? 1u : 0u);
				// Last, as LoadPrograms reads it.
				a_observed.push_back(grading.TonemapId());
				return nullptr;
			}

			void Programs(ProgramSource& a_programs, const EffectInputs& a_inputs) override
			{
				LoadPrograms(a_programs, a_inputs);
				if (Grades(a_programs.GetFusion())) {
					a_programs.Publishes(Published::kColorGradingLUT);
					a_programs.Publishes(Published::kColorGradingConstants);
				}
			}

			std::shared_ptr<Run> BuildRun(Builder& a_builder, const EffectInputs& a_inputs) override
			{
				a_builder.Register(*lut);
				for (const auto& twin : bound) {
					if (twin)
						a_builder.Register(*twin);
				}
				auto [bake, grade] = LoadPrograms(a_builder, a_inputs);
				// Fused, Composite draws the grading after this effect's bake, so this effect draws no image of its own.
				const bool fused = Grades(a_builder.GetFusion());
				const auto constants = a_builder.ConstantLatch<ColorGrading::ColorCB>();
				const auto bakeGate = a_builder.Gate();
				const auto linear = Bind::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
				// COLOR_GRADING_RESOURCES order.
				const auto bindings = [&](Bind a_color, Bind a_lut, Bind a_rwLut) {
					std::vector<Bind> list{ a_color, a_lut, a_rwLut, linear };
					for (const auto& twin : bound)
						list.push_back(twin ? Bind::Srv(*twin) : Bind::Unused());
					list.push_back(Bind::Constants(constants));
					return list;
				};
				a_builder.Dispatch({ .name = "lut",
					.program = std::move(bake),
					.bindings = bindings(Bind::Unused(), Bind::Unused(), Bind::Uav(*lut)),
					.gate = bakeGate });
				if (fused) {
					a_builder.Publish(Published::kColorGradingLUT, ImageOf(*lut, kFormat));
					a_builder.PublishLatch(Published::kColorGradingConstants, constants);
				} else {
					auto image = a_builder.CreateImage("PostProcessing::ColorGrading::Output", kFormat, D3D11_BIND_RENDER_TARGET);
					a_builder.Draw({ .name = "draw",
						.program = grade,
						.bindings = bindings(Bind::Srv(a_builder.Current()), Bind::Srv(*lut), Bind::Unused()),
						.target = image });
					a_builder.SetCurrent(image);
				}
				const auto makeRun = [&](std::shared_ptr<RunReadback> a_curve, LatchRegion<org::RunReadback::Stamp> a_stamp) {
					return std::make_shared<ColorGradingRun>(lut, constants, bakeGate, std::move(a_curve), a_stamp, bound, boundVersions,
						static_cast<std::uint32_t>(a_inputs.observed.back()));
				};
				if (!a_inputs.observed[a_inputs.observed.size() - 2])
					return makeRun(nullptr, {});
				// The curve preview: the same program and constants over the ramp, into one row, then read back.
				if (!curve)
					curve = RunReadback::Create("PostProcessing::ColorGrading::CurveReadback", { kCurvePartBytes });
				if (!ramp)
					ramp = MakeCurveRamp();
				const auto curveStamp = curve->BuildStamp(a_builder);
				a_builder.Register(*ramp);
				constexpr auto samples = static_cast<UINT>(ColorGrading::CurveSamples);
				const auto curveImage = a_builder.CreateImage("PostProcessing::ColorGrading::Curve", kFormat, D3D11_BIND_RENDER_TARGET, samples, 1);
				a_builder.Draw({ .name = "curve",
					.program = std::move(grade),
					.bindings = bindings(Bind::Srv(*ramp), Bind::Srv(*lut), Bind::Unused()),
					.target = curveImage });
				curve->AddTexture(a_builder, "curve-readback", 0, curveImage.graph.Plain(), samples, 1);
				return makeRun(curve, curveStamp);
			}

		private:
			/** @brief Makes the active external LUTs graph textures, one per resource version. */
			void UpdateExternalLuts(ColorGrading& a_grading)
			{
				a_grading.ResolveActiveExternalLuts();
				bound = {};
				boundVersions = ActiveExternalVersions(a_grading);
				std::unordered_map<std::uint64_t, std::shared_ptr<GraphResources::Texture3D>> kept;
				ForEachActiveLut(a_grading, [&](std::size_t a_slot, const auto& a_lut) {
					auto& twin = kept[a_lut.resourceVersion];
					if (!twin) {
						const auto found = externalLuts.find(a_lut.resourceVersion);
						twin = found != externalLuts.end() ? found->second : MakeExternalLut(*a_lut.volume, a_lut.resourceVersion);
					}
					bound[a_slot] = twin;
				});
				// A build's run holds the textures it binds, so the effect keeps only the active ones.
				externalLuts = std::move(kept);
			}

			struct GradingPrograms
			{
				std::shared_ptr<const ComputeProgram> bake;
				std::shared_ptr<const RasterProgram> grade;
			};

			/** @brief The tonemapper is the last word Update observed. */
			static GradingPrograms LoadPrograms(ProgramSource& a_programs, const EffectInputs& a_inputs)
			{
				const std::vector<std::pair<std::string, std::string>> defines{ { "TONEMAP_FUNC", std::string(ColorGrading::TonemapFunctionName(static_cast<std::uint32_t>(a_inputs.observed.back()))) } };
				return { .bake = a_programs.Compute(kShader, ShaderBindings::Words<ColorBlock>(), defines, L"CSLUTGen"),
					// The grading vertex stage computes the white balance once per draw (colorgrading.hlsl, VSColorGrading).
					.grade = a_programs.RasterTargets(kShader, ShaderBindings::Words<ColorBlock>(), { RasterProgram::Target{ .format = rhi::helpers::ToRHI(kFormat) } }, defines,
						L"PSColorGrading", kShader, L"VSColorGrading") };
			}

			RenderGraph::Frame::DeclaredTexture3D lut;
			std::shared_ptr<GraphResources::Texture2D> ramp;                                             // the curve preview's input: the same data for the session
			std::shared_ptr<RunReadback> curve;                                                          // kept across builds
			std::unordered_map<std::uint64_t, std::shared_ptr<GraphResources::Texture3D>> externalLuts;  // by resource version, from Update
			ExternalTwins bound;                                                                         // in shader slot order, from Update
			ExternalVersions boundVersions{};
		};
	}

	std::unique_ptr<Effect> MakeColorGrading() { return std::make_unique<ColorGradingEffect>(); }
}
