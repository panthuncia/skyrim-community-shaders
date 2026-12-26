// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/PostProcessing/PostEffect.h"

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "Features/PostProcessing.h"
#include "Features/PostProcessing/HistogramAutoExposure.h"
#include "Features/PostProcessing/LocalExposure.h"
#include "Features/PostProcessing/PhysicalLens.h"
#include "Globals.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "State.h"

#include <ORGModuleServices/Passes/GenerateMipsPass.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/LatchBlock.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/Buffers/VersionedBuffer.h>
#include <rhi_helpers.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <span>

/*
* Physical Lens on the ORG post chain: the camera focus, the lens model, the
* image mapping, the diffraction starburst and the ghosts. The effect writes no chain image. Composite reads its published
* mapping, ghosts and diffraction outputs.
*
* Every pass may be replayed from a kept recording on a run whose commit did not open it. Direct dispatches then read zero
* group counts from the run gate. Indirect dispatches and draws read their counts from GPU buffers, which a copy from the
* effect's latch block seeds on every run; a run without that work seeds zeros.
*/

namespace PostChain
{
	namespace
	{
		constexpr const char* kFocusShader = "PostProcessing/PhysicalLensImaging/focus.cs.hlsl";
		constexpr const char* kTraceShader = "PostProcessing/PhysicalLensImaging/trace.cs.hlsl";
		constexpr const char* kDetailShader = "PostProcessing/PhysicalLensImaging/diffraction_detail.cs.hlsl";
		constexpr const char* kWaveShader = "PostProcessing/PhysicalLensImaging/diffraction.cs.hlsl";
		constexpr const char* kAmplitudeShader = "PostProcessing/PhysicalLensImaging/diffraction_amplitude.cs.hlsl";
		constexpr const char* kSourcesShader = "PostProcessing/PhysicalLensImaging/diffraction_sources.cs.hlsl";
		constexpr const char* kTailShader = "PostProcessing/PhysicalLensImaging/diffraction_tail.cs.hlsl";
		constexpr const char* kFlareShader = "PostProcessing/PhysicalLensFlare/flare.cs.hlsl";
		constexpr const char* kPlanningShader = "PostProcessing/PhysicalLensFlare/planning.cs.hlsl";
		constexpr const char* kBeamTraceShader = "PostProcessing/PhysicalLensFlare/beam.trace.cs.hlsl";
		constexpr const char* kGhostWaveShader = "PostProcessing/PhysicalLensFlare/ghost_wave.cs.hlsl";
		constexpr const char* kResolveShader = "PostProcessing/PhysicalLensFlare/area.resolve.cs.hlsl";
		constexpr const char* kBeamShader = "PostProcessing/PhysicalLensFlare/beam.hlsl";

		constexpr DXGI_FORMAT kFocusFormat = DXGI_FORMAT_R32_FLOAT;
		constexpr DXGI_FORMAT kMappingFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;
		// As DoF: a commit cannot tell whether its epoch runs the new build yet, so the focus restarts for a few commits.
		constexpr std::uint32_t kFocusResetCommits = 4;

		constexpr std::uint32_t Align256(std::uint32_t a_bytes) { return (a_bytes + 255u) & ~255u; }

		using Parameters = PhysicalLensOptics::Parameters;
		using std::uint32_t;

		// The effect's own latch block: the large blocks, each copied into a constant buffer before its readers, and the seeds
		// of the GPU-written indirect arguments.
		constexpr uint32_t kImagingOffset = 0;
		constexpr uint32_t kImagingBytes = sizeof(PhysicalLensImaging::GPUParameters);
		constexpr uint32_t kTableOffset = Align256(kImagingOffset + kImagingBytes);
		constexpr uint32_t kTableBytes = sizeof(PhysicalLensImaging::CameraTableParameters);
		constexpr uint32_t kLensOffset = Align256(kTableOffset + kTableBytes);
		constexpr uint32_t kLensBytes = sizeof(Parameters);
		constexpr uint32_t kWaveSeedOffset = Align256(kLensOffset + kLensBytes);
		constexpr uint32_t kWaveSeedBytes = 16;
		constexpr uint32_t kGhostSeedOffset = kWaveSeedOffset + kWaveSeedBytes;
		constexpr uint32_t kGhostSeedBytes = 128;
		constexpr uint32_t kPlanSeedOffset = kGhostSeedOffset + kGhostSeedBytes;
		constexpr uint32_t kPlanSeedBytes = 16;
		constexpr uint32_t kUploadBytes = Align256(kPlanSeedOffset + kPlanSeedBytes);
		constexpr const char* kImagingName = "PostProcessing::PhysicalLens::ReverseOptics";
		constexpr const char* kTableName = "PostProcessing::PhysicalLens::MappingParameters";
		constexpr const char* kLensName = "PostProcessing::PhysicalLens::Parameters";

		// The seeds of the ghost arguments: TraceBeams/ShadeBeams at 0, the fine draw at 12 (read as a non-indexed
		// draw: count, instances, then two zero words), RequestPlans/ExpandCachedJobs at 32, ReduceGhosts at 48, the area draws at 64 + 20k.
		constexpr std::array<uint32_t, 32> kGhostSeed{ (PhysicalLensOptics::Vertices + 63) / 64, 0, 3, PhysicalLensOptics::BeamDrawVertices, 0, 0, 0, 0, 1, 0, 1,
			0, 1, 0, 3, 0, PhysicalLensOptics::BeamDrawVertices, 0, 0, 0, 0, PhysicalLensOptics::BeamDrawVertices, 0, 0, 0, 0,
			PhysicalLensOptics::BeamDrawVertices, 0, 0, 0, 0, 0 };
		constexpr std::array<uint32_t, 4> kPlanSeed{ 0, 1, 1, 0 };
		constexpr std::array<uint32_t, 4> kWaveSeed{ 0, 12, 0, 0 };

		constexpr uint32_t kPlanCount = 65 * PhysicalLensOptics::MaxPaths;
		constexpr uint32_t kAtlasMips = std::bit_width(PhysicalLensGhostWave::Size);

		// FOCUS_RESOURCES order.
		struct FocusBlock
		{
			SharedConstants::Handles shared;
			ShaderBindings::Latch focusParameters;
			ShaderBindings::Handle depth, previous, linearSampler, focus;
		};

		// The word of each handle in the lens shaders' push blocks, in the order of their resource lists. A latch takes two words.
		// trace.cs.hlsl has the first three, and diffraction.cs.hlsl adds the others.
		namespace Wave
		{
			enum : uint32_t
			{
				kImaging,
				kCameraTable,
				kCameraMaps,
				kTraceWords,
				kDiffraction = kTraceWords,
				kPupil = kDiffraction + 2,
				kInput,
				kTransform,
				kPsf,
				kKernel,
				kMax,
				kWords
			};
		}
		// flare.cs.hlsl, planning.cs.hlsl and beam.trace.cs.hlsl.
		namespace Flare
		{
			enum : uint32_t
			{
				kLens,
				kPaths,
				kAdaptation,
				kExposure,
				kScene = kExposure + 2,
				kSources,
				kCandidates,
				kSelected,
				kRegions,
				kOutRays,
				kOutBundles,
				kOutJobs,
				kArguments,
				kJobs,
				kPupils,
				kOutPupils,
				kRays,
				kOutPlans,
				kPlans,
				kPlanStatus,
				kPlanRequests,
				kRequestedPlans,
				kWords
			};
		}
		// diffraction_sources.cs.hlsl.
		namespace WaveSource
		{
			enum : uint32_t
			{
				kLens,
				kPaths,
				kAdaptation,
				kExposure,
				kKernel = kExposure + 2,
				kDiffraction,
				kMaxDensity = kDiffraction + 2,
				kTileMapping,
				kRegions,
				kSources,
				kMapping,
				kOutSources,
				kWaveSources,
				kOutTiles,
				kDispatch,
				kWorkTiles,
				kWords
			};
		}
		// ghost_wave.cs.hlsl. Its stage starts on a 16-byte boundary, as in a constant buffer.
		namespace GhostWave
		{
			enum : uint32_t
			{
				kField,
				kMaterial,
				kOutField,
				kAtlas,
				kOutMaterial,
				kConstants,
				kStage = 8,
				kWords = 12
			};
		}
		constexpr uint32_t kTailWords = 9;
		constexpr uint32_t kBeamWords = 16;
		constexpr uint32_t kResolveWords = 8;

		struct Placed
		{
			uint32_t word;
			Bind bind;
		};

		/** @brief A push block of a_words with the entries an entry point reads. The others stay unused. */
		std::vector<Bind> PushBlock(uint32_t a_words, const std::vector<Placed>& a_entries)
		{
			std::vector<Bind> block;
			for (uint32_t word = 0; word < a_words; ++word) {
				const auto entry = std::ranges::find(a_entries, word, &Placed::word);
				block.push_back(entry == a_entries.end() ? Bind::Unused() : entry->bind);
				if (block.back().kind == Bind::Kind::Latch)
					++word;
			}
			return block;
		}

