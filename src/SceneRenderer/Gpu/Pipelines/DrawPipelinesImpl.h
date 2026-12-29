// DrawPipelines::Impl and helpers shared by the pipeline translation units. Nothing here runs per draw.

#pragma once

// volk must precede every Vulkan header in a translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/Async/LatestSlot.h"
#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Extensions/FrameBindings.h"
#include "SceneRenderer/Extensions/MaterialPorts.h"
#include "SceneRenderer/Extensions/Materials.h"
#include "SceneRenderer/Extensions/ProgramFamilies.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Gpu/BuildExecutor.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelinesRhi.h"
#include "SceneRenderer/Gpu/Pipelines/EngineStates.h"
#include "SceneRenderer/Gpu/Pipelines/FrameSource.h"
#include "SceneRenderer/Gpu/Pipelines/PipelineKeySource.h"
#include "SceneRenderer/Scene/SceneWake.h"
#include "SceneRenderer/Settings/Switches.h"
#include "Utils/SoleOwner.h"

#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/Gpu/Pipelines/DxilStages.h"
#include "SceneRenderer/Gpu/Pipelines/SpirvReflection.h"
#include "SceneRenderer/Scene/Model/Lookups.h"
#include "SceneRenderer/Shading/EngineShaders.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "SceneRenderer/Shading/VertexInput.h"
#include "ShaderCache.h"

#include <ORGModuleServices/Async/PublishedValue.h>
#include <ORGModuleServices/PipelineRegistry.h>
#include <rhi_helpers.h>

#include "SceneRenderer/Gpu/Pipelines/PipelineCensus.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneRenderer/Observe/Policy.h"

namespace SceneRenderer
{
	inline namespace DrawPipelinesDetail
	{
		/** @brief Whether the program discards or writes depth, sample mask or memory. Such shadow pipelines draw after the others. */
		inline bool DefersDepth(std::span<const std::byte> a_module)
		{
			if (DxilStages::IsDxil(a_module))
				return DxilStages::Fragment(a_module).defersDepth;
			const auto facts = org::services::SpirvFragment(a_module);
			return !facts.known || facts.discards || facts.writesMemory || facts.exportsDepth || facts.exportsSampleMask;
		}
		inline constexpr std::uint32_t kMaxLoggedFailures = 8;

		inline constexpr std::uint32_t kRecordAddressBinding = kDrawPushBinding;
		// The pixel-only registers among these are mapped too.
		inline constexpr std::uint32_t kVertexTextureBinding = kBindingShiftT + kVertexTextureFirst;
		inline constexpr std::uint32_t kVertexTextureCount = kObjectBufferRegister - kVertexTextureFirst + 1;
		inline constexpr std::uint32_t kDescriptorHeapBindings = 1000000;  // DXC's ResourceDescriptorHeap bindings

		inline bool InRange(std::uint32_t a_binding, std::uint32_t a_first, std::uint32_t a_count)
		{
			return a_binding >= a_first && a_binding < a_first + a_count;
		}

		inline const char* KindName(SpirvReflection::BindingKind a_kind)
		{
			switch (a_kind) {
			case SpirvReflection::BindingKind::ConstantBuffer:
				return "constant buffer";
			case SpirvReflection::BindingKind::Texture:
				return "texture";
			case SpirvReflection::BindingKind::Sampler:
				return "sampler";
			case SpirvReflection::BindingKind::StorageBuffer:
				return "storage buffer";
			default:
				return "resource";
			}
		}

		// Every binding a stage declares must be one the layout maps for that stage.
		inline void CheckBindings(const SpirvReflection& a_module, bool a_pixel)
		{
			using Kind = SpirvReflection::BindingKind;
			for (const auto& binding : a_module.bindings) {
				if (binding.binding >= kDescriptorHeapBindings)
					continue;
				// D3D12's bound pass-wide blocks.
				if (binding.kind == Kind::ConstantBuffer && binding.set >= FrameSource::kBoundBlockSpace &&
					binding.set < FrameSource::kBoundBlockSpace + FrameSource::kBoundBlockSpaces && binding.binding < kFrameTableSlots)
					continue;
				// D3D12's bound frame textures.
				if ((binding.kind == Kind::Texture || binding.kind == Kind::StorageBuffer) && binding.set == FrameSource::kBoundTextureSpace &&
					binding.binding < kTextureRegisters)
					continue;
				// The draw's bound rows, which CheckPulledBindings checks.
				if (binding.kind == Kind::ConstantBuffer && a_pixel && binding.set == FrameSource::kBoundRowSpace && binding.binding < FrameSource::kBoundRows)
					continue;
				// DXIL builds declare VS_PerFrame in space1 beside FrameBuffer's b12 (DCLFObjects.hlsli).
				if (binding.kind == Kind::ConstantBuffer && !a_pixel && binding.set == 1 && binding.binding == kPerFrameVertexRegister)
					continue;
				bool mapped = binding.set == 0;
				switch (binding.kind) {
				case Kind::ConstantBuffer:
					mapped = mapped && (InRange(binding.binding, kBindingShiftB, kConstantBufferRegisters) || binding.binding == kRecordAddressBinding ||
										   binding.binding == kFramePushBinding);
					break;
				case Kind::Texture:
				case Kind::StorageBuffer:
					mapped = mapped && (a_pixel ? InRange(binding.binding, kBindingShiftT, kTextureRegisters) :
												  InRange(binding.binding, kVertexTextureBinding, kVertexTextureCount) || Extensions::VertexFrameTexture(binding.binding - kBindingShiftT));
					break;
				case Kind::Sampler:
					mapped = mapped && a_pixel && InRange(binding.binding, kBindingShiftS, kSamplerRegisters);
					break;
				default:
					mapped = false;
					break;
				}
				if (!mapped)
					throw std::runtime_error(fmt::format("{} {} at set {} binding {} is outside the DCLF layout", a_pixel ? "pixel" : "vertex", KindName(binding.kind), binding.set,
						binding.binding));
			}
		}

		// A pulled stage reads its rows itself, so it may declare none of a row's bindings, except where every draw binds its rows (a_boundRows).
		inline void CheckPulledBindings(const SpirvReflection& a_module, bool a_pixel, bool a_boundRows = false)
		{
			CheckBindings(a_module, a_pixel);
			using Kind = SpirvReflection::BindingKind;
			for (const auto& binding : a_module.bindings) {
				if (binding.set == FrameSource::kBoundRowSpace && !a_boundRows)
					throw std::runtime_error("a pulled stage reads bound rows that its pipeline's draws do not bind");
				if (binding.binding >= kDescriptorHeapBindings || binding.set != 0)
					continue;
				const std::uint32_t b = binding.binding - kBindingShiftB, t = binding.binding - kBindingShiftT;
				const bool row = (binding.kind == Kind::ConstantBuffer && (b <= 2 || b == 4)) ||
				                 ((binding.kind == Kind::Texture || binding.kind == Kind::StorageBuffer) && InRange(binding.binding, kBindingShiftT, kTextureRegisters) &&
									 (t < kPixelTextureSlots || Extensions::FeatureTextureSlotOf(t) >= 0)) ||
				                 binding.kind == Kind::Sampler;
				if (row)
					throw std::runtime_error(fmt::format("pulled {} {} at binding {} is a row's", a_pixel ? "pixel" : "vertex", KindName(binding.kind), binding.binding));
			}
		}

		/** @brief Pipeline slots with equal keys share a depth pipeline, bucket and draw call. */
		struct ZPipelineKey
		{
			std::uint64_t vertex = 0, pixel = 0;  // hashes of the modules, pixel 0 without a pixel stage
			std::uint32_t vertexBytes = 0, pixelBytes = 0;
			std::uint32_t cull = 0, depthWrite = 0, depthFunc = 0;
			std::uint32_t depthBias = 0, depthBiasClamp = 0, slopeScaledDepthBias = 0;  // the floats' bits
			// 1 for terrain group 1, whose bucket has a near-block twin.
			std::uint32_t terrainNear = 0;
			std::uint32_t topology = 0;  // rhi::PrimitiveTopology
			std::uint64_t foliage = 0;   // the foliage ID stages' hash, 0 if not drawn as IDs

			bool operator==(const ZPipelineKey&) const = default;
		};
		static_assert(std::has_unique_object_representations_v<ZPipelineKey>);
		using ZPipelineKeyHash = BytesHash<ZPipelineKey>;

		inline void AddUsage(const SpirvReflection& a_module, bool a_pixel, RegisterUsage& a_usage)
		{
			using Kind = SpirvReflection::BindingKind;
			for (const auto& binding : a_module.bindings) {
				if (binding.binding >= kDescriptorHeapBindings)
					continue;
				if (binding.binding == kRecordAddressBinding || binding.binding == kFramePushBinding)
					continue;  // push data
				if (binding.set != 0)
					continue;  // D3D12's bound pass-wide blocks
				switch (binding.kind) {
				case Kind::ConstantBuffer:
					(a_pixel ? a_usage.pixelConstants : a_usage.vertexConstants) |= 1u << (binding.binding - kBindingShiftB);
					break;
				case Kind::Texture:
				case Kind::StorageBuffer:
					{
						const std::uint32_t t = binding.binding - kBindingShiftT;
						a_usage.textures[t / 64] |= 1ull << (t % 64);
					}
					break;
				case Kind::Sampler:
					a_usage.samplers |= 1u << (binding.binding - kBindingShiftS);
					break;
				default:
					break;
				}
			}
		}

		inline std::span<const std::string_view> LightingNames(bool a_pixel)
		{
			return a_pixel ? std::span<const std::string_view>(kLightingPSNames) : std::span<const std::string_view>(kLightingVSNames);
		}

		// Every vertex stage pulls its attributes, so the key's vertex layout must hold what the stage needs.
		inline void CheckVertexAttributes(std::uint32_t a_attributes, std::uint64_t a_vertexLayout)
		{
			// Some skinned eye meshes omit TEXCOORD2. DCLFPullFloat reads zero then, as the native input assembler does.
			constexpr std::uint32_t optionalEyeParameter = 1u << 8;
			if (const std::uint32_t missing = a_attributes & ~optionalEyeParameter & ~VertexLayoutAttributes(a_vertexLayout))
				throw std::runtime_error(fmt::format("vertex attributes {:03X} (BSGraphics::Vertex::Attribute bits) are not in the geometry's layout {:016X}", missing,
					a_vertexLayout));
		}
		inline rhi::LayoutBindingRange LayoutRange(std::uint32_t a_binding, std::uint32_t a_count, rhi::ShaderStage a_stage, rhi::LayoutRangeSource a_source, std::size_t a_offset,
			bool a_samplers = false)
		{
			rhi::LayoutBindingRange range{};
			range.set = 0;
			range.binding = a_binding;
			range.count = a_count;
			range.visibility = a_stage;
			range.source = a_source;
			range.recordOffset = static_cast<std::uint32_t>(a_offset);
			range.samplers = a_samplers;
			return range;
		}
		inline rhi::LayoutBindingRange RangeFrom(rhi::LayoutBindingRange a_range, std::uint32_t a_root, std::uint32_t a_word)
		{
			a_range.addressRootIndex = a_root;
			a_range.addressOffset32 = a_word;
			return a_range;
		}
		inline rhi::LayoutBindingRange PushedRange(std::uint32_t a_binding, rhi::ShaderStage a_stage, std::uint32_t a_root, std::uint32_t a_word)
		{
			return RangeFrom(LayoutRange(a_binding, 1, a_stage, rhi::LayoutRangeSource::PushAddress, 0), a_root, a_word);
		}
		inline rhi::LayoutBindingRange FromMaterialRow(rhi::LayoutBindingRange a_range) { return RangeFrom(a_range, 0, kDrawPushMaterialRow); }
		inline rhi::LayoutBindingRange FromFrameRecord(rhi::LayoutBindingRange a_range) { return RangeFrom(a_range, 1, kFramePushRecord); }
		// Pass-wide block a_ordinal: that slot of the table the frame push names.
		inline rhi::LayoutBindingRange FrameBlockRange(std::uint32_t a_set, std::uint32_t a_binding, std::uint32_t a_count, rhi::ShaderStage a_stage, std::uint32_t a_ordinal)
		{
			auto range = RangeFrom(LayoutRange(a_binding, a_count, a_stage, rhi::LayoutRangeSource::PushIndex, a_ordinal), 1, kFramePushBlocks);
			range.set = a_set;
			return range;
		}
		inline rhi::LayoutBindingRange FrameTextureRange()
		{
			auto range = RangeFrom(LayoutRange(0, kTextureRegisters, rhi::ShaderStage::AllGraphics, rhi::LayoutRangeSource::PushIndex, 0), 1, kFramePushTextures);
			range.set = FrameSource::kBoundTextureSpace;
			range.shaderResources = true;
			return range;
		}

		inline rhi::LayoutBindingRange BoundRowsRange()
		{
			auto range = RangeFrom(LayoutRange(0, FrameSource::kBoundRows, rhi::ShaderStage::Pixel, rhi::LayoutRangeSource::PushAddress, 0), 0, kDrawPushBoundRows);
			range.set = FrameSource::kBoundRowSpace;
			return range;
		}

		std::vector<rhi::LayoutBindingRange> MainLayoutRanges(bool a_pulled);
		/** @brief The pulled ranges of the vertex or the pixel stage, for a compute stage built from it. */
		std::vector<rhi::LayoutBindingRange> ComputeLayoutRanges(rhi::ShaderStage a_stage);
		std::vector<rhi::LayoutBindingRange> ShadowLayoutRanges();
	}

