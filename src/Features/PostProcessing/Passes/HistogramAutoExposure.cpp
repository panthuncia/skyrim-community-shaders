
#include "Features/PostProcessing/PostEffect.h"

#include "Features/DrawcallLimitFix.h"
#include "Features/LinearLighting.h"
#include "Features/PostProcessing/HistogramAutoExposure.h"
#include "Globals.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace PostChain
{
	namespace
	{
		constexpr const char* kShader = "PostProcessing/HistogramAutoExposure/histogram.cs.hlsl";
		constexpr std::uint32_t kBins = 256;

		// HISTOGRAM_RESOURCES order, every entry.
		struct HistogramBlock
		{
			SharedConstants::Handles shared;
			ShaderBindings::Handle texColor, rwHistogram, rwAdaptation;
			ShaderBindings::Latch autoExposure;
		};

		// The two parts of the readback.
		enum Part : std::uint32_t
		{
			kHistogramPart,
			kAdaptationPart,
		};

		D3D11_BUFFER_DESC StructuredDesc(UINT a_count, UINT a_stride)
		{
			CD3D11_BUFFER_DESC desc(a_count * a_stride, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, a_stride);
			return desc;
		}

		/**
		* @brief The histogram and adaptation are history buffers owned here, for the session.
		* They are declared buffers of a fixed size, made once at Declare, so they follow no variable and get no version. Their first
		* frame opens a gated CS_Reset, until a frame with it was submitted. After a shader reload the adaptation starts over the same
		* way, through the constants. The readback stays a per-frame, late-bound value: its passes copy every run, so a kept recording
		* replays them, and the pre-exposure takes what arrived.
		*/
		class HistogramAutoExposureEffect final : public Effect
		{
		public:
			void Declare(PostProcessFeature&, RenderGraph::Frame::Dependencies&) override
			{
				using namespace RenderGraph::Frame;
				// The chain binds their graph resources, so they keep one version for the session (no one-element version while off).
				const GraphResources::Options history{ .lifetime = GraphResources::Lifetime::History };
				histogram = DeclareBuffer("PostProcessing::HistogramAutoExposure::Histogram", {}, [](const Inputs&) { return StructuredDesc(kBins, sizeof(std::uint32_t)); }, history);
				adaptation = DeclareBuffer("PostProcessing::HistogramAutoExposure::Adaptation", {}, [](const Inputs&) { return StructuredDesc(1, sizeof(float)); }, history);
				// New buffers hold nothing yet.
				fill.Request();
			}

			const char* Update(PostProcessFeature& a_feature, std::vector<std::uint64_t>&) override
			{
				// The adaptation starts over after a shader recompile.
				if (std::exchange(static_cast<HistogramAutoExposure&>(a_feature).restartRequested, false))
					restart.Request();
				return nullptr;
			}

			void Programs(ProgramSource& a_programs, const EffectInputs&) override
			{
				LoadPrograms(a_programs);
				a_programs.Publishes(Published::kAdaptation);
				a_programs.Publishes(Published::kAutoExposureConstants);
			}

			std::shared_ptr<Run> BuildRun(Builder& a_builder, const EffectInputs&) override
			{
				if (!readback)
					readback = RunReadback::Create("PostProcessing::HistogramAutoExposure::Readback",
						{ kBins * static_cast<std::uint32_t>(sizeof(std::uint32_t)), static_cast<std::uint32_t>(sizeof(float)) });
				const auto stamp = readback->BuildStamp(a_builder);
				a_builder.Register(*histogram);
				a_builder.Register(*adaptation);

				auto programs = LoadPrograms(a_builder);
				const auto constants = a_builder.ConstantLatch<HistogramAutoExposure::AutoExposureCB>();
				const auto input = a_builder.Current();
				const auto shape = a_builder.GetShape();
				const auto groups = HistogramAutoExposure::HistogramGroups(shape.width, shape.height);

				// Gated, so it runs only on a committed frame that opened it: the buffers' first frame. It reads no constants.
				const auto resetGate = a_builder.Gate();
				a_builder.Dispatch({ .name = "reset",
					.program = std::move(programs.reset),
					.bindings = { Bind::Shared(), Bind::Unused(), Bind::Uav(histogram->Graph()), Bind::Uav(adaptation->Graph()), Bind::Latch(constants) },
					.gate = resetGate });
				a_builder.Dispatch({ .name = "histogram",
					.program = std::move(programs.histogram),
					.bindings = { Bind::Shared(), Bind::Srv(input), Bind::Uav(histogram->Graph()), Bind::Uav(adaptation->Graph()), Bind::Latch(constants) },
					.groups = { groups[0], groups[1], 1 } });
				// Before CS_Average clears the histogram.
				readback->AddBuffer(a_builder, "histogram-readback", kHistogramPart, histogram->Graph());
				a_builder.Dispatch({ .name = "average",
					.program = std::move(programs.average),
					.bindings = { Bind::Shared(), Bind::Unused(), Bind::Uav(histogram->Graph()), Bind::Uav(adaptation->Graph()), Bind::Latch(constants) } });
				readback->AddBuffer(a_builder, "adaptation-readback", kAdaptationPart, adaptation->Graph());
				a_builder.Publish(Published::kAdaptation, Image{ adaptation->Graph(), DXGI_FORMAT_UNKNOWN });
				a_builder.PublishLatch(Published::kAutoExposureConstants, constants);
				return MakeRun(
					[this, constants, stamp, resetGate](const CommitContext& a_commit, PostProcessFeature& a_feature) {
						auto& exposure = static_cast<HistogramAutoExposure&>(a_feature);
						const bool filling = fill.Due(), restarting = restart.Due();
						if (filling) {
							a_commit.Open(resetGate, 1);
							fill.Take();
						}
						if (restarting)
							restart.Take();
						// A menu keeps one picture of the world, the last one drawn before the load hold ends. The eye must be adapted in it, as
						// it cannot adapt later: the map opened in a dark room would stay overexposed.
						const bool stillPicture = RenderGraph::Frame::Driver::Current().kind == RenderGraph::Frame::Kind::FrozenWorld && DrawcallLimitFix::PresentsHeld();
						a_commit.Write(constants, exposure.Constants(filling || restarting || stillPicture));
						readback->Commit(a_commit, stamp);
						TakeReadbacks(exposure);
					},
					[this] { readback->Executed(); });
			}

		private:
			struct ExposurePrograms
			{
				std::shared_ptr<const ComputeProgram> reset, histogram, average;
			};

			/** @brief Listed in Programs and built on the programs lane. */
			static ExposurePrograms LoadPrograms(ProgramSource& a_programs)
			{
				const auto words = ShaderBindings::Words<HistogramBlock>();
				return { .reset = a_programs.Compute(kShader, words, {}, L"CS_Reset"),
					.histogram = a_programs.Compute(kShader, words, {}, L"CS_Histogram"),
					.average = a_programs.Compute(kShader, words, {}, L"CS_Average") };
			}

			/**
			* @brief Moves arrived readbacks into the UI values and the pre-exposure metering. Every run copies both parts.
			* Only what the settings UI or the metering under linear lighting wants is taken.
			*/
			void TakeReadbacks(HistogramAutoExposure& a_exposure)
			{
				const auto wanted = a_exposure.WantedReadbacks();
				const bool metering = globals::features::linearLighting.IsLinearLightingActive();
				const auto bins = readback->Take(kHistogramPart);
				if (wanted.histogram && bins.size() >= sizeof(std::uint32_t) * kBins)
					std::memcpy(a_exposure.histogramData.data(), bins.data(), sizeof(std::uint32_t) * kBins);
				const auto adapted = readback->Take(kAdaptationPart);
				if ((wanted.adaptation || metering) && adapted.size() >= sizeof(float)) {
					float value = 0.0f;
					std::memcpy(&value, adapted.data(), sizeof(value));
					// The adaptation meters the next frames' pre-exposure.
					// A per-frame value: it reaches the frame through State::UpdateSharedData, never a revision.
					if (std::isfinite(value) && value > 0.0f)
						a_exposure.preExposureLuminance = value;
					a_exposure.adaptationValue = value;
					a_exposure.adaptationReadbackFrame = static_cast<int64_t>(globals::state->frameCount);
				}
			}

			RenderGraph::Frame::DeclaredBuffer histogram;
			RenderGraph::Frame::DeclaredBuffer adaptation;
			std::shared_ptr<RunReadback> readback;  // kept across builds
			RenderGraph::Frame::OneShot fill{ "the auto exposure buffers' first fill" };
			RenderGraph::Frame::OneShot restart{ "the auto exposure's restart" };  // the adaptation starts over
		};
	}

	std::unique_ptr<Effect> MakeHistogramAutoExposure() { return std::make_unique<HistogramAutoExposureEffect>(); }
}