		/**
		* @brief A buffer whose contents change rarely, such as the ghost paths. Each change is a new version that joins a frame
		* revision: uploaded off the render thread while the old version stays current, then adopted at a frame's Begin with every
		* stage that declares the buffer. Nothing waits: readers use the adopted version until then.
		*/
		class RevisedBuffer
		{
		public:
			/** @brief Throws when the buffer cannot be made. */
			RevisedBuffer(const std::string& a_name, uint32_t a_elements, uint32_t a_stride) :
				elements(a_elements)
			{
				auto first = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Persistent, a_elements, a_stride, false);
				first->SetName(a_name);
				first->Materialize();
				versions = org::VersionedBuffer::Create(std::move(first));
			}

			const std::shared_ptr<org::VersionedBuffer>& Versions() const { return versions; }

			/** @brief The payload of the adopted version: what the caller passed with its bytes. Null until one is adopted. */
			std::shared_ptr<const void> Current() const { return RenderGraph::Frame::Revision::AdoptedPayload(*versions); }

			/** @brief A new version of a_bytes for the next frame revision. Only the newest waiting bytes are uploaded. Any thread. */
			void Publish(std::vector<std::byte> a_bytes, std::shared_ptr<const void> a_payload)
			{
				RenderGraph::Frame::Revision::PublishBuffer(versions, elements, std::move(a_bytes), std::move(a_payload));
			}

		private:
			uint32_t elements = 0;
			std::shared_ptr<org::VersionedBuffer> versions;
		};