	struct DrawPipelines::Impl
	{
		struct Entry
		{
			std::uint32_t index = kNotReady;  // handed out once a published set version holds the pipeline
			std::uint32_t slot = kNotReady;
			bool failed = false;
		};
		static constexpr std::uint32_t kNoZGroup = ~0u;
		struct ShadowRequest
		{
			ShadowPipelineKey viewKey{};
			ShadowPipelineKey casterKey{};
			std::uint32_t occlusion = ~0u;
		};

		/** @brief One version of the main set. Recordings keep the version they used, and with it its pipelines. */
		struct SetVersion
		{
			// Null at a free index.
			std::vector<org::services::PipelinePayload> pipelines;
			std::vector<std::uint32_t> zGroupOf, zGroupFirst;
			std::uint32_t applied = 0;  // the lane's set serial it holds
		};
		struct ShadowSetVersion
		{
			std::vector<org::services::PipelinePayload> pipelines;
			std::vector<rhi::PipelineHandle> handles;
			std::vector<std::uint64_t> layouts;
			std::vector<std::uint8_t> discards;
			std::uint32_t applied = 0;
		};
		// A new version is made when recordings hold all others, so a new pipeline never waits for a recording.
		template <class Version>
		struct Versions
		{
			std::vector<std::shared_ptr<Version>> owned;
			org::async::PublishedValue<Version> published;
			std::vector<std::shared_ptr<Version>> retired;
			std::uint32_t handedOut = 0;  // the count or set serial at the last hand-out

			void Retire()
			{
				for (auto& version : owned)
					if (version)
						retired.push_back(std::move(version));
				owned.clear();
				published.Publish(nullptr);
				handedOut = 0;
			}

			/** @brief Brings a free or new version up to a_admitted and publishes it. False if the published one is there already. */
			template <class Apply>
			bool Publish(std::uint32_t a_admitted, Apply&& a_apply)
			{
				published.Collect();
				std::erase_if(retired, [](const std::shared_ptr<Version>& a_version) { return a_version.use_count() == 1; });
				const auto current = published.Load();
				if (current && current->applied == a_admitted)
					return false;
				auto free = std::ranges::find_if(owned, [&](const std::shared_ptr<Version>& a_version) {
					return !a_version || (a_version != current && a_version.use_count() == 1);
				});
				if (free == owned.end())
					free = owned.insert(owned.end(), nullptr);
				auto& version = *free;
				// Orders this after whatever the last holder's recording did with it.
				std::atomic_thread_fence(std::memory_order_acquire);
				if (!version)
					version = std::make_shared<Version>();
				a_apply(*version);
				version->applied = a_admitted;
				published.Publish(version);
				// A version nobody holds drops its pipelines, or a released one would live until the version's next use.
				for (auto& other : owned)
					if (other && other != version && Util::SoleOwner(other))
						other->pipelines = {};
				return true;
			}
		};

		rhi::Device device{};
		rhi::PipelineLayoutPtr layout;
		rhi::PipelineLayoutPtr shadowLayout;
		rhi::PipelineLayoutPtr zLayout;
		// The foliage's compute stages (FoliageVisibility.h). Null without them.
		rhi::PipelineLayoutPtr foliagePoseLayout, foliageLightLayout;
		rhi::CommandSignaturePtr zDrawSignature;
		// With bound rows, the draw's rows and then its arguments. Else null, and zDrawSignature serves.
		rhi::CommandSignaturePtr boundRowsDrawSignature;
		std::array<rhi::CommandSignaturePtr, kDrawFamilyLanes> familySignatures;
		// An instance word, then DrawIndexedInstanced's arguments. Only D3D12 below Shader Model 6.8 reads the word.
		rhi::CommandSignaturePtr familyInstanceWordIndexedSignature;
		/** @brief Null if it could not be made. Valid after InstallFeatures. */
		const rhi::CommandSignaturePtr& FamilySignature(Api::DrawFamily a_family) const
		{
			if (Extensions::DrawFamilyOf(a_family).contribution.program.signature == Api::DrawFamilySignature::InstanceWordDrawIndexedInstanced)
				return familyInstanceWordIndexedSignature;
			return familySignatures[static_cast<std::size_t>(a_family)];
		}
		struct FamilyBuilt
		{
			rhi::PipelinePtr depth;
			std::array<rhi::PipelinePtr, 2> colours;  // the second is null with one colour program
			bool frontCCW = false;
		};
		std::array<std::atomic<bool>, kDrawFamilyLanes> familyAsked{};  // the game half asks
		bool refractionAsked = false;
		ankerl::unordered_dense::set<ForwardPipelineKey, ForwardPipelineKeyHash> forwardAsked;
		rhi::PipelineLayoutHandle ShadowLayout() const { return shadowLayout->GetHandle(); }
		rhi::CommandSignaturePtr shadowDrawSignature;
		rhi::CommandSignaturePtr shadowViewDrawSignature;
		bool supported = false;
		bool d3d12 = false;  // plain draws only
		// D3D12 below Shader Model 6.8: the signatures write the first instance into kDrawPushInstance.
		bool instanceWord = false;
		bool gpuDriven = false;
		bool attempted = false;
		struct Artifact
		{
			org::services::PipelinePayload payload;
			std::string error;
			explicit operator bool() const noexcept { return payload != nullptr; }
		};
		/** @brief Any thread. a_done runs on the thread that built it. With a_background the build queues behind every other one until it is promoted. */
		template <class Done>
		static void RequestBuild(std::function<org::services::PipelinePayload()> a_build, Done a_done, std::shared_ptr<BackgroundBuild> a_background = {})
		{
			buildsInFlight.fetch_add(1, std::memory_order_relaxed);
			const bool play = !a_background;
			auto submit = a_background ? BackgroundSubmitter(std::move(a_background)) : BuildSubmitter();
			org::services::BuildPipeline(submit, std::move(a_build), [a_done = std::move(a_done), play](org::services::LiveBuild a_built) {
				if (play)
					playBuildsFinished.fetch_add(1, std::memory_order_relaxed);
				buildsInFlight.fetch_sub(1, std::memory_order_relaxed);
				a_done(Artifact{ std::move(a_built.payload), std::move(a_built.error) });
			});
		}
		/** @brief Unfinished builds, which the load hold waits for. Any thread. */
		static inline std::atomic<std::uint32_t> buildsInFlight{ 0 };
		/** @brief Finished builds that were not background builds. Any thread. */
		static inline std::atomic<std::uint32_t> playBuildsFinished{ 0 };
		/** @brief A pipeline's hot reload registration. */
		struct Live
		{
			org::services::LivePipelineDesc desc;
			std::uint64_t fingerprint = 0;
			std::uint64_t builtFor = 0;  // its program's sources generation
		};
		/** @brief A rebuild makes the pipeline again only when its program changed or it is forced. */
		template <class P, class RebuildProgram, class BuildPayload>
		static std::shared_ptr<const Live> MakeLive(std::string a_id, std::string a_source, const P& a_program, RebuildProgram a_rebuildProgram, BuildPayload a_build)
		{
			auto live = std::make_shared<Live>();
			live->desc.id = std::move(a_id);
			live->desc.sources = { std::move(a_source) };
			live->desc.rebuild = [a_rebuildProgram, a_build](const org::services::LiveRebuildRequest& a_request, org::services::LiveRebuildDone a_done) {
				auto rebuilt = [a_request, a_build, a_done = std::move(a_done)](std::shared_ptr<const P> a_rebuilt, std::string a_error) {
					if (!a_rebuilt)
						return a_done({ .error = std::move(a_error) });
					const std::uint64_t fingerprint = a_rebuilt->fingerprint;
					if (fingerprint == a_request.fingerprint && !a_request.force)
						return a_done({ .fingerprint = fingerprint });
					// The program's last compile may have completed on any thread.
					auto task = [a_request, a_rebuilt, a_build, a_done, fingerprint] {
						if (a_request.Superseded())
							return a_done({ .error = "superseded by a newer reload" });
						try {
							a_done({ .payload = a_build(*a_rebuilt), .fingerprint = fingerprint });
						} catch (const std::exception& e) {
							a_done({ .error = e.what() });
						}
					};
					if (!BuildSubmitter(BuildKind::Reload)(task))
						task();
				};
				a_rebuildProgram(ShaderPrograms::Rebuilt<P>{ std::move(rebuilt), a_request.superseded });
			};
			live->fingerprint = a_program.fingerprint;
			live->builtFor = a_program.sourcesGeneration;
			return live;
		}
		/** @brief Lane. Null without a registry. */
		static std::shared_ptr<org::services::LivePipelineSlot> RegisterLive(const std::shared_ptr<const Live>& a_live, const org::services::PipelinePayload& a_payload)
		{
			auto* registry = RenderGraphRuntime::PipelineRegistry();
			if (!a_live || !registry)
				return {};
			return registry->Register(a_live->desc, a_payload, a_live->fingerprint, a_live->builtFor);
		}

		// Finished builds, which their callbacks push and the lane drains.
		struct MainDone
		{
			PipelineKey key;
			Artifact artifact;
			std::shared_ptr<const Live> live;
		};
		struct ShadowDone
		{
			ShadowPipelineKey key;
			Artifact artifact;
			std::shared_ptr<const Live> live;
		};
		struct FamilyDone
		{
			Artifact artifact;
			std::shared_ptr<const Live> live;
		};
		struct ForwardDone
		{
			ForwardPipelineKey key;
			Artifact artifact;
			std::shared_ptr<const Live> live;
		};
		struct RefractionDone
		{
			bool lines = false;
			std::uint32_t generation = 0;
			DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
			Artifact artifact;
			std::shared_ptr<const Live> live;
		};
		struct Completions
		{
			RenderGraph::Frame::EventQueue<MainDone, 1024> main;
			RenderGraph::Frame::EventQueue<ShadowDone, 1024> shadow;
			std::array<RenderGraph::Frame::EventQueue<FamilyDone, 16>, kDrawFamilyLanes> family;
			RenderGraph::Frame::EventQueue<ForwardDone, 256> forward;
			RenderGraph::Frame::EventQueue<RefractionDone, 16> refraction;
			// Requests to the lane, and its engine state requests to the render thread.
			RenderGraph::Frame::EventQueue<PipelineKey, 256> warmRequests;
			RenderGraph::Frame::EventQueue<std::shared_ptr<PipelineCodeRequest>, 8> codeRequests;
			RenderGraph::Frame::EventQueue<ShadowRequest, 1024> shadowRequests;
			RenderGraph::Frame::EventQueue<ForwardPipelineKey, 256> forwardRequests;
			std::array<std::atomic<bool>, kDrawFamilyLanes> familyRequest{};
			std::atomic<bool> refractionRequest{ false };
			RenderGraph::Frame::EventQueue<std::uint32_t, 64> stateRequests;
			RenderGraph::Frame::EventQueue<std::uint64_t, 64> deferredStateRequests;
		};
		// Never freed, because a build may complete while the process tears down.
		Completions* completions = new Completions;

		// A shader reload's start and its swap wake the lane.
		Impl()
		{
			if (auto* registry = RenderGraphRuntime::PipelineRegistry())
				registry->AddListener([] { WakePipelineLane(); });
		}

		// Render thread. The lane reads the posted copy.
		struct ShadowRasterState
		{
			float depthBias = 0.0f;
			float depthBiasClamp = 0.0f;
			float slopeScaledDepthBias = 0.0f;
			rhi::CullMode cull = rhi::CullMode::Back;
			bool frontCCW = false;
			// D3D11's DepthClipEnable. Off clamps depth to the viewport's range instead of clipping.
			bool depthClip = true;
			// For a sun cascade with Interior Sun window entries: clips casters sunward of a window pane.
			bool windowClip = false;
			// Only makes an unculled twin's id differ (ShadowTwoSidedTwin). No pipeline is built from it.
			bool twoSidedTwin = false;
			// The occlusion maps' can differ from the shadow maps'.
			DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;

			bool operator==(const ShadowRasterState&) const = default;
		};
		std::vector<ShadowRasterState> shadowRasterStates;