		/** @brief A device-local buffer with a CBV over a_bytes rounded to 256, as SharedConstants makes its blocks. */
		std::shared_ptr<org::Buffer> MakeConstantBuffer(uint32_t a_bytes, const char* a_name)
		{
			const uint32_t size = Align256(a_bytes);
			auto buffer = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, size);
			org::BufferBase::DescriptorRequirements views{};
			views.createCBV = true;
			views.cbvDesc = { 0, size };
			buffer->SetDescriptorRequirements(views);
			buffer->SetName(a_name);
			buffer->Materialize();
			return buffer;
		}

		/** @brief A structured buffer with an SRV and a UAV. */
		std::shared_ptr<org::Buffer> MakeStructured(uint32_t a_count, uint32_t a_stride, const char* a_name)
		{
			auto buffer = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::Persistent, a_count, a_stride, true);
			buffer->SetName(a_name);
			buffer->Materialize();
			return buffer;
		}

		/** @brief A raw buffer with raw SRV and UAV views, also read as indirect arguments. */
		std::shared_ptr<org::Buffer> MakeRaw(uint32_t a_bytes, const char* a_name)
		{
			auto buffer = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, a_bytes, true);
			org::BufferBase::DescriptorRequirements views{};
			views.createSRV = views.createUAV = true;
			views.srvDesc.dimension = rhi::SrvDim::Buffer;
			views.srvDesc.buffer.kind = rhi::BufferViewKind::Raw;
			views.srvDesc.buffer.numElements = a_bytes / 4;
			views.uavDesc.dimension = rhi::UavDim::Buffer;
			views.uavDesc.buffer.kind = rhi::BufferViewKind::Raw;
			views.uavDesc.buffer.numElements = a_bytes / 4;
			buffer->SetDescriptorRequirements(views);
			buffer->SetName(a_name);
			buffer->Materialize();
			return buffer;
		}

		D3D11_TEXTURE2D_DESC TextureDesc(UINT a_width, UINT a_height, UINT a_slices, DXGI_FORMAT a_format, UINT a_mips = 1,
			UINT a_bind = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS)
		{
			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = a_width;
			desc.Height = a_height;
			desc.MipLevels = a_mips;
			desc.ArraySize = a_slices;
			desc.Format = a_format;
			desc.SampleDesc = { 1, 0 };
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = a_bind;
			return desc;
		}

		/** @brief The model fields of the flare constants, which the ghost paths were built for. */
		void CopyModel(Parameters& a_to, const Parameters& a_model)
		{
			a_to.surfaceCount = a_model.surfaceCount;
			a_to.surfaces = a_model.surfaces;
			a_to.pathCount = a_model.pathCount;
			a_to.sensorZ = a_model.sensorZ;
			a_to.focalLength = a_model.focalLength;
			a_to.pupilRadius = a_model.pupilRadius;
			a_to.coating = a_model.coating;
		}

		/** @brief ghost_wave.cs.hlsl's GhostWaveConstants: the cache's aperture and surface. */
		struct GhostWaveLatch
		{
			std::array<float, 4> aperture{}, surface{};
		};

		using MipGroups = std::array<org::services::GenerateMipsGroups, kAtlasMips - 1>;

		using Defines = std::vector<std::pair<std::string, std::string>>;

		const Defines& AreaDefines()
		{
			static const Defines s_defines{ { "PHYSICAL_LENS_AREA_LAYERS", "1" } };
			return s_defines;
		}

		const Defines& PlanningDefines()
		{
			static const Defines s_defines{ { "PHYSICAL_LENS_PLANNING", "1" } };
			return s_defines;
		}

		/** @brief The beam raster programs: two bands, the packed blue and violet, and the area layers. */
		struct BeamPrograms
		{
			std::shared_ptr<const RasterProgram> fine, violet, broad;
		};

		BeamPrograms LoadBeamPrograms(ProgramSource& a_programs)
		{
			const auto additive = [](DXGI_FORMAT a_format) {
				return RasterProgram::Target{ .format = rhi::helpers::ToRHI(a_format),
					.blend = { .enable = true,
						.srcColor = rhi::BlendFactor::One,
						.dstColor = rhi::BlendFactor::One,
						.colorOp = rhi::BlendOp::Add,
						.srcAlpha = rhi::BlendFactor::One,
						.dstAlpha = rhi::BlendFactor::One,
						.alphaOp = rhi::BlendOp::Add } };
			};
			const auto program = [&](const wchar_t* a_entry, DXGI_FORMAT a_format) {
				return a_programs.RasterTargets(kBeamShader, kBeamWords, { additive(a_format) }, AreaDefines(), a_entry, kBeamShader, L"VSMain");
			};
			return { program(L"PSMain", DXGI_FORMAT_R32_FLOAT), program(L"PSPackedViolet", DXGI_FORMAT_R32G32_FLOAT),
				program(L"PSArea", DXGI_FORMAT_R32G32B32A32_FLOAT) };
		}

		/**
		* @brief Every program the lens's builds use, whichever parts are on. A fixed list, so a part that turns on needs no
		* compile: the first chain plan builds them all on the programs lane.
		*/
		void ListLensPrograms(ProgramSource& a_programs)
		{
			a_programs.Compute(kFocusShader, ShaderBindings::Words<FocusBlock>(), {}, L"UpdateFocus");
			a_programs.Compute(kTraceShader, Wave::kTraceWords, {}, L"BuildCameraMaps");
			for (const auto* entry : { L"Extract", L"PrepareRegions", L"ExtractLayers", L"SelectSources" })
				a_programs.Compute(kFlareShader, Flare::kWords, {}, entry);
			for (const auto* entry : { L"BuildDetailedPupil", L"TransformDetailed", L"NormalizeDetailed", L"PrefixDetailed" })
				a_programs.Compute(kDetailShader, Wave::kWords, {}, entry);
			a_programs.Compute(kAmplitudeShader, Wave::kWords, {}, L"FilterAmplitudeSpectrum");
			for (const auto* entry : { L"PrefixTail", L"BuildCoreKernel", L"BuildWaveMax", L"ReduceWaveMax" })
				a_programs.Compute(kWaveShader, Wave::kWords, {}, entry);
			a_programs.Compute(kSourcesShader, WaveSource::kWords, {}, L"BuildWaveSources");
			a_programs.Compute(kSourcesShader, WaveSource::kWords, {}, L"BuildWaveTiles");
			a_programs.Compute(kTailShader, kTailWords, {}, L"BuildWaveTail");
			for (const auto* entry : { L"BuildMaterial", L"BuildField", L"Transform", L"Accumulate" })
				a_programs.Compute(kGhostWaveShader, GhostWave::kWords, {}, entry);
			a_programs.Compute(kFlareShader, Flare::kWords, AreaDefines(), L"BuildJobs");
			for (const auto* entry : { L"ClearPlanStatus", L"RequestPlans", L"BakeRequestedPlans", L"ExpandCachedJobs" })
				a_programs.Compute(kPlanningShader, Flare::kWords, {}, entry);
			a_programs.Compute(kBeamTraceShader, Flare::kWords, PlanningDefines(), L"TraceBeams");
			a_programs.Compute(kBeamTraceShader, Flare::kWords, AreaDefines(), L"ShadeBeams");
			a_programs.Compute(kFlareShader, Flare::kWords, PlanningDefines(), L"ReduceGhosts");
			a_programs.Compute(kResolveShader, kResolveWords, {}, L"ResolveArea");
			LoadBeamPrograms(a_programs);
		}

		/** @brief The resources sized by the chain's input. Each build holds the set it was built with. */
		struct LensSized
		{
			uint32_t width = 0, height = 0;
			std::array<uint32_t, 2> ghostSize{ 1, 1 };
			std::shared_ptr<org::Buffer> waveTiles, waveWorkTiles;
			std::unique_ptr<GraphResources::Texture2D> waveRadiance, ghosts, blueViolet;
			std::array<std::unique_ptr<GraphResources::Texture2D>, 3> areaLayers;
		};

		class PhysicalLensEffect;

		/** @brief What one build's commits use: the parts it was built with, its regions and gate entries, and its sized resources. */
		class LensRun final : public Run
		{
		public:
			explicit LensRun(PhysicalLensEffect& a_effect) :
				effect(a_effect) {}

			void Commit(const CommitContext& a_commit, PostProcessFeature& a_feature) override;
			void Executed(PostProcessFeature& a_feature) override;

			PhysicalLensEffect& effect;
			std::shared_ptr<const LensSized> sized;
			// The parts the build holds, from its key: the image mapping, the starburst and the ghosts.
			bool imageEffects = false, waveOn = false, ghostsOn = false;
			bool publishes = false;  // any part is on, so Composite draws the lens
			bool hasExposure = false, ownFocus = true;
			bool hasLocalExposure = false;  // Local Exposure is in the chain, so Composite exposes the scene with its setting
			uint32_t focusReset = 0;
			LatchRegion<org::RunReadback::Stamp> stamp;
			LatchRegion<PhysicalLens::FocusInputs> focusConstants;
			LatchRegion<PhysicalLensImaging::DiffractionParameters> diffraction;
			LatchRegion<GhostWaveLatch> ghostWaveLatch;
			LatchRegion<MipGroups> mipGroups;
			GateEntry focusGate, mappingGate, imagingEntry, lensEntry, extractEntry, extractOneEntry, waveOneEntry, waveTilesEntry, waveTailEntry;
			GateEntry ghostEntry, jobsEntry, planClearEntry, resolveEntry, ghostMaterialEntry, ghostFieldEntry, ghostTransformEntry;
			std::vector<std::pair<GateEntry, std::array<uint32_t, 3>>> cacheEntries;
		};

		/** @brief The key words: the image mapping, the starburst and the ghosts (Intensity above zero). */
		struct LensParts
		{
			bool imageEffects = false, diffraction = false, ghosts = false;

			bool Any() const { return imageEffects || diffraction || ghosts; }

			static std::optional<LensParts> Of(std::span<const std::uint64_t> a_key)
			{
				if (a_key.size() < 3)
					return std::nullopt;
				return LensParts{ a_key[0] != 0, a_key[1] != 0, a_key[2] != 0 };
			}
		};

		/**
		* @brief The chain declares it on ImageEffects, Diffraction and the ghosts being on (a
		* variable derived from Intensity above zero), so each build holds the passes of its parts. The lens model (preset,
		* f-number, focus, zoom, coating) is CPU input: it reaches the latch and the caches, never a build. The caches (mapping,
		* diffraction, ghost wave, planning status) are persistent resources remade through gated passes only when their inputs
		* change; a request repeats until a frame with it reached the GPU. The camera focus is DoF's published focus or this
		* effect's own, read back without a wait. The ghost paths are a revised buffer: the ghosts use the model of the version the
		* adopted revision holds.
		*/
		class PhysicalLensEffect final : public Effect
		{
		public:
			void Declare(PostProcessFeature& a_feature, RenderGraph::Frame::Dependencies& a_dependencies) override
			{
				namespace RF = RenderGraph::Frame;
				auto& settings = static_cast<PhysicalLens&>(a_feature).settings;
				ghostsVariable = RF::DeriveFromSetting<float>("PostProcessing.PhysicalLens.ghosts", settings.Intensity,
					[](const float& a_intensity) { return a_intensity > 0.f ? 1u : 0u; });
				for (const auto& dependency : RF::DependsOn(settings.ImageEffects, settings.Diffraction, ghostsVariable))
					a_dependencies.push_back(dependency);
				// The atlas's mip program has no inputs, so it is built once, before the first revision.
				if (auto* host = RenderGraphRuntime::Get().Host())
					generateMips = RF::DeclareProgram("PostProcessing::PhysicalLens::GenerateMips", RF::Dependencies{}, [](const RF::Inputs&) { return 0u; }, [device = org::host::Device(*host)](const unsigned&) { return ComputeProgram::Load(device, ComputeProgram::GenerateMips(false)); });
			}

			void Key(const RenderGraph::Frame::Inputs& a_values, const PostProcessFeature& a_feature, std::vector<std::uint64_t>& a_key) override
			{
				const auto& settings = static_cast<const PhysicalLens&>(a_feature).settings;
				a_key.push_back(a_values.Get(settings.ImageEffects) ? 1u : 0u);
				a_key.push_back(a_values.Get(settings.Diffraction) ? 1u : 0u);
				a_key.push_back(a_values.Get(ghostsVariable) != 0 ? 1u : 0u);
			}

			const char* Update(PostProcessFeature& a_feature, std::vector<std::uint64_t>&) override
			{
				auto& lens = static_cast<PhysicalLens&>(a_feature);
				lens.SanitizeSettings();
				// As Draw, the aspect of the chain's input, which has kMAIN's adopted size.
				namespace Targets = RenderGraph::Engine::Targets;
				const auto mainDesc = Targets::Desc(Targets::Colour(static_cast<std::uint32_t>(RE::RENDER_TARGETS::kMAIN)));
				if (!mainDesc.Width)
					return "kMAIN is missing";
				aspect = static_cast<float>(mainDesc.Width) / static_cast<float>((std::max)(mainDesc.Height, 1u));
				return nullptr;
			}

			void Programs(ProgramSource& a_programs, const EffectInputs& a_inputs) override
			{
				ListLensPrograms(a_programs);
				const auto parts = LensParts::Of(a_inputs.key);
				if (!parts || !parts->Any())
					return;
				a_programs.Publishes(Published::kPhysicalLensDiffraction);
				a_programs.Publishes(Published::kPhysicalLensMapping);
				if (parts->diffraction || parts->ghosts) {
					for (const auto name : { Published::kPhysicalLensWaveKernel, Published::kPhysicalLensWaveRegions, Published::kPhysicalLensWaveSources,
							 Published::kPhysicalLensWaveTiles, Published::kPhysicalLensWaveTail, Published::kPhysicalLensGhosts })
						a_programs.Publishes(name);
				}
			}

			std::shared_ptr<Run> BuildRun(Builder& a_builder, const EffectInputs& a_inputs) override
			{
				const auto parts = LensParts::Of(a_inputs.key);
				if (!parts) {
					a_builder.Fail("its key is incomplete");
					return nullptr;
				}
				auto run = std::make_shared<LensRun>(*this);
				auto& r = *run;
				r.imageEffects = parts->imageEffects;
				r.waveOn = parts->diffraction;
				r.ghostsOn = parts->ghosts;
				r.publishes = parts->Any();
				const auto& shape = a_builder.GetShape();
				if (!EnsureSession()) {
					a_builder.Fail("its resources could not be made");
					return nullptr;
				}
				r.sized = SizedFor(shape.width, shape.height);
				if (!r.sized) {
					a_builder.Fail("its sized resources could not be made");
					return nullptr;
				}
				a_builder.Register(*mapping);
				a_builder.Register(*focus);
				a_builder.Register(kImagingName, imagingBuffer);
				a_builder.Register(kTableName, tableBuffer);
				a_builder.Register(kLensName, lensBuffer);
				if (!readback)
					readback = RunReadback::Create("PostProcessing::PhysicalLens::FocusReadback", { 256 });
				r.stamp = readback->BuildStamp(a_builder);

				// The camera focus: DoF's when it runs in this chain, else this effect's own pass.
				const auto dofFocus = a_builder.Find(Published::kDoFFocus);
				r.ownFocus = !dofFocus;
				r.focusConstants = a_builder.Latch<PhysicalLens::FocusInputs>();
				if (r.ownFocus) {
					r.focusGate = a_builder.Gate();
					a_builder.Dispatch({ .name = "focus",
						.program = a_builder.Compute(kFocusShader, ShaderBindings::Words<FocusBlock>(), {}, L"UpdateFocus"),
						.bindings = { Bind::Shared(), Bind::Latch(r.focusConstants), Bind::Srv(a_inputs.depth), Bind::Unused(), Bind::Handle(sampler.Index()), Bind::Uav(focus->Graph()) },
						.gate = r.focusGate });
				}
				// Every run copies it, so a kept recording can replay it. Commit takes it only while the camera is active.
				readback->AddTexture(a_builder, "focus-readback", 0, r.ownFocus ? focus->Graph() : dofFocus.graph.Plain(), 1, 1);
				// A new build may switch between DoF's focus and its own, so the focus restarts for a few commits.
				r.focusReset = kFocusResetCommits;

				// With every part off the lens publishes nothing, so Composite draws without it.
				if (r.publishes) {
					r.diffraction = a_builder.Latch<PhysicalLensImaging::DiffractionParameters>();
					a_builder.PublishLatch(Published::kPhysicalLensDiffraction, r.diffraction);
					const Image mappingImage{ mapping->Graph(), kMappingFormat };
					a_builder.Publish(Published::kPhysicalLensMapping, mappingImage);

					// The reverse optics and mapping table, for the mapping and the diffraction cache.
					r.imagingEntry = a_builder.Gate();
					AddUpload(a_builder, "imaging-upload", { { imagingBuffer, kImagingOffset, kImagingBytes }, { tableBuffer, kTableOffset, kTableBytes } },
						r.imagingEntry);
					r.mappingGate = a_builder.Gate();
					AddDispatch(a_builder, "mapping", kTraceShader, L"BuildCameraMaps", {}, Wave::kTraceWords,
						{ { Wave::kImaging, Bind::ConstantBuffer(imagingBuffer) }, { Wave::kCameraTable, Bind::ConstantBuffer(tableBuffer) },
							{ Wave::kCameraMaps, Bind::UavArray(mappingImage) } },
						r.mappingGate);
				}

				if (r.waveOn || r.ghostsOn)
					BuildFlare(a_builder, r);
				if (a_builder.Failed())
					return nullptr;
				return run;
			}

			void CommitRun(LensRun& r, const CommitContext& a_commit, PostProcessFeature& a_feature)
			{
				auto& lens = static_cast<PhysicalLens&>(a_feature);
				const auto& rs = *r.sized;
				const auto& run = a_commit.Run();
				const auto* camera = lens.owner ? lens.owner->GetActivePhysicalCameraState() : nullptr;
				float focusM = 0.f;
				const auto stamp = readback->Commit(a_commit, r.stamp);
				if (camera) {
					// A frame gap or a history reset starts the focus over at the manual distance.
					const bool reset = !focusHistory.Valid();
					if (reset) {
						// A readback of a run before the reset is dropped.
						firstFocusStamp = stamp;
						resolvedFocusM = camera->ManualDistanceM;
					}
					TakeFocus();
					focusHistory.Written();
					if (r.ownFocus) {
						a_commit.Write(r.focusConstants, lens.FocusInputsFor(*camera, reset || r.focusReset > 0));
						a_commit.Open(r.focusGate, 1);
					}
					focusM = resolvedFocusM;
					lens.SetResolvedFocus(focusM);
				} else {
					focusHistory.Clear();
				}
				if (r.focusReset > 0)
					--r.focusReset;

				const bool configured = lens.PrepareOptics(aspect, camera, focusM);
				pendingMapping.reset();
				pendingWave.reset();
				pendingGhostWave.reset();
				pendingPlan.reset();
				// The build's parts, not the live settings: they switch in with the revision that adopts the build.
				const bool mapped = configured && r.imageEffects;
				if (mapped != lastMapped || configured != lastConfigured)
					logger::info("[ORG] Physical Lens: the image mapping is {}{}", mapped ? "on" : "off",
						configured ? "" : " (the lens cannot be configured for these settings)");
				lastMapped = mapped;
				lastConfigured = configured;

				bool imaging = false;
				if (mapped) {
					const auto [optics, table] = lens.CameraMapping(aspect);
					if (!madeMapping || std::memcmp(&optics, &madeMapping->imaging, sizeof(optics)) || std::memcmp(&table, &madeMapping->table, sizeof(table))) {
						constants->WriteValue(run, kImagingOffset, optics);
						constants->WriteValue(run, kTableOffset, table);
						imaging = true;
						a_commit.Open(r.mappingGate, table.width, table.height, 3);
						pendingMapping = Mapping{ optics, table };
					}
				}

				const bool wave = r.waveOn && configured;
				const bool drawGhosts = r.ghostsOn && configured && GhostsReady();
				const bool extract = wave || (r.ghostsOn && configured);
				PhysicalLensImaging::DiffractionParameters composite{};

				float sensorWidth = 0.f, sensorHeight = 0.f;
				if (extract) {
					const auto* local = r.hasLocalExposure ? lens.owner->GetPipelineFeature<LocalExposure>(PostProcessing::FeaturePipelineIndex::LocalExposure) : nullptr;
					auto data = lens.FlareParameters(rs.width, rs.height, rs.ghostSize[0], rs.ghostSize[1], r.hasExposure, local ? local->settings.Exposure : 1.f);
					if (r.ghostsOn && configured)
						StageGhostPaths(lens, data);
					if (drawGhosts) {
						// The ghosts use the model of the paths version the adopted revision holds. A new model starts the beams over, as PrepareOptics does.
						const auto model = paths->Current();
						CopyModel(data, *std::static_pointer_cast<const Parameters>(model));
						if (model != beamModel) {
							beamModel = model;
							ghostHistory.Clear();
						}
					}
					sensorWidth = data.sensorWidth;
					sensorHeight = data.sensorHeight;
					data.beamState = ghostHistory.Valid() ? 2.f : 1.f;
					constants->WriteValue(run, kLensOffset, data);
					a_commit.Open(r.lensEntry, 1);
					a_commit.Open(r.extractEntry, 64, 36);
					a_commit.Open(r.extractOneEntry, 1);
				}

				if (wave) {
					const auto inputs = lens.DiffractionFor(rs.width, rs.height, r.imageEffects);
					if (!madeWave || !PhysicalLens::DiffractionCacheEqual(inputs, *madeWave)) {
						if (!imaging) {
							constants->WriteValue(run, kImagingOffset, inputs.optics);
							constants->WriteValue(run, kTableOffset, inputs.table);
							imaging = true;
						}
						for (const auto& [entry, groups] : r.cacheEntries)
							a_commit.Open(entry, groups[0], groups[1], groups[2]);
						pendingWave = inputs;
					}
					composite = inputs.sampling;
					a_commit.Open(r.waveOneEntry, 1);
					a_commit.Open(r.waveTilesEntry, ((rs.width + 15) / 16 + 7) / 8, ((rs.height + 15) / 16 + 7) / 8);
					a_commit.Open(r.waveTailEntry, 1);
				}
				if (imaging)
					a_commit.Open(r.imagingEntry, 1);
				if (r.publishes)
					a_commit.Write(r.diffraction, composite);
				constants->WriteValue(run, kWaveSeedOffset, wave ? kWaveSeed : std::array<uint32_t, 4>{});

				MipGroups mips{};
				if (drawGhosts) {
					if (lens.settings.GhostDiffraction > 0.f) {
						const auto ghostWave = lens.GhostWaveFor();
						if (!madeGhostWave || ghostWave.aperture != madeGhostWave->aperture || ghostWave.surface != madeGhostWave->surface) {
							a_commit.Write(r.ghostWaveLatch, GhostWaveLatch{ ghostWave.aperture, ghostWave.surface });
							a_commit.Open(r.ghostMaterialEntry, PhysicalLensGhostWave::Size / 8, PhysicalLensGhostWave::Size / 8);
							a_commit.Open(r.ghostFieldEntry, PhysicalLensGhostWave::Size / 8, PhysicalLensGhostWave::Size / 8, 3);
							a_commit.Open(r.ghostTransformEntry, PhysicalLensGhostWave::Size, 3);
							const auto groups = org::services::PlanGenerateMipsGroups(PhysicalLensGhostWave::Size, PhysicalLensGhostWave::Size, kAtlasMips, 1);
							std::copy_n(groups.begin(), (std::min)(groups.size(), mips.size()), mips.begin());
							pendingGhostWave = ghostWave;
						}
					}
					// Cache only selected paths' plans. A new model or sensor starts the table over.
					const PlanKey key{ paths->Current(), sensorWidth, sensorHeight };
					if (!madePlan || madePlan->model != key.model || madePlan->sensorWidth != key.sensorWidth || madePlan->sensorHeight != key.sensorHeight) {
						a_commit.Open(r.planClearEntry, (kPlanCount + 63) / 64);
						pendingPlan = key;
					}
					a_commit.Open(r.jobsEntry, static_cast<uint32_t>(lens.settings.MaxSources));
					a_commit.Open(r.ghostEntry, 1);
					a_commit.Open(r.resolveEntry, (rs.ghostSize[0] + 7) / 8, (rs.ghostSize[1] + 7) / 8);
					ghostHistory.Written();
				} else if (!r.ghostsOn || !configured)
					ghostHistory.Clear();
				if (r.ghostsOn)
					a_commit.Write(r.mipGroups, mips);
				constants->WriteValue(run, kGhostSeedOffset, drawGhosts ? kGhostSeed : std::array<uint32_t, 32>{});
				constants->WriteValue(run, kPlanSeedOffset, drawGhosts ? kPlanSeed : std::array<uint32_t, 4>{});

				lens.compositeReads = { .cameraMap = mapped, .flare = drawGhosts, .diffraction = composite };
			}

			void ExecutedRun()
			{
				readback->Executed();
				if (pendingMapping)
					madeMapping = std::exchange(pendingMapping, std::nullopt);
				if (pendingWave)
					madeWave = std::exchange(pendingWave, std::nullopt);
				if (pendingGhostWave)
					madeGhostWave = std::exchange(pendingGhostWave, std::nullopt);
				if (pendingPlan)
					madePlan = std::exchange(pendingPlan, std::nullopt);
			}

		private:
			struct Mapping
			{
				PhysicalLensImaging::GPUParameters imaging;
				PhysicalLensImaging::CameraTableParameters table;
			};

			struct PlanKey
			{
				std::shared_ptr<const void> model;  // the current ghost paths' snapshot, held so that another cannot take its address
				float sensorWidth = 0, sensorHeight = 0;
			};

			bool GhostsReady() const { return paths && indices && paths->Current() && indices->Current(); }

			/** @brief Stages the lens model's ghost paths when they changed, with the flare constants they were built for. */
			void StageGhostPaths(const PhysicalLens& a_lens, const Parameters& a_data)
			{
				if (!paths || a_lens.GhostPathsVersion() == stagedPaths)
					return;
				stagedPaths = a_lens.GhostPathsVersion();
				const auto& source = a_lens.GhostPaths();
				std::vector<std::byte> bytes(source.size() * sizeof(source[0]));
				std::memcpy(bytes.data(), source.data(), bytes.size());
				paths->Publish(std::move(bytes), std::make_shared<const Parameters>(a_data));
			}

			/** @brief Copies parts of the effect's own latch on every run, or on runs whose commit opened a_entry. */
			void AddUpload(Builder& a_builder, std::string_view a_name, std::vector<RenderGraph::AnchorPasses::LatchPart> a_parts, std::optional<GateEntry> a_entry)
			{
				a_builder.Add(a_name, FrameAnchors::PassKind::Copy,
					[parts = std::move(a_parts), latch = constants, gate = a_entry ? a_builder.RunGate() : nullptr, entry = a_entry.value_or(GateEntry{}).index]() {
						return RenderGraph::AnchorPasses::MakeLatchCopy(parts, latch, gate, entry);
					});
			}

			/** @brief A gated direct dispatch, or with a_arguments an indirect one on runs that opened a_gate. */
			static void AddDispatch(Builder& a_builder, std::string a_name, const char* a_source, const wchar_t* a_entry, const Defines& a_defines, uint32_t a_words,
				const std::vector<Placed>& a_entries, GateEntry a_gate, std::shared_ptr<org::Resource> a_arguments = nullptr, uint32_t a_argumentsOffset = 0)
			{
				a_builder.Dispatch({ .name = std::move(a_name),
					.program = a_builder.Compute(a_source, a_words, a_defines, a_entry),
					.bindings = PushBlock(a_words, a_entries),
					.gate = a_gate,
					.arguments = std::move(a_arguments),
					.argumentsOffset = a_argumentsOffset });
			}

			/** @brief The flare constants, the extraction front end, the diffraction passes and the ghosts. */
			void BuildFlare(Builder& a_builder, LensRun& r)
			{
				const auto& rs = *r.sized;
				for (const auto& [name, resource] : flareBuffers)
					a_builder.Register(name, resource);
				a_builder.Register(std::string(Published::kPhysicalLensWaveTiles), rs.waveTiles);
				a_builder.Register("PostProcessing::PhysicalLens::ActiveDiffractionTiles", rs.waveWorkTiles);
				for (const auto* texture : { waveTextures[0].get(), waveTextures[1].get(), waveTextures[2].get(), waveMax.get(), rs.waveRadiance.get(), rs.ghosts.get(),
						 rs.blueViolet.get(), rs.areaLayers[0].get(), rs.areaLayers[1].get(), rs.areaLayers[2].get(), atlas.get(), material.get() })
					a_builder.Register(*texture);

				// Auto Exposure's adaptation and constants. Without them the shaders read neither (AutoExposureEnabled is 0), and the
				// latch entry takes any valid region.
				const auto adaptation = a_builder.Find(Published::kAdaptation);
				const auto autoExposure = a_builder.FindLatch<HistogramAutoExposure::AutoExposureCB>(Published::kAutoExposureConstants);
				r.hasExposure = adaptation && autoExposure;
				r.hasLocalExposure = a_builder.FindLatch<LocalExposure::LocalExposureCB>(Published::kLocalExposureConstants).has_value();
				const Bind adapted = r.hasExposure ? Bind::Srv(adaptation) : Bind::Unused();
				const Bind exposure = r.hasExposure ? Bind::Latch(*autoExposure) : Bind::Latch(r.diffraction);

				r.lensEntry = a_builder.Gate();
				AddUpload(a_builder, "parameters-upload", { { lensBuffer, kLensOffset, kLensBytes } }, r.lensEntry);
				// The GPU-written arguments' seeds, on every run, so a kept recording's indirect work has zero counts on runs without it.
				AddUpload(a_builder, "arguments-seed",
					{ { waveDispatch, kWaveSeedOffset, kWaveSeedBytes }, { ghostArguments, kGhostSeedOffset, kGhostSeedBytes },
						{ planArguments, kPlanSeedOffset, kPlanSeedBytes } },
					std::nullopt);

				r.extractEntry = a_builder.Gate();
				r.extractOneEntry = a_builder.Gate();
				const auto lens = Bind::ConstantBuffer(lensBuffer);
				const auto front = [&](std::string a_name, const wchar_t* a_entry, std::optional<Placed> a_input, GateEntry a_gate) {
					std::vector<Placed> entries{ { Flare::kLens, lens }, { Flare::kAdaptation, adapted }, { Flare::kExposure, exposure },
						{ Flare::kCandidates, Bind::Uav(candidates) }, { Flare::kRegions, Bind::Uav(regions) } };
					if (a_input)
						entries.push_back(*a_input);
					AddDispatch(a_builder, std::move(a_name), kFlareShader, a_entry, {}, Flare::kWords, entries, a_gate);
				};
				const Placed scene{ Flare::kScene, Bind::Srv(a_builder.Current()) };
				front("extract", L"Extract", scene, r.extractEntry);
				front("prepare-regions", L"PrepareRegions", std::nullopt, r.extractOneEntry);
				front("extract-layers", L"ExtractLayers", scene, r.extractEntry);
				front("select-sources", L"SelectSources", Placed{ Flare::kSelected, Bind::Uav(sources) }, r.extractOneEntry);

				if (r.waveOn)
					BuildWave(a_builder, r, adapted, exposure);
				if (r.ghostsOn)
					BuildGhosts(a_builder, r, adapted, exposure);

				a_builder.Publish(Published::kPhysicalLensWaveKernel, Image{ waveKernel });
				a_builder.Publish(Published::kPhysicalLensWaveRegions, Image{ regions });
				a_builder.Publish(Published::kPhysicalLensWaveSources, Image{ waveSources });
				a_builder.Publish(Published::kPhysicalLensWaveTiles, Image{ rs.waveTiles });
				a_builder.Publish(Published::kPhysicalLensWaveTail, Image{ rs.waveRadiance->Graph(), DXGI_FORMAT_R32_FLOAT });
				a_builder.Publish(Published::kPhysicalLensGhosts, Image{ rs.ghosts->Graph(), DXGI_FORMAT_R32_FLOAT });
			}

			/** @brief The diffraction cache and the per-frame diffraction passes. */
			void BuildWave(Builder& a_builder, LensRun& r, const Bind& a_adaptation, const Bind& a_exposure)
			{
				const auto& rs = *r.sized;
				// The cache.
				r.cacheEntries.clear();
				const auto entryFor = [&](std::array<uint32_t, 3> a_groups) {
					for (const auto& [entry, groups] : r.cacheEntries)
						if (groups == a_groups)
							return entry;
					r.cacheEntries.emplace_back(a_builder.Gate(), a_groups);
					return r.cacheEntries.back().first;
				};
				const auto wave = [&](uint32_t a_index) { return Image{ waveTextures[a_index]->Graph() }; };
				const Image density{ waveMax->Graph() };
				uint32_t step = 0;
				const auto cache = [&](const char* a_source, const wchar_t* a_entry, const Image& a_input, uint32_t a_word, const Bind& a_output, std::array<uint32_t, 3> a_groups) {
					AddDispatch(a_builder, std::format("wave-cache-{}", step++), a_source, a_entry, {}, Wave::kWords,
						{ { Wave::kImaging, Bind::ConstantBuffer(imagingBuffer) }, { Wave::kDiffraction, Bind::Latch(r.diffraction) },
							{ Wave::kInput, a_input ? Bind::SrvArray(a_input) : Bind::Unused() }, { a_word, a_output } },
						entryFor(a_groups));
				};
				// The paper path reuses one real-pupil spectrum for all wavelengths. Higher-density pupils are cache-only.
				cache(kDetailShader, L"BuildDetailedPupil", {}, Wave::kPupil, Bind::UavArray(wave(0)), { 128, 128, 1 });
				cache(kDetailShader, L"TransformDetailed", wave(0), Wave::kTransform, Bind::UavArray(wave(2)), { 1024, 1, 1 });
				cache(kDetailShader, L"TransformDetailed", wave(2), Wave::kTransform, Bind::UavArray(wave(0)), { 1024, 1, 1 });
				cache(kDetailShader, L"NormalizeDetailed", wave(0), Wave::kTransform, Bind::UavArray(wave(2)), { 128, 128, 1 });
				cache(kDetailShader, L"PrefixDetailed", wave(2), Wave::kTransform, Bind::UavArray(wave(0)), { 1024, 1, 1 });
				cache(kDetailShader, L"PrefixDetailed", wave(0), Wave::kTransform, Bind::UavArray(wave(2)), { 1024, 1, 1 });
				cache(kAmplitudeShader, L"FilterAmplitudeSpectrum", wave(2), Wave::kPsf, Bind::UavArray(wave(0)), { 64, 64, 3 });
				cache(kWaveShader, L"PrefixTail", wave(0), Wave::kTransform, Bind::UavArray(wave(2)), { 512, 3, 1 });
				cache(kWaveShader, L"PrefixTail", wave(2), Wave::kTransform, Bind::UavArray(wave(1)), { 512, 3, 1 });
				cache(kWaveShader, L"BuildCoreKernel", wave(1), Wave::kKernel, Bind::Uav(waveKernel), { 3, 1, 1 });
				cache(kWaveShader, L"BuildWaveMax", wave(1), Wave::kMax, Bind::UavArray(density.Mip(0)), { 64, 64, 3 });
				for (uint32_t mip = 1; mip < 7; ++mip) {
					const uint32_t groups = (std::max)(1u, (64u >> mip) / 8);
					cache(kWaveShader, L"ReduceWaveMax", density.Mip(mip - 1), Wave::kMax, Bind::UavArray(density.Mip(mip)), { groups, groups, 3 });
				}

				// Per frame.
				const auto lens = Bind::ConstantBuffer(lensBuffer);
				const auto diffraction = Bind::Latch(r.diffraction);
				const auto map = Bind::SrvArray(Image{ mapping->Graph() });
				r.waveOneEntry = a_builder.Gate();
				AddDispatch(a_builder, "wave-sources", kSourcesShader, L"BuildWaveSources", {}, WaveSource::kWords,
					{ { WaveSource::kLens, lens }, { WaveSource::kAdaptation, a_adaptation }, { WaveSource::kExposure, a_exposure }, { WaveSource::kDiffraction, diffraction },
						{ WaveSource::kKernel, Bind::Srv(waveKernel) }, { WaveSource::kSources, Bind::Srv(sources) }, { WaveSource::kMapping, map },
						{ WaveSource::kOutSources, Bind::Uav(waveSources) } },
					r.waveOneEntry);
				r.waveTilesEntry = a_builder.Gate();
				AddDispatch(a_builder, "wave-tiles", kSourcesShader, L"BuildWaveTiles", {}, WaveSource::kWords,
					{ { WaveSource::kLens, lens }, { WaveSource::kAdaptation, a_adaptation }, { WaveSource::kExposure, a_exposure }, { WaveSource::kDiffraction, diffraction },
						{ WaveSource::kMaxDensity, Bind::SrvArray(density) }, { WaveSource::kTileMapping, map }, { WaveSource::kRegions, Bind::Srv(regions) },
						{ WaveSource::kWaveSources, Bind::Srv(waveSources) }, { WaveSource::kOutTiles, Bind::Uav(rs.waveTiles) },
						{ WaveSource::kDispatch, Bind::Uav(waveDispatch) }, { WaveSource::kWorkTiles, Bind::Uav(rs.waveWorkTiles) } },
					r.waveTilesEntry);
				r.waveTailEntry = a_builder.Gate();
				a_builder.Dispatch({ .name = "wave-tail",
					.program = a_builder.Compute(kTailShader, kTailWords, {}, L"BuildWaveTail"),
					.bindings = { diffraction, Bind::Srv(waveSources), Bind::Srv(rs.waveTiles), Bind::SrvArray(wave(1)), Bind::Srv(rs.waveWorkTiles), Bind::Srv(waveDispatch),
						Bind::UavArray(Image{ rs.waveRadiance->Graph() }), Bind::Handle(sampler.Index()) },
					.gate = r.waveTailEntry,
					.arguments = waveDispatch });
			}

			/** @brief The ghost-wave cache, then the ghost jobs, planning, tracing, raster and resolve. */
			void BuildGhosts(Builder& a_builder, LensRun& r, const Bind& a_adaptation, const Bind& a_exposure)
			{
				const auto& rs = *r.sized;
				// The ghost-wave cache: material, then for each of 11 samples the field, four transforms and the accumulation.
				r.ghostWaveLatch = a_builder.Latch<GhostWaveLatch>();
				r.ghostMaterialEntry = a_builder.Gate();
				r.ghostFieldEntry = a_builder.Gate();
				r.ghostTransformEntry = a_builder.Gate();
				const std::array scratch{ Image{ waveTextures[0]->Graph() }, Image{ waveTextures[2]->Graph() } };
				const Image pupilMaterial{ material->Graph() };
				const auto cache = [&](std::string a_name, const wchar_t* a_entry, std::vector<Placed> a_entries, GateEntry a_gate, std::array<uint32_t, 3> a_stage = {}) {
					a_entries.push_back({ GhostWave::kConstants, Bind::Latch(r.ghostWaveLatch) });
					for (uint32_t i = 0; i < 3; ++i)
						a_entries.push_back({ GhostWave::kStage + i, Bind::Handle(a_stage[i]) });
					AddDispatch(a_builder, std::move(a_name), kGhostWaveShader, a_entry, {}, GhostWave::kWords, a_entries, a_gate);
				};
				cache("ghost-material", L"BuildMaterial", { { GhostWave::kOutMaterial, Bind::Uav(pupilMaterial) } }, r.ghostMaterialEntry);
				for (uint32_t sample = 0; sample < 11; ++sample) {
					cache(std::format("ghost-field-{}", sample), L"BuildField",
						{ { GhostWave::kMaterial, Bind::Srv(pupilMaterial) }, { GhostWave::kOutField, Bind::UavArray(scratch[0]) } }, r.ghostFieldEntry, { sample });
					for (uint32_t pass = 0; pass < 4; ++pass)
						cache(std::format("ghost-transform-{}-{}", sample, pass), L"Transform",
							{ { GhostWave::kField, Bind::SrvArray(scratch[pass % 2]) }, { GhostWave::kOutField, Bind::UavArray(scratch[1 - pass % 2]) } }, r.ghostTransformEntry,
							{ sample, pass >= 2 ? 1u : 0u, pass == 2 ? 1u : 0u });
					cache(std::format("ghost-accumulate-{}", sample), L"Accumulate",
						{ { GhostWave::kField, Bind::SrvArray(scratch[0]) }, { GhostWave::kAtlas, Bind::Uav(Image{ atlas->Graph() }.Mip(0)) } }, r.ghostMaterialEntry, { sample });
				}
				r.mipGroups = a_builder.Latch<MipGroups>();
				const auto mipProgram = generateMips.For(RenderGraph::Frame::Inputs(nullptr));
				if (!mipProgram) {
					a_builder.Fail("the ghost-wave atlas's mip program did not build");
					return;
				}
				a_builder.Add("ghost-mips", FrameAnchors::PassKind::Compute,
					[program = org::services::GenerateMipsProgram{ mipProgram, false }, texture = atlas->Graph(), latch = a_builder.LatchBlock(), offset = r.mipGroups.offset]() {
						return org::services::MakeGenerateMipsPass(program, texture, { latch, offset });
					});

				const auto lens = Bind::ConstantBuffer(lensBuffer);
				const auto lensSources = Bind::Srv(sources);
				const auto ghostPaths = Bind::SrvBuffer(paths->Versions());
				r.ghostEntry = a_builder.Gate();
				r.jobsEntry = a_builder.Gate();
				r.planClearEntry = a_builder.Gate();
				r.resolveEntry = a_builder.Gate();
				const auto flare = [&](std::string a_name, const char* a_source, const wchar_t* a_entry, const Defines& a_defines, std::vector<Placed> a_entries, GateEntry a_gate,
									   std::shared_ptr<org::Resource> a_arguments, uint32_t a_offset = 0) {
					a_entries.insert(a_entries.end(), { { Flare::kLens, lens }, { Flare::kSources, lensSources }, { Flare::kPaths, ghostPaths } });
					AddDispatch(a_builder, std::move(a_name), a_source, a_entry, a_defines, Flare::kWords, a_entries, a_gate, std::move(a_arguments), a_offset);
				};
				flare("build-jobs", kFlareShader, L"BuildJobs", AreaDefines(), { { Flare::kOutJobs, Bind::Uav(jobs) }, { Flare::kArguments, Bind::Uav(ghostArguments) } }, r.jobsEntry, nullptr);
				flare("plan-clear", kPlanningShader, L"ClearPlanStatus", {}, { { Flare::kPlanStatus, Bind::Uav(planStatus) } }, r.planClearEntry, nullptr);
				flare("request-plans", kPlanningShader, L"RequestPlans", {},
					{ { Flare::kPlanStatus, Bind::Uav(planStatus) }, { Flare::kArguments, Bind::Uav(planArguments) }, { Flare::kPlanRequests, Bind::Uav(planRequests) },
						{ Flare::kJobs, Bind::Srv(jobs) } },
					r.ghostEntry, ghostArguments, 32);
				flare("bake-plans", kPlanningShader, L"BakeRequestedPlans", {}, { { Flare::kRequestedPlans, Bind::Srv(planRequests) }, { Flare::kOutPlans, Bind::Uav(planTable) } },
					r.ghostEntry, planArguments);
				flare("expand-jobs", kPlanningShader, L"ExpandCachedJobs", {},
					{ { Flare::kOutJobs, Bind::Uav(jobs) }, { Flare::kOutPupils, Bind::Uav(pupils) }, { Flare::kPlans, Bind::Srv(planTable) } }, r.ghostEntry, ghostArguments, 32);
				flare("trace-beams", kBeamTraceShader, L"TraceBeams", PlanningDefines(),
					{ { Flare::kJobs, Bind::Srv(jobs) }, { Flare::kPupils, Bind::Srv(pupils) }, { Flare::kOutRays, Bind::Uav(rays) } }, r.ghostEntry, ghostArguments);
				flare("shade-beams", kBeamTraceShader, L"ShadeBeams", AreaDefines(), { { Flare::kJobs, Bind::Srv(jobs) }, { Flare::kOutRays, Bind::Uav(rays) } }, r.ghostEntry,
					ghostArguments);
				flare("reduce-ghosts", kFlareShader, L"ReduceGhosts", PlanningDefines(),
					{ { Flare::kRays, Bind::Srv(rays) }, { Flare::kJobs, Bind::Srv(jobs) }, { Flare::kOutBundles, Bind::Uav(bundles) }, { Flare::kAdaptation, a_adaptation },
						{ Flare::kExposure, a_exposure } },
					r.ghostEntry, ghostArguments, 48);

				// The raster: two bands into the ghost slices, blue and violet packed, then the three area layers.
				const auto beams = LoadBeamPrograms(a_builder);
				if (!beams.fine || !beams.violet || !beams.broad)
					return;
				// beam.hlsl's push block, then its band and area layer from the next 16-byte boundary.
				const auto draw = [&](std::string a_name, const std::shared_ptr<const RasterProgram>& a_program, const GraphResources::Texture2D& a_target,
									  std::optional<uint32_t> a_slice, uint32_t a_band, uint32_t a_layer, uint32_t a_offset) {
					a_builder.Draw({ .name = std::move(a_name),
						.program = a_program,
						.bindings = { lens, ghostPaths, Bind::Srv(rays), lensSources, Bind::Srv(jobs), Bind::Srv(bundles), Bind::Srv(*atlas), Bind::Handle(sampler.Index()),
							Bind::SrvBuffer(indices->Versions()), Bind::Unused(), Bind::Unused(), Bind::Unused(), Bind::Handle(a_band), Bind::Handle(a_layer), Bind::Unused(),
							Bind::Unused() },
						.target = { a_target.Graph() },
						.slice = a_slice,
						.load = a_layer && a_band ? rhi::LoadOp::Load : rhi::LoadOp::Clear,
						.viewport = RasterProgram::Viewport{ .width = a_target.Desc().Width, .height = a_target.Desc().Height },
						.gate = r.ghostEntry,
						.arguments = ghostArguments,
						.argumentsOffset = a_offset });
				};
				draw("ghosts-red", beams.fine, *rs.ghosts, 0, 0, 0, 12);
				draw("ghosts-green", beams.fine, *rs.ghosts, 1, 1, 0, 12);
				draw("ghosts-blue", beams.violet, *rs.blueViolet, std::nullopt, 2, 0, 12);
				for (uint32_t level = 0; level < 3; ++level)
					for (uint32_t band = 0; band < 3; ++band)
						draw(std::format("ghosts-area-{}-{}", level, band), beams.broad, *rs.areaLayers[level], std::nullopt, band, level + 1, 64 + 20 * level);

				a_builder.Dispatch({ .name = "resolve",
					.program = a_builder.Compute(kResolveShader, kResolveWords, {}, L"ResolveArea"),
					.bindings = { Bind::Srv(ghostArguments), Bind::Srv(*rs.blueViolet), Bind::Srv(*rs.areaLayers[0]), Bind::Srv(*rs.areaLayers[1]), Bind::Srv(*rs.areaLayers[2]),
						Bind::UavArray(Image{ rs.ghosts->Graph() }), Bind::Uav(rs.waveTiles), Bind::Handle(sampler.Index()) },
					.gate = r.resolveEntry });
			}

			/** @brief The persistent resources made once for the session. False, logged, when they cannot be made. */
			bool EnsureSession()
			{
				try {
					const GraphResources::Options persistent{ .lifetime = GraphResources::Lifetime::Persistent };
					if (!mapping) {
						const PhysicalLensImaging::CameraTableParameters table{};
						mapping = std::make_unique<GraphResources::Texture2D>(TextureDesc(table.width, table.height, 3, kMappingFormat), std::string(Published::kPhysicalLensMapping), persistent);
						focus = std::make_unique<GraphResources::Texture2D>(TextureDesc(1, 1, 1, kFocusFormat), "PostProcessing::PhysicalLens::Focus",
							GraphResources::Options{ .lifetime = GraphResources::Lifetime::History });
						constants = RenderGraph::MakeLatch("cs.pp.physical-lens.constants", kUploadBytes);
						imagingBuffer = MakeConstantBuffer(kImagingBytes, kImagingName);
						tableBuffer = MakeConstantBuffer(kTableBytes, kTableName);
						lensBuffer = MakeConstantBuffer(kLensBytes, kLensName);
						// Linear, border, every mip.
						sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearBorder);
						madeMapping.reset();
					}
					if (!candidates) {
						constexpr uint32_t sourceCount = PhysicalLens::SourceCount, perSource = PhysicalLensOptics::PathsPerSource;
						constexpr uint32_t rayCount = 6 * perSource * 3 * PhysicalLensOptics::Vertices;
						const auto add = [&](std::shared_ptr<org::Buffer>& a_buffer, uint32_t a_count, uint32_t a_stride, const char* a_name) {
							a_buffer = MakeStructured(a_count, a_stride, a_name);
							flareBuffers.emplace_back(a_name, a_buffer);
						};
						add(candidates, PhysicalLens::CandidateCount, 32, "PostProcessing::PhysicalLens::Candidates");
						add(regions, PhysicalLens::TileCount, 16, std::string(Published::kPhysicalLensWaveRegions).c_str());
						add(sources, sourceCount, 32, "PostProcessing::PhysicalLens::Sources");
						add(waveKernel, 12, 16, std::string(Published::kPhysicalLensWaveKernel).c_str());
						add(waveSources, sourceCount * 7, 16, std::string(Published::kPhysicalLensWaveSources).c_str());
						add(jobs, sourceCount * perSource, 32, "PostProcessing::PhysicalLens::VisibleJobs");
						add(bundles, sourceCount * perSource * 3, 32, "PostProcessing::PhysicalLens::Bundles");
						add(rays, rayCount, 16, "PostProcessing::PhysicalLens::Rays");
						add(pupils, sourceCount * perSource * PhysicalLensOptics::Grid, 8, "PostProcessing::PhysicalLens::PupilCoordinates");
						add(planTable, kPlanCount * 6, 16, "PostProcessing::PhysicalLens::PlanningTable");
						add(planStatus, kPlanCount, 4, "PostProcessing::PhysicalLens::PlanningValidity");
						add(planRequests, 4 * perSource, 4, "PostProcessing::PhysicalLens::PlanningRequests");
						waveDispatch = MakeRaw(16, "PostProcessing::PhysicalLens::DiffractionDispatch");
						ghostArguments = MakeRaw(128, "PostProcessing::PhysicalLens::IndirectArguments");
						planArguments = MakeRaw(16, "PostProcessing::PhysicalLens::PlanningDispatch");
						flareBuffers.emplace_back("PostProcessing::PhysicalLens::DiffractionDispatch", waveDispatch);
						flareBuffers.emplace_back("PostProcessing::PhysicalLens::IndirectArguments", ghostArguments);
						flareBuffers.emplace_back("PostProcessing::PhysicalLens::PlanningDispatch", planArguments);
						for (uint32_t i = 0; i < 3; ++i)
							waveTextures[i] = std::make_unique<GraphResources::Texture2D>(TextureDesc(i == 1 ? 512 : 1024, i == 1 ? 512 : 1024, 3, DXGI_FORMAT_R32G32B32A32_FLOAT),
								std::format("PostProcessing::PhysicalLens::WaveScratch{}", i), persistent);
						waveMax = std::make_unique<GraphResources::Texture2D>(TextureDesc(64, 64, 3, DXGI_FORMAT_R32_FLOAT, 7), "PostProcessing::PhysicalLens::WaveMaxDensity", persistent);
						atlas = std::make_unique<GraphResources::Texture2D>(TextureDesc(PhysicalLensGhostWave::Size, PhysicalLensGhostWave::Size, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, kAtlasMips),
							"PostProcessing::PhysicalLens::GhostWaveAtlas", persistent);
						material = std::make_unique<GraphResources::Texture2D>(TextureDesc(PhysicalLensGhostWave::Size, PhysicalLensGhostWave::Size, 1, DXGI_FORMAT_R32G32B32A32_FLOAT),
							"PostProcessing::PhysicalLens::GhostPupilMaterial", persistent);
						paths = std::make_unique<RevisedBuffer>("PostProcessing::PhysicalLens::Paths", PhysicalLensOptics::MaxPaths,
							static_cast<uint32_t>(sizeof(PhysicalLensOptics::GhostPath)));
						indices = std::make_unique<RevisedBuffer>("PostProcessing::PhysicalLens::BeamIndices", PhysicalLensOptics::BeamDrawVertices, 4u);
						// The beam's 16-bit index list as 32-bit words, for the vertex stage's pull.
						const auto list = PhysicalLensOptics::BeamIndices<std::uint32_t>();
						std::vector<std::byte> bytes(sizeof(list));
						std::memcpy(bytes.data(), list.data(), bytes.size());
						indices->Publish(std::move(bytes), std::make_shared<const int>(0));
						stagedPaths = 0;
						madeWave.reset();
						madeGhostWave.reset();
						madePlan.reset();
					}
				} catch (const std::exception& e) {
					logger::error("[ORG] Physical Lens: its resources could not be made: {}", e.what());
					return false;
				}
				const auto made = [](const auto& a_twin) { return a_twin && *a_twin; };
				return made(mapping) && made(focus) && constants && imagingBuffer && tableBuffer && lensBuffer && sampler && made(waveTextures[0]) &&
				       made(waveTextures[1]) && made(waveTextures[2]) && made(waveMax) && made(atlas) && made(material);
			}

			/**
			* @brief The resources sized by the chain's input. A new size is a new
			* set; a build of the old size keeps its own until it is dropped. Null, logged, when they cannot be made.
			*/
			std::shared_ptr<const LensSized> SizedFor(uint32_t a_width, uint32_t a_height)
			{
				if (sized && sized->width == a_width && sized->height == a_height)
					return sized;
				auto next = std::make_shared<LensSized>();
				try {
					const GraphResources::Options persistent{ .lifetime = GraphResources::Lifetime::Persistent, .remadeOnResize = true };
					next->width = a_width;
					next->height = a_height;
					const uint32_t tiles = ((a_width + 15) / 16) * ((a_height + 15) / 16);
					next->waveTiles = MakeStructured(tiles, 4, std::string(Published::kPhysicalLensWaveTiles).c_str());
					next->waveWorkTiles = MakeStructured(tiles, 4, "PostProcessing::PhysicalLens::ActiveDiffractionTiles");
					next->waveRadiance = std::make_unique<GraphResources::Texture2D>(TextureDesc(a_width, a_height, 3, DXGI_FORMAT_R32_FLOAT),
						std::string(Published::kPhysicalLensWaveTail), persistent);
					next->ghostSize = { (std::max)(1u, (a_width + 1) / 2), (std::max)(1u, (a_height + 1) / 2) };
					const auto& ghostSize = next->ghostSize;
					constexpr UINT targets = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
					next->ghosts = std::make_unique<GraphResources::Texture2D>(TextureDesc(ghostSize[0], ghostSize[1], 3, DXGI_FORMAT_R32_FLOAT, 1, targets | D3D11_BIND_UNORDERED_ACCESS),
						std::string(Published::kPhysicalLensGhosts), persistent);
					// Floating-point blending must not overflow on concentrated caustics.
					next->blueViolet = std::make_unique<GraphResources::Texture2D>(TextureDesc(ghostSize[0], ghostSize[1], 1, DXGI_FORMAT_R32G32_FLOAT, 1, targets),
						"PostProcessing::PhysicalLens::BlueViolet", persistent);
					for (uint32_t level = 0; level < 3; ++level)
						next->areaLayers[level] = std::make_unique<GraphResources::Texture2D>(
							TextureDesc((std::max)(1u, ghostSize[0] >> (2 + 2 * level)) + 8, (std::max)(1u, ghostSize[1] >> (2 + 2 * level)) + 8, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, targets),
							std::format("PostProcessing::PhysicalLens::AreaLayer{}", level), persistent);
				} catch (const std::exception& e) {
					logger::error("[ORG] Physical Lens: its sized resources could not be made: {}", e.what());
					return nullptr;
				}
				const auto made = [](const auto& a_twin) { return a_twin && *a_twin; };
				if (!next->waveTiles || !next->waveWorkTiles || !made(next->waveRadiance) || !made(next->ghosts) || !made(next->blueViolet) ||
					!made(next->areaLayers[0]) || !made(next->areaLayers[1]) || !made(next->areaLayers[2]))
					return nullptr;
				sized = std::move(next);
				return sized;
			}

			/** @brief The newest focus readback since the last reset, in metres, as ResolveCameraFocus maps its staging copy. */
			void TakeFocus()
			{
				std::uint32_t stamp = 0;
				const auto bytes = readback->Take(0, &stamp);
				if (bytes.size() < sizeof(float) || stamp < firstFocusStamp)
					return;
				float km = 0.f;
				std::memcpy(&km, bytes.data(), sizeof(km));
				const float metres = km * 1000.f;
				if (std::isfinite(metres) && metres > 0.f)
					resolvedFocusM = metres;
			}

			RenderGraph::Frame::Vars::Var<std::uint32_t> ghostsVariable;  // Derived.PostProcessing.PhysicalLens.ghosts: Intensity above zero
			RenderGraph::Frame::DeclaredProgram<ComputeProgram> generateMips;
			float aspect = 16.f / 9.f;

			// The persistent resources, for the session. The sized ones are per chain size.
			std::unique_ptr<GraphResources::Texture2D> mapping;  // the image mapping, RGBA32F, 3 bands
			std::unique_ptr<GraphResources::Texture2D> focus;    // this effect's focus in km when DoF is not in the chain
			std::shared_ptr<org::LatchBlock> constants;          // the large blocks and the argument seeds, by run
			std::shared_ptr<org::Buffer> imagingBuffer, tableBuffer, lensBuffer;
			org::OwnedDescriptorBinding sampler;
			std::shared_ptr<org::Buffer> candidates, regions, sources, waveKernel, waveSources, jobs, bundles, rays, pupils;
			std::shared_ptr<org::Buffer> planTable, planStatus, planRequests, waveDispatch, ghostArguments, planArguments;
			std::vector<std::pair<std::string, std::shared_ptr<org::Resource>>> flareBuffers;  // registered at each build
			std::array<std::unique_ptr<GraphResources::Texture2D>, 3> waveTextures;            // 1024, 512 and 1024 squared, 3 bands; 0 and 2 are scratch
			std::unique_ptr<GraphResources::Texture2D> waveMax, atlas, material;
			std::shared_ptr<const LensSized> sized;  // the newest size's
			std::unique_ptr<RevisedBuffer> paths, indices;
			std::uint64_t stagedPaths = 0;

			std::shared_ptr<RunReadback> readback;                           // kept across builds; each build has its stamp region
			std::uint32_t firstFocusStamp = 0;                               // the stamp of the last reset's run
			RenderGraph::Frame::TemporalHistory focusHistory, ghostHistory;  // the resolved focus and the traced beams
			std::shared_ptr<const void> beamModel;                           // the paths snapshot the beams last traced, held as PlanKey::model
			float resolvedFocusM = 10.f;
			bool lastMapped = false, lastConfigured = true;  // for the log line when either changes

			// What each cache was made from, and what this frame asked for until Executed. The caches are shared by every build.
			std::optional<Mapping> madeMapping, pendingMapping;
			std::optional<PhysicalLens::DiffractionInputs> madeWave, pendingWave;
			std::optional<PhysicalLensGhostWave::Parameters> madeGhostWave, pendingGhostWave;
			std::optional<PlanKey> madePlan, pendingPlan;
		};

		void LensRun::Commit(const CommitContext& a_commit, PostProcessFeature& a_feature) { effect.CommitRun(*this, a_commit, a_feature); }

		void LensRun::Executed(PostProcessFeature&) { effect.ExecutedRun(); }
	}

	std::unique_ptr<Effect> MakePhysicalLens() { return std::make_unique<PhysicalLensEffect>(); }
}