		/** @brief Render thread. The engine's FrontCounterClockwise. Every state and CS cascade copy has the same. */
		std::optional<bool> EngineFrontCCW()
		{
			if (!engineFrontCCW) {
				if (auto* state = EngineRasterStates()[0][1][0][0]) {
					D3D11_RASTERIZER_DESC desc{};
					state->GetDesc(&desc);
					engineFrontCCW = desc.FrontCounterClockwise != FALSE;
					logger::info("[DCLF] engine rasterizer winding: front face {}", *engineFrontCCW ? "counter-clockwise" : "clockwise");
				}
			}
			return engineFrontCCW;
		}
		std::optional<bool> engineFrontCCW;
		std::uint32_t loggedShadowRasterFailures = 0;
		struct ZPipelines
		{
			rhi::PipelinePtr depth;
			// The focus marks' variant: depth test only, stencil set to the reference.
			rhi::PipelinePtr mark;
			// For MakePicturePipelines.
			StageBinary stage;
			rhi::SubobjRaster raster{};
			DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;
		};
		struct Built
		{
			std::array<rhi::PipelinePtr, kVariantCount> pipelines;
			std::array<RegisterUsage, kVariantCount> usage;
			bool discards = false;
			std::shared_ptr<const ZPipelines> z;  // null for a program family's key
			rhi::PipelinePtr pulledColour;
			rhi::PipelinePtr pulledDecalDepth;
			// The foliage visibility path's: the depth pipeline that also writes IDs, and the compute pipelines. All three or none.
			rhi::PipelinePtr foliageIds, foliagePose, foliageLight;
			// A deferred family key's pipeline per range, null where it does not draw.
			std::array<rhi::PipelinePtr, Api::kDeferredRanges> pulledDeferred;
			// Its alternate program's, null where it has none.
			std::array<rhi::PipelinePtr, Api::kDeferredRanges> pulledDeferredAlternate;
			std::array<std::uint8_t, Api::kDeferredRanges> deferredStencil{};
			ZPipelineKey zKey;
			std::shared_ptr<const ConstantTables> tables;
		};

		/** @brief The engine's state behind a key's RasterStateBits, in RHI terms. */
		struct EngineState
		{
			float depthBias = 0.0f;
			float depthBiasClamp = 0.0f;
			float slopeScaledDepthBias = 0.0f;
			rhi::BlendState blend{};
			bool valid = false;  // false if a state object was missing or the RHI cannot express it
			// An opaque key takes only the blend write masks.
			bool blendOnly = false;
		};
		// The engine lets alpha-tested draws write every channel and keeps plain opaque from writing RT0's alpha.
		static constexpr std::uint32_t kOpaqueWriteMode = 1, kAlphaTestedWriteMode = 10;
		/** @brief The engine state bits a key's build reads. An opaque key has none, and takes only the blend (a_blendOnly) of its write mode's state. */
		static std::uint32_t EngineStateBitsOf(const PipelineKey& a_key, bool& a_blendOnly)
		{
			if (const auto bits = RasterStateBits(a_key.rasterFlags)) {
				a_blendOnly = false;
				return bits;
			}
			constexpr std::uint32_t kDoAlphaTest = 1u << 20;
			// LOD techniques draw in write mode 1 even when alpha-tested, as the engine's main pass does, so G-buffer alpha keeps what lies beneath.
			const std::uint32_t technique = (a_key.passDescriptor >> 24) & 0x3f;
			const bool lod = technique == 9 || technique == 13 || technique == 15 || technique == 18;
			const std::uint32_t writeMode = (a_key.pixelDescriptor & kDoAlphaTest) && !lod ? kAlphaTestedWriteMode : kOpaqueWriteMode;
			a_blendOnly = true;
			return writeMode << kRasterWriteModeShift;
		}
		ankerl::unordered_dense::map<std::uint32_t, EngineState> engineStates;
		std::uint32_t loggedStateFailures = 0;

		EngineState ReadEngineState(std::uint32_t a_stateBits, std::string& a_error);

		/** @brief A deferred range's state, from the engine's state objects. */
		struct DeferredEngineState
		{
			rhi::BlendState blend{};
			rhi::DepthStencilState depthStencil{};
			bool valid = false;  // false when an object is missing, the RHI cannot express it, or its stencil write mask is wrong
		};
		struct DeferredTargets
		{
			std::array<rhi::Format, Api::kDeferredRangeTargets> formats{};
			std::uint32_t count = 0;
			bool read = false;  // every target had a format
			bool operator==(const DeferredTargets&) const = default;
		};
		static std::uint64_t PackDeferredState(const Api::DeferredRangeState& a_state);
		static Api::DeferredRangeState UnpackDeferredState(std::uint64_t a_packed);
		static DeferredEngineState ReadDeferredState(const Api::DeferredRangeState& a_state, std::string& a_error);
		ankerl::unordered_dense::map<std::uint64_t, DeferredEngineState> deferredEngineStates;
		std::vector<std::uint64_t> pendingDeferredStates;  // read at the next capture
		/** @brief Reads the deferred states asked for and the ranges' target formats. True on a change. Render thread, or the main thread at startup. */
		bool CaptureDeferredInputs();

		/** @brief The builds' inputs from the render thread. */
		struct FrameInput
		{
			TargetFormats targets;
			// Every state asked for, valid or not.
			std::shared_ptr<const ankerl::unordered_dense::map<std::uint32_t, EngineState>> states;
			std::optional<bool> frontCCW;
			RE::BSShader* lighting = nullptr;
			std::array<const void*, Extensions::kProgramFamilies> familySource{};
			RE::BSShader* utility = nullptr;
			DXGI_FORMAT shadowFormat = DXGI_FORMAT_UNKNOWN, occlusionFormat = DXGI_FORMAT_UNKNOWN;
			std::shared_ptr<const std::vector<ShadowRasterState>> shadowStates;
			std::array<ForwardTargets, Extensions::kViewSets> viewTargets{};
			std::shared_ptr<const ankerl::unordered_dense::map<std::uint64_t, DeferredEngineState>> deferredStates;
			std::array<DeferredTargets, Api::kDeferredRanges> deferredTargets{};
			RE::BSShader* refractionUtility = nullptr;
			DXGI_FORMAT refractionFormat = DXGI_FORMAT_UNKNOWN;
			std::uint8_t refractionWriteMask = 0xF;
		};
		::RenderGraph::Frame::LatestSlot<FrameInput, ::RenderGraph::Frame::WholeValue> inputSlot;
		FrameInput renderInput;
		// Any thread sets one (SetFamilyInputs), and the lane takes each change.
		std::array<std::atomic<RE::BSShader*>, kDrawFamilyLanes> drawFamilySource{};
		std::vector<std::uint32_t> pendingStateBits;  // readable only in the deferred pass
		::RenderGraph::Frame::LatestSlot<PipelineCatalog, ::RenderGraph::Frame::WholeValue> catalogSlot;
		::RenderGraph::Frame::LatestSlot<UsedPipelineKeys, ::RenderGraph::Frame::WholeValue> usedSlot;

		/** @brief Render thread. */
		void PostInput(const DrawPipelines& a_owner)
		{
			renderInput.targets = a_owner.targets;
			inputSlot.Post(std::make_unique<FrameInput>(renderInput));
			WakePipelineLane();
		}

		struct FamilyCounters
		{
			std::atomic<std::uint32_t> requested{ 0 }, ready{ 0 }, failed{ 0 }, setPublishes{ 0 }, zPipelines{ 0 }, zDepthOnly{ 0 };
		};
		struct ForwardEntry
		{
			org::services::PipelinePayload built;
			std::shared_ptr<org::services::LivePipelineSlot> slot;
			bool requested = false;
			bool failed = false;
		};
		template <class Key, class Hash, class E, class Asked>
		struct PipelineFamily
		{
			ankerl::unordered_dense::map<Key, E, Hash> entries;
			std::uint32_t failedEntries = 0;
			Asked asked;
			// Retried when their program finishes, and when an input changes.
			ankerl::unordered_dense::map<std::uint64_t, std::vector<Key>> programWaiters;
			std::vector<Key> blocked;
			std::uint32_t loggedFailures = 0;
			// Per program family, so Lighting's failures cannot use up the log for another's.
			std::array<std::uint32_t, Extensions::kProgramFamilies> familyLoggedFailures{};
			FamilyCounters counters;
			bool refusedFull = false;  // Full turned a key away, which waits in blocked

			bool HasRoom() const { return entries.size() - failedEntries < kMaxPipelines; }
			/** @brief At capacity, counting queued builds: no further pipeline is made, which is a frame error. */
			bool Full()
			{
				if (HasRoom())
					return false;
				refusedFull = true;
				::RenderGraph::Frame::Driver::NoteTapError(::RenderGraph::Frame::Driver::TapError::DrawInputs, ::RenderGraph::Frame::SegmentId::Count,
					fmt::format("the scene needs more than the {} pipelines a set holds; the objects of any other are not drawn", kMaxPipelines));
				return true;
			}
			/** @brief a_key's program can never be made. */
			void FailForGood(const Key& a_key)
			{
				entries.try_emplace(a_key).first->second.failed = true;
				++failedEntries;
			}
			template <class Request>
			void RetryProgram(std::uint64_t a_program, Request&& a_request)
			{
				const auto waiting = programWaiters.find(a_program);
				if (waiting == programWaiters.end())
					return;
				const auto keys = std::move(waiting->second);
				programWaiters.erase(waiting);
				for (const auto& key : keys)
					a_request(key);
			}
			template <class Request>
			void RetryBlocked(Request&& a_request)
			{
				for (const auto& key : std::exchange(blocked, {}))
					a_request(key);
			}
			template <class Request>
			void RetryRefused(Request&& a_request)
			{
				if (!refusedFull || !HasRoom())
					return;
				refusedFull = false;
				RetryBlocked(a_request);
			}
		};

		/** @brief The lane's state. Only its passes touch it, one at a time, except the counters. */
		struct Lane : PipelineFamily<PipelineKey, PipelineKeyHash, Entry, ankerl::unordered_dense::map<PipelineKey, std::uint32_t, PipelineKeyHash>>
		{
			std::shared_ptr<const FrameInput> input;
			std::array<RE::BSShader*, kDrawFamilyLanes> drawFamilySource{};
			ankerl::unordered_dense::set<std::uint32_t> statesAsked;
			// For RequestCode, while CS_INTEL_GPU_CAPTURE is on.
			ankerl::unordered_dense::map<PipelineKey, std::function<org::services::PipelinePayload()>, PipelineKeyHash> codeBuilds;
			ankerl::unordered_dense::set<std::uint64_t> deferredStatesAsked;
			ShaderPrograms::Finished finishedPrograms;
			Versions<SetVersion> versions;
			// By set index, null for a free one. Not necessarily published yet.
			std::vector<org::services::PipelinePayload> setPipelines;
			std::vector<std::shared_ptr<org::services::LivePipelineSlot>> setSlots;
			std::vector<std::uint32_t> freeIndices;
			// Moves with every admission and release.
			std::uint32_t setSerial = 0;
			std::uint64_t registryGeneration = 0;
			// Z groups by set index, and each group's first member, member count and key. An empty group is free.
			std::vector<std::uint32_t> zGroupOf, zGroupFirst, zGroupMembers;
			std::vector<ZPipelineKey> zGroupKeys;
			std::vector<std::uint32_t> freeZGroups;
			ankerl::unordered_dense::map<ZPipelineKey, std::uint32_t, ZPipelineKeyHash> zGroups;
			std::vector<std::array<RegisterUsage, kVariantCount>> usage;
			std::vector<std::shared_ptr<const ConstantTables>> constantTables;
			// The keys the scene uses, with the slot that named each first. Any other build warms the caches and is dropped.
			ankerl::unordered_dense::map<PipelineKey, std::uint32_t, PipelineKeyHash> used;
			// Built once this session, so a later build is no precompile miss.
			ankerl::unordered_dense::set<PipelineKey, PipelineKeyHash> warmed;
			// Asked for by WarmLighting and not built yet.
			ankerl::unordered_dense::set<PipelineKey, PipelineKeyHash> warming;
			struct Residency
			{
				std::atomic<std::uint32_t> resident{ 0 }, released{ 0 }, dropped{ 0 }, recreated{ 0 };
				// The scene's waits from a key's first use to the catalog naming it, and how many took over one, two and four 60 Hz frames.
				std::atomic<std::uint32_t> waits{ 0 }, waitsOver1{ 0 }, waitsOver2{ 0 }, waitsOver4{ 0 };
				std::atomic<std::uint64_t> waitMicros{ 0 }, longestWaitMicros{ 0 };
			};
			// To show keys that leave and come back again and again.
			struct Releases
			{
				std::uint32_t count = 0;
				std::chrono::steady_clock::time_point last;
			};
			ankerl::unordered_dense::map<PipelineKey, Releases, PipelineKeyHash> releases;
			std::atomic<std::uint32_t> keysReleasedThrice{ 0 }, mostReleases{ 0 };
			// The first use of each key the catalog does not name yet.
			ankerl::unordered_dense::map<PipelineKey, std::chrono::steady_clock::time_point, PipelineKeyHash> usedSince;
			Residency residency;
			std::uint64_t revision = 0;
			bool dirty = false;  // publish the catalog at the end of the pass, and wake a scene pass for it
			// Publish it without a wake: what moved is only keys the startup step asked for, which no draw waits for.
			bool dirtyUnasked = false;
			bool unannounced = false;  // a catalog was published without a wake since the last one
			bool announce = false;     // play asked for a key that such a catalog may hold
			std::atomic<std::uint32_t> catalogs{ 0 }, catalogsUnannounced{ 0 };
			struct ProgramFamilyCounters
			{
				std::atomic<std::uint32_t> requested{ 0 }, ready{ 0 }, failed{ 0 };
			};
			std::array<ProgramFamilyCounters, Extensions::kProgramFamilies> programFamilyCounters;
			/** @brief The shadow views' set, for the shadow map format. */
			struct Shadow : PipelineFamily<ShadowPipelineKey, ShadowPipelineKeyHash, Entry, ankerl::unordered_dense::map<ShadowPipelineKey, ShadowRequest, ShadowPipelineKeyHash>>
			{
				Versions<ShadowSetVersion> versions;
				std::vector<org::services::PipelinePayload> setPipelines;
				std::vector<std::shared_ptr<org::services::LivePipelineSlot>> setSlots;
				std::vector<std::uint64_t> layouts;
				std::vector<std::uint8_t> discards;
			};
			Shadow shadow;
			struct FamilyLane
			{
				bool asked = false;
				bool requested = false;
				bool failed = false;
				org::services::PipelinePayload built;
				std::shared_ptr<org::services::LivePipelineSlot> slot;
				// Kept for the process, because a recording may still draw with them.
				std::vector<org::services::PipelinePayload> retired;
				ProgramFamilyCounters counters;
			};
			std::array<FamilyLane, kDrawFamilyLanes> families;
			struct Refraction
			{
				bool asked = false;
				bool requested = false;
				bool failed = false;
				std::uint32_t generation = 0;  // a build for an earlier one is dropped
				DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
				org::services::PipelinePayload built;
				std::shared_ptr<org::services::LivePipelineSlot> slot;
				std::vector<org::services::PipelinePayload> retired;
				ProgramFamilyCounters counters;
				void Reset();
			};
			Refraction refraction;
			Refraction refractionLines;  // for line lists
			/** @brief The forward pipelines. Recordings bind them by handle, so every build is kept for the process. */
			struct Forward : PipelineFamily<ForwardPipelineKey, ForwardPipelineKeyHash, ForwardEntry, ankerl::unordered_dense::set<ForwardPipelineKey, ForwardPipelineKeyHash>>
			{
				std::vector<org::services::PipelinePayload> retired;
			};
			Forward forward;
		};
		Lane lane;

		/** @brief An expanded key's manifest line, kept until play asks for the key. */
		struct ManifestLine
		{
			std::string tag;
			PipelineWords identity, inputs;
		};
		/** @brief One family's keys of the startup step, and the lines of those the expander made (PipelineExpander.h). */
		template <class Key, class Hash>
		struct StartupJob
		{
			std::vector<Key> keys;
			ankerl::unordered_dense::map<Key, ManifestLine, Hash> expanded;
		};
		template <class Key, class Hash>
		struct StartupKeys
		{
			// Requested and not finished.
			ankerl::unordered_dense::set<Key, Hash> keys;
			// Play has not asked for these. Not read for main keys, where Lane::used and Lane::warming tell.
			ankerl::unordered_dense::set<Key, Hash> startupOnly;
			// Expanded keys play has not asked for. A build of one is not recorded in the manifest, and a failed one is listed as unbuildable.
			ankerl::unordered_dense::map<Key, ManifestLine, Hash> expanded;
			// Expanded keys play asked for while they were building.
			ankerl::unordered_dense::map<Key, ManifestLine, Hash> listWhenBuilt;
			// The step's background builds and the keys play asked for. Play's builds are promoted, or queue with play's when requested.
			ankerl::unordered_dense::map<Key, std::shared_ptr<BackgroundBuild>, Hash> background;
			ankerl::unordered_dense::set<Key, Hash> playAsked;

			std::shared_ptr<BackgroundBuild> Background(const Key& a_key) { return background.insert_or_assign(a_key, std::make_shared<BackgroundBuild>()).first->second; }
			void EndStep()
			{
				background.clear();
				playAsked.clear();
			}
		};
		/** @brief The startup step's keys, decoded on the main thread and posted once to the lane. */
		struct PrecompileJob
		{
			StartupJob<PipelineKey, PipelineKeyHash> main;
			// Their range states and targets are read before the job is posted.
			std::vector<PipelineKey> deferred;
			// The engine states recorded in the manifest, by state bits.
			ankerl::unordered_dense::map<std::uint32_t, EngineState> states;
			StartupJob<ShadowPipelineKey, ShadowPipelineKeyHash> shadow;
			StartupJob<ForwardPipelineKey, ForwardPipelineKeyHash> forward;
			std::array<bool, kDrawFamilyLanes> families{};
			bool refraction = false;
			std::string sources;             // for the summary
			std::uint32_t otherTargets = 0;  // lines for another session's targets
			std::chrono::steady_clock::time_point started;
			// Whether the inputs posted before the job can build each kind. If so, the lane waits for them.
			bool mainInputs = false, shadowInputs = false;
		};
		::RenderGraph::Frame::LatestSlot<PrecompileJob, ::RenderGraph::Frame::WholeValue> precompileSlot;
		std::unique_ptr<PrecompileJob> heldPrecompileJob;
		/** @brief The startup step (PipelinePrecompile.cpp). */
		struct Precompile
		{
			// Any thread.
			std::atomic<bool> pending{ false };
			std::atomic<std::uint32_t> total{ 0 }, built{ 0 }, failed{ 0 }, deferred{ 0 };
			// The unfinished keys a load waits for: without the expander's guesses play has not asked for.
			std::atomic<std::uint32_t> listedLeft{ 0 };
			// Main thread.
			bool started = false;
			// The lane's.
			bool active = false;
			StartupKeys<PipelineKey, PipelineKeyHash> main;
			StartupKeys<ShadowPipelineKey, ShadowPipelineKeyHash> shadow;
			StartupKeys<ForwardPipelineKey, ForwardPipelineKeyHash> forward;
			std::array<bool, kDrawFamilyLanes> families{};
			bool refraction = false;
			std::array<bool, kDrawFamilyLanes> familyStartupOnly{};
			bool refractionStartupOnly = false;
			std::uint32_t expandedFailed = 0;
			std::uint32_t promoted = 0;
			// A draw family's state bits when built from a recorded state not yet checked, else ~0.
			std::array<std::uint32_t, kDrawFamilyLanes> familyRecordedBits = MakeFamilyRecordedBits();
			// Built from a recorded state that turned out wrong, so built again.
			std::array<bool, kDrawFamilyLanes> familyRebuild{};
			// Asked for by the step, so their builds are not logged as on demand.
			std::array<bool, kDrawFamilyLanes> listedFamilies{};
			// Manifest states, used until the render thread has read the live ones.
			ankerl::unordered_dense::map<std::uint32_t, EngineState> recordedStates;
			// Keys built from a recorded state not checked yet, with its bits.
			ankerl::unordered_dense::map<PipelineKey, std::uint32_t, PipelineKeyHash> recordedUse;
			// Built from a recorded state that turned out wrong.
			std::vector<PipelineKey> rebuild;
			// The stages finished before the step's first request (ShaderPrograms::CountStages).
			static constexpr std::uint32_t kNoStageBase = ~0u;
			std::atomic<std::uint32_t> stageBase{ kNoStageBase };
			std::atomic<bool> ended{ false };
			std::uint32_t stageCompiles = 0;
			std::uint32_t otherTargets = 0;
			std::string sources;
			std::chrono::steady_clock::time_point startedAt;
			std::uint64_t pumpBusyAtStart = 0;  // for the average builds at once

			static std::array<std::uint32_t, kDrawFamilyLanes> MakeFamilyRecordedBits()
			{
				std::array<std::uint32_t, kDrawFamilyLanes> bits;
				bits.fill(~0u);
				return bits;
			}
		};
		Precompile precompile;
		// DrawPipelines::targets is set. For PrepareStages, on another thread.
		std::atomic<bool> targetsKnown{ false };
		// The same for the session, so no key holds it.
		DXGI_FORMAT taaMaskFormat = DXGI_FORMAT_UNKNOWN;

		/** @brief The state bits a main line's build reads, for the expander. None for another kind of line. */
		static std::optional<std::uint32_t> ManifestStateBits(const PipelineWords& a_identity);
		static std::string MainManifestTag(const PipelineKey& a_key);
		// Manifest identities hold what a pipeline is built for: the key's words, the target formats and the winding. The decoders return false when malformed.
		static PipelineWords MainManifestIdentity(const PipelineKey& a_key, const TargetFormats& a_targets, bool a_frontCCW);
		static std::string DeferredManifestTag(const PipelineKey& a_key);
		static PipelineWords DeferredManifestIdentity(const PipelineKey& a_key, bool a_frontCCW);
		static bool DeferredFromManifest(std::string_view a_tag, const PipelineWords& a_identity, PipelineKey& a_key, bool& a_frontCCW);
		/** @brief A line's inputs: the state bits and the engine state read for them. */
		static PipelineWords EngineStateWords(std::uint32_t a_bits, const EngineState& a_state);
		static bool MainFromManifest(const PipelineWords& a_identity, const PipelineWords& a_inputs, PipelineKey& a_key, TargetFormats& a_targets, bool& a_frontCCW,
			std::uint32_t& a_bits, EngineState& a_state);
		/** @brief Leaves out the view state id, which is the session's. */
		static PipelineWords ShadowManifestIdentity(const ShadowPipelineKey& a_key, const ShadowRasterState& a_state);
		/** @brief Leaves the key's view state 0. */
		static bool ShadowFromManifest(const PipelineWords& a_identity, ShadowPipelineKey& a_key, ShadowRasterState& a_state);
		/** @brief Also false when not for a_bits. */
		static bool EngineStateFromWords(const PipelineWords& a_inputs, std::uint32_t a_bits, EngineState& a_state);
		static PipelineWords ForwardManifestIdentity(const ForwardPipelineKey& a_key, const ForwardTargets& a_targets, bool a_frontCCW);
		static bool ForwardFromManifest(const PipelineWords& a_identity, ForwardPipelineKey& a_key, ForwardTargets& a_targets, bool& a_frontCCW);
		static std::string DrawFamilyManifestTag(Api::DrawFamily a_family);
		static PipelineWords DrawFamilyManifestIdentity(const TargetFormats& a_targets, bool a_frontCCW);
		static bool DrawFamilyFromManifest(const PipelineWords& a_identity, TargetFormats& a_targets, bool& a_frontCCW);
		static PipelineWords RefractionManifestIdentity(DXGI_FORMAT a_format, DXGI_FORMAT a_depthFormat, std::uint8_t a_writeMask, bool a_frontCCW);
		/** @brief Lane. Whether only the startup step asked for the key. */
		bool StartupOnly(const PipelineKey& a_key) const;
		bool StartupOnly(const ShadowPipelineKey& a_key) const;
		bool StartupOnly(const ForwardPipelineKey& a_key) const;
		/** @brief Lane. A key only the startup step asked for cannot be built. Drops it from the manifest, or lists it as unbuildable if the expander made it. */
		void ForgetStartupKey(const PipelineKey& a_key, std::string_view a_why);
		void ForgetStartupKey(const ShadowPipelineKey& a_key, std::string_view a_why);
		void ForgetStartupKey(const ForwardPipelineKey& a_key, std::string_view a_why);
		void ForgetStartupFamily(std::size_t a_family, std::string_view a_why);
		void ForgetStartupRefraction(std::string_view a_why);
		static std::string_view ProgramFailureReason(const ProgramFailure& a_failure);
		/** @brief Ends the session, since nothing else draws what needs the program. */
		[[noreturn]] static void FailProgram(const ProgramFailure& a_failure);
		/** @brief Lane. Records an expanded key's line once its build succeeded, if play asked for it meanwhile. */
		template <class Key, class Hash>
		static void ListBuilt(ankerl::unordered_dense::map<Key, ManifestLine, Hash>& a_lines, const Key& a_key)
		{
			const auto found = a_lines.find(a_key);
			if (found == a_lines.end())
				return;
			PipelineManifest::Get().Record(found->second.tag, found->second.identity, found->second.inputs);
			a_lines.erase(found);
		}
		/** @brief Lists a built pipeline in the manifest if a_list says so, and takes a failed one's line out. */
		static void NoteBuild(const Artifact& a_artifact, const std::string& a_tag, const PipelineWords& a_identity, const PipelineWords& a_inputs = {}, bool a_list = true)
		{
			if (!a_artifact)
				PipelineManifest::Get().Forget(a_tag, a_identity);
			else if (a_list)
				PipelineManifest::Get().Record(a_tag, a_identity, a_inputs);
		}
		static bool HasPipeline(const Entry& a_entry) { return a_entry.slot != kNotReady; }
		static bool HasPipeline(const ForwardEntry& a_entry) { return a_entry.built != nullptr; }
		/** @brief Lane. Play asked for a key: moves its startup build ahead, and records an expanded key's line, now or once it is built. */
		template <class Family, class Key, class Hash>
		void Promote(const Family& a_family, StartupKeys<Key, Hash>& a_startup, const Key& a_key)
		{
			// A key without a handle has no build yet, which then queues with play's.
			if (a_startup.keys.contains(a_key) && a_startup.playAsked.insert(a_key).second) {
				++precompile.promoted;
				if (const auto found = a_startup.background.find(a_key); found != a_startup.background.end()) {
					found->second->Promote();
					a_startup.background.erase(found);
				}
			}
			const auto found = a_startup.expanded.find(a_key);
			if (found == a_startup.expanded.end())
				return;
			auto line = std::move(found->second);
			a_startup.expanded.erase(found);
			const auto entry = a_family.entries.find(a_key);
			if (entry == a_family.entries.end() || entry->second.failed)
				return;
			if (HasPipeline(entry->second))
				PipelineManifest::Get().Record(line.tag, line.identity, line.inputs);
			else
				a_startup.listWhenBuilt.insert_or_assign(a_key, std::move(line));
		}
		/** @brief Render thread, or the main thread before any world frame. a_added is set for a new state, and the caller posts the inputs. */
		std::uint32_t ShadowRasterStateIdOf(const ShadowRasterState& a_state, bool& a_added);
		/** @brief Lane. Requests the posted job's keys once its inputs are in. */
		void TakePrecompileJob();
		/** @brief Requests one family's startup keys, listed or expanded. a_ask returns false for a key the lane already has. */
		template <class Key, class Hash, class Ask, class Request>
		void AskStartup(StartupKeys<Key, Hash>& a_into, const StartupJob<Key, Hash>& a_job, bool a_expanded, Ask&& a_ask, Request&& a_request);
		/** @brief Lane, at the end of a pass. */
		void UpdatePrecompile();
		/** @brief Lane. Checks recorded states against the live ones. */
		void ValidateRecordedStates();
		void RebuildContradicted();

		/** @brief Publishes a family's admitted pipelines and hands out their indices. */
		template <class Family, class Version, class Publish, class OnReady>
		void PublishAdmitted(Family& a_family, Versions<Version>& a_versions, std::uint32_t a_admitted, Publish&& a_publish, OnReady&& a_onReady)
		{
			if (a_versions.Publish(a_admitted, a_publish))
				a_family.counters.setPublishes.fetch_add(1, std::memory_order_relaxed);
			if (a_versions.handedOut != a_admitted) {
				a_versions.handedOut = a_admitted;
				for (auto& [key, entry] : a_family.entries)
					if (entry.index == kNotReady && entry.slot != kNotReady) {
						entry.index = entry.slot;
						a_family.counters.ready.fetch_add(1, std::memory_order_relaxed);
						a_onReady(key);
					}
				lane.dirtyUnasked = true;  // the admissions marked what a draw waits for
			}
		}

		static void DrainLaneThunk();
		void DrainLane();
		/** @brief Requests a key's program, then its pipeline, or parks it until what it lacks arrives. */
		void TryRequest(const PipelineKey& a_key);
		/** @brief The same for a DeferredRanges family's key, with one build for all its ranges. The key fails if it cannot draw in one of them. */
		void TryRequestDeferred(const PipelineKey& a_key, std::uint32_t a_slot);
		void LogOnDemandBuild(const PipelineKey& a_key, Api::ProgramFamily a_family, std::uint32_t a_slot) const;
		/** @brief Requests every parked or failed key again. */
		void RetryAfterSourcesMoved();
		/** @brief Takes the payloads a reload swapped in, of every kind, and publishes the changed sets and the catalog. */
		void AdoptLivePipelines();
		void IndexMainBuilt(std::uint32_t a_index, const Built& a_built);
		void ReindexMainSet();
		void AdmitLane();
		/** @brief Requests the keys the scene newly uses and releases those it no longer uses. */
		void TakeUsedKeys();
		void TakeWarmRequests();
		/** @brief True when a draw family's shader changed. */
		bool TakeDrawFamilySources();
		void TakeCodeRequests();
		/** @brief The key's last scene user left. Older set versions keep its pipeline until their holders retire. */
		void ReleaseMain(const PipelineKey& a_key);
		void ReleaseIndex(std::uint32_t a_index);
		std::uint32_t ResidentMain() const;
		void TryRequestShadow(const ShadowPipelineKey& a_key);
		void AdmitShadow();
		void TryRequestFamily(Api::DrawFamily a_family);
		void TryRequestFamilies();
		void TakeFamilyRequests();
		void RetryFamilyPrograms(const ShaderPrograms::Finished& a_finished);
		void TryRequestForward(const ForwardPipelineKey& a_key);
		void TryRequestRefraction();
		void TryRequestRefraction(Lane::Refraction& a_entry, bool a_lines);
		void AdmitFamiliesAndForward();
		void PublishCatalog();
		/** @brief At the end of a pass: publishes the catalog when it moved, and wakes a scene pass when a draw may use what moved. */
		void PublishMoved();
		static std::string DescribeKey(const PipelineKey& a_key)
		{
			const auto family = KeyFamily(a_key.rasterFlags);
			return fmt::format("VS {:08X} PS {:08X} pass {:08X} ({}), raster {:X}, vertex layout {:016X}, runtime VS {:08X} PS {:08X}", a_key.vertexDescriptor,
				a_key.pixelDescriptor, a_key.passDescriptor,
				family != Api::ProgramFamily::Count ? std::string_view(Extensions::ProgramFamilyOf(family).keyName) : LightingTechniqueName((a_key.passDescriptor >> 24) & 0x3f),
				a_key.rasterFlags, a_key.vertexLayout, a_key.runtimeVertex, a_key.runtimePixel);
		}
		static std::string DescribeKey(const ShadowPipelineKey& a_key)
		{
			return fmt::format("shadow technique {:08X}, raster {:X}, vertex layout {:016X}, view state {}", a_key.technique, a_key.rasterFlags, a_key.vertexLayout, a_key.viewState);
		}
		static std::string DescribeKey(const ForwardPipelineKey& a_key)
		{
			return fmt::format("forward VS {:08X} PS {:08X} flags {:X}", a_key.vertexDescriptor, a_key.pixelDescriptor, a_key.flags);
		}

		bool Initialize();

		bool CreateLayout(std::span<const rhi::LayoutBindingRange> a_ranges, const rhi::PushConstantRangeDesc (&a_push)[2], rhi::PipelineLayoutPtr& a_out,
			std::string_view a_what);
		bool CreateDrawSignatures();
		bool CreateFoliageLayouts(std::span<const rhi::LayoutBindingRange> a_d3d12);

		// Set while a build is repeated for a code request. Create adds each colour pipeline's code.
		static inline thread_local std::vector<PipelineCodeRequest::Code>* t_codes = nullptr;
		/** @brief A pipeline description without vertex input. Create throws on failure. */
		struct PipelineDesc
		{
			PipelineDesc(rhi::PipelineLayoutHandle a_layout, std::span<const std::byte> a_vertex, std::span<const std::byte> a_pixel, DXGI_FORMAT a_depthFormat) :
				layout{ a_layout }, vertex{ rhi::ShaderStage::Vertex, { a_vertex.data(), static_cast<std::uint32_t>(a_vertex.size()) }, "main" },
				pixel{ rhi::ShaderStage::Pixel, { a_pixel.data(), static_cast<std::uint32_t>(a_pixel.size()) }, "main" }, hasPixel(!a_pixel.empty()),
				depthFormat{ rhi::helpers::ToRHI(a_depthFormat) }
			{
				blend.bs.numAttachments = 0;
				// AMD's Vulkan driver runs pixel shaders in waves of 64. The large lighting shaders need nearly every register and branch a
				// lot, and run faster in waves of 32: fewer lanes wait on a branch only some take, and small triangles leave fewer empty.
				// Small shaders (depth, shadows, effects) run faster in waves of 64.
				if (a_pixel.size() >= kWave32PixelBytes)
					pixel.preferredWaveSize = 32;
			}
			static constexpr std::size_t kWave32PixelBytes = 128 * 1024;
			rhi::SubobjLayout layout;
			rhi::SubobjShader vertex, pixel;
			bool hasPixel;
			rhi::SubobjRaster raster{};
			rhi::SubobjDepth depth{};
			rhi::SubobjBlend blend{};
			rhi::SubobjRTVs targets{};
			rhi::SubobjDSV depthFormat;
			rhi::SubobjInputLayout input{};
			rhi::PrimitiveTopology topology = rhi::PrimitiveTopology::TriangleList;

			void Lines(bool a_lines) { topology = a_lines ? rhi::PrimitiveTopology::LineList : rhi::PrimitiveTopology::TriangleList; }
			void Colour(DXGI_FORMAT a_format)
			{
				targets.rt.formats[targets.rt.count++] = rhi::helpers::ToRHI(a_format);
				blend.bs.numAttachments = targets.rt.count;
			}
			void Colours(const TargetFormats& a_targets)
			{
				for (std::uint32_t i = 0; i < a_targets.colorCount; ++i)
					Colour(a_targets.colors[i]);
			}
			/** @brief The main colour and the TAA mask. The engine blends the mask as the colour and leaves its alpha. a_mask: whether the draw writes it. */
			void ForwardColours(const TargetFormats& a_targets, bool a_mask)
			{
				Colour(a_targets.colors[0]);
				Colour(DrawPipelines::Get().impl->taaMaskFormat);
				auto& mask = blend.bs.attachments[1];
				mask = blend.bs.attachments[0];
				mask.enable = a_mask && mask.enable;
				mask.writeMask = static_cast<rhi::ColorWriteEnable>(a_mask ? 0x7 : 0);
			}
			void Create(rhi::Device a_device, rhi::PipelinePtr& a_out, std::string_view a_what) const
			{
				const rhi::SubobjPrimitiveTopology list{ topology };
				const rhi::PipelineStreamItem items[] = {
					rhi::Make(layout),
					rhi::Make(vertex),
					rhi::Make(raster),
					rhi::Make(depth),
					rhi::Make(blend),
					rhi::Make(targets),
					rhi::Make(depthFormat),
					rhi::Make(list),
					rhi::Make(input),
					rhi::Make(pixel),
				};
				// DXVK_PIPELINE_STATS logs statistics under this name.
				const std::string label = fmt::format("DCLF {}", a_what);
				rhi::vulkan::set_pipeline_statistics_label(label.c_str());
				PipelineCodeRequest::Code code{ label, {} };
				const bool wantsCode = t_codes && a_what.ends_with("color");
				if (wantsCode)
					rhi::vulkan::set_pipeline_cache_data_sink(&code.data);
				const auto result = a_device.CreatePipeline(items, static_cast<std::uint32_t>(std::size(items)) - (hasPixel ? 0u : 1u), a_out);
				if (wantsCode) {
					rhi::vulkan::set_pipeline_cache_data_sink(nullptr);
					if (!code.data.empty())
						t_codes->push_back(std::move(code));
				}
				rhi::vulkan::set_pipeline_statistics_label(nullptr);
				{
					PipelineCensus::PipelineNote note;
					note.name = label;
					if (result == rhi::Result::Ok && a_out) {
						const auto handle = a_out->GetHandle();
						note.handle = (std::uint64_t(handle.index) << 32) | handle.generation;
					}
					note.vertex = { static_cast<const std::byte*>(vertex.bytecode.data), vertex.bytecode.size };
					if (hasPixel)
						note.pixel = { static_cast<const std::byte*>(pixel.bytecode.data), pixel.bytecode.size };
					note.depthEnable = depth.ds.depthEnable;
					note.depthWrite = depth.ds.depthEnable && depth.ds.depthWrite;
					note.stencilWrite = depth.ds.stencilEnable && depth.ds.stencilWriteMask != 0;
					note.depthFunc = static_cast<std::uint32_t>(depth.ds.depthFunc);
					note.alphaToCoverage = blend.bs.alphaToCoverage;
					note.targets = targets.rt.count;
					PipelineCensus::Census().NotePipeline(note);
				}
				if (result != rhi::Result::Ok)
					throw std::runtime_error(fmt::format("CreatePipeline ({}) failed ({})", a_what, static_cast<int>(result)));
			}
		};

		static std::uint64_t ModuleHash(std::span<const std::byte> a_module) { return ankerl::unordered_dense::detail::wyhash::hash(a_module.data(), a_module.size()); }

		/** @brief Throws if one does not parse. */
		template <std::size_t N>
		static std::array<SpirvReflection, N> Parse(const std::array<std::span<const std::byte>, N>& a_modules)
		{
			std::array<SpirvReflection, N> out;
			for (std::size_t i = 0; i < N; ++i)
				if (!out[i].Parse(a_modules[i]))
					throw std::runtime_error("not SPIR-V");
			return out;
		}

		/** @brief A depth pipeline and one colour pipeline per colour program. */
		static org::services::PipelinePayload BuildDrawFamily(rhi::Device a_device, rhi::PipelineLayoutHandle a_zLayout, const ShaderPrograms::DrawProgram* a_program,
			std::uint8_t a_colours, bool a_visibility, TargetFormats a_targets, rhi::BlendState a_blend, bool a_frontCCW, std::string_view a_label);

		/** @brief Draws to kREFRACTION_NORMALS alone with depth LESS_EQUAL and no writes (AE 106599). No culling: the pixel stage drops one-sided back faces. */
		static org::services::PipelinePayload BuildRefraction(rhi::Device a_device, rhi::PipelineLayoutHandle a_layout, const ShaderPrograms::ShadowProgram* a_program,
			DXGI_FORMAT a_format, DXGI_FORMAT a_depthFormat, std::uint8_t a_writeMask, bool a_frontCCW, bool a_lines);

		/** @brief A second target, for first-person motion vectors, is written unblended, since those members are opaque. */
		static org::services::PipelinePayload BuildForward(rhi::Device a_device, rhi::PipelineLayoutHandle a_zLayout, const ShaderPrograms::ForwardProgram* a_program,
			ForwardTargets a_targets, rhi::CullMode a_cull, bool a_frontCCW, bool a_lines);

		/** @brief Whether a forward key's draws write the TAA mask, as the engine's do. Effect's second output holds motion vectors, not the mask. */
		static bool WritesTaaMask(std::uint32_t a_rasterFlags, const SpirvReflection& a_pixel)
		{
			return !(a_rasterFlags & kRasterEffect) && !RasterBlockOutHost(a_rasterFlags) && ((a_pixel.outputLocations >> 1) & 1u);
		}
		/** @brief A forward or decal key's pipelines. An attachment the pixel stage does not output keeps its contents. */
		static org::services::PipelinePayload BuildForwardOrDecal(const ProgramFamilySlot& a_slot, std::string_view a_keyName, rhi::Device a_device,
			rhi::PipelineLayoutHandle a_layout, rhi::PipelineLayoutHandle a_zLayout, PipelineKey a_key, const ShaderPrograms::Program* a_program, TargetFormats a_targets,
			EngineState a_state, bool a_frontCCW);
		/** @brief a_key's Z-prepass pipelines, shared with every live build of the same key. Throws on failure. */
		static std::shared_ptr<const ZPipelines> ZPipelinesOf(rhi::Device a_device, const ZPipelineKey& a_key, const PipelineDesc& a_depth, const StageBinary& a_stage,
			DXGI_FORMAT a_depthFormat, const std::string& a_name);
		/** @brief The pipelines of a key drawn as foliage IDs. Throws on failure. */
		static void BuildFoliage(rhi::Device a_device, const ShaderPrograms::Program& a_program, const PipelineDesc& a_depth, const std::string& a_keyName, Built& a_built);
		/** @brief a_colour in the Z-prepass layout with the pulled stages, for plain draws. Throws on failure. */
		static void BuildPulledColour(rhi::Device a_device, rhi::PipelineLayoutHandle a_zLayout, std::span<const std::byte> a_vertex, std::span<const std::byte> a_pixel,
			const PipelineDesc& a_colour, std::string_view a_name, Built& a_built, rhi::PipelinePtr Built::* a_into = &Built::pulledColour);

		static org::services::PipelinePayload Build(rhi::Device a_device, rhi::PipelineLayoutHandle a_layout, rhi::PipelineLayoutHandle a_zLayout, PipelineKey a_key,
			const ShaderPrograms::Program* a_program, TargetFormats a_targets, EngineState a_state, bool a_frontCCW);

		/** @brief Every program a DeferredRanges key draws with, its own first. A reload builds all of them again. */
		struct DeferredPrograms
		{
			std::vector<std::shared_ptr<const ShaderPrograms::Program>> programs;
			// The oldest program's sources generation.
			std::uint64_t fingerprint = 0, sourcesGeneration = 0;
		};
		static std::shared_ptr<const DeferredPrograms> JoinDeferredPrograms(std::vector<std::shared_ptr<const ShaderPrograms::Program>> a_programs);
		/** @brief a_done gets all the programs, or the first error, on the thread that finished the last one. */
		static void RebuildDeferredPrograms(Api::ProgramFamily a_family, const std::vector<PipelineKey>& a_keys, const RE::BSShader& a_shader,
			ShaderPrograms::Rebuilt<DeferredPrograms> a_done);
		struct DeferredRangeBuild
		{
			bool drawn = false;
			// Places in DeferredPrograms, 0 for the key's own.
			std::uint32_t program = 0;
			std::uint32_t alternate = 0;  // 0 without one
			DeferredEngineState state;
			DeferredTargets targets;
			bool twoSided = true;
		};
		/** @brief A pipeline per range the key draws in, and one per alternate program. Throws when one cannot be built, so the key draws nothing. */
		static org::services::PipelinePayload BuildDeferred(const ProgramFamilySlot& a_slot, std::string_view a_keyName, rhi::Device a_device,
			rhi::PipelineLayoutHandle a_zLayout, PipelineKey a_key, const DeferredPrograms& a_programs,
			const std::array<DeferredRangeBuild, Api::kDeferredRanges>& a_ranges, DXGI_FORMAT a_depthFormat, bool a_frontCCW);

		/** @brief Depth only, LESS with writes. Two-sided casters are not culled, as in the engine's Utility pass. */
		static org::services::PipelinePayload BuildShadow(rhi::Device a_device, rhi::PipelineLayoutHandle a_layout, ShadowPipelineKey a_key,
			const ShaderPrograms::ShadowProgram* a_program, ShadowRasterState a_state);
	};
}
