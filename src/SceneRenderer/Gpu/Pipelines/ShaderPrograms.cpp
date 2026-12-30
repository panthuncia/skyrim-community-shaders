#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/ShaderDebugInfo.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelinesRhi.h"
#include "SceneRenderer/Gpu/Pipelines/DxilStages.h"
#include "SceneRenderer/Gpu/Pipelines/FoliageVisibility.h"
#include "SceneRenderer/Gpu/Pipelines/PipelineCensus.h"
#include "SceneRenderer/Gpu/Pipelines/PulledSource.h"
#include "SceneRenderer/Gpu/Pipelines/SpirvReflection.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Render/Shadow/ShadowTechniques.h"
#include "Utils/Zones.h"

#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/ShaderTarget.h"
#include "SceneRenderer/Extensions/DrawFamilies.h"
#include "SceneRenderer/Extensions/Materials.h"
#include "SceneRenderer/Gpu/BuildExecutor.h"
#include "SceneRenderer/Render/Dropped.h"
#include "SceneRenderer/Shading/ConstantEvaluator.h"
#include "ShaderCache.h"
#include "ShaderTools/StartupStages.h"
#include "Utils/HeldBytes.h"
#include "Utils/SharedShaderStore.h"
#include "Utils/Switches.h"
#include <ORGModuleServices/PipelineRegistry.h>

#include "TextureStreaming/Streamer.h"
#include <ORGModuleServices/ShaderCompiler.h>

namespace SceneRenderer
{
	namespace
	{
		constexpr const char* kSourcePath = "Data/Shaders/Lighting.hlsl";
		constexpr const char* kUtilitySourcePath = "Data/Shaders/Utility.hlsl";
		constexpr const char* kShaderDirectory = RenderGraphRuntime::kShaderDirectory;

		enum class SourceKind : std::uint8_t
		{
			Lighting,
			Utility,
			DrawFamily,
			ProgramFamily
		};

		std::wstring Widen(const std::string& a_value)
		{
			return std::wstring(a_value.begin(), a_value.end());
		}

		// Developer mode on a dev build, or CS_DCLF_SHADER_DEBUG=1. Still optimized: unoptimized code reads per-frame constant buffers the
		// epochs do not supply, so DCLF would draw nothing.
		bool ShaderDebug()
		{
			return ::RenderGraph::ShaderDebugInfo();
		}

	}

	namespace
	{
		/** @brief A stage's kind and descriptor, then the runtime descriptors it takes as literals. */
		struct StageKey
		{
			std::uint64_t base = 0;
			std::uint64_t runtime = 0;  // the vertex literal's word high, the pixel literal's low

			bool operator==(const StageKey&) const = default;
		};
		using StageKeyHash = BytesHash<StageKey>;

		Util::HeldBytes& StageBinaryBytes()
		{
			static Util::HeldBytes held("compiled shader stages the store could not save");
			return held;
		}

		/** @brief Mixes a stage binary's hash into a program's fingerprint. */
		std::uint64_t MixBinary(std::uint64_t a_seed, std::uint64_t a_hash) { return ankerl::unordered_dense::detail::wyhash::mix(a_seed ^ a_hash, 0x9E3779B97F4A7C15ull); }
	}

	/** @brief A compiled stage, shared by the stage cache and the programs. Its bytes are read from the shader store, or kept here if the store has none. */
	class StageModule
	{
	public:
		/** @brief a_artifact has a binary. */
		explicit StageModule(const org::services::ShaderArtifact& a_artifact) :
			size(a_artifact.binary.size()), hash(ankerl::unordered_dense::detail::wyhash::hash(a_artifact.binary.data(), a_artifact.binary.size())), saved(a_artifact.saved)
		{
			if (!saved) {
				kept = std::make_shared<const std::vector<std::byte>>(a_artifact.binary);
				StageBinaryBytes().Add(size);
			}
		}
		~StageModule()
		{
			if (kept)
				StageBinaryBytes().Remove(size);
		}
		StageModule(const StageModule&) = delete;
		StageModule& operator=(const StageModule&) = delete;

		/** @brief The bytes, shared with the other builds that use them now. Reads a file. Throws when it can't. */
		std::shared_ptr<const std::vector<std::byte>> Load() const
		{
			if (kept)
				return kept;
			DCLF_ZONE("CS.DCLF.Shaders.LoadStage");
			// Build workers only. One that finds the stage being read waits for it.
			const std::lock_guard lock(mutex);
			if (auto held = loaded.lock())
				return held;
			auto bytes = std::make_shared<std::vector<std::byte>>();
			if (!saved.Read(*bytes))
				throw std::runtime_error("a compiled stage could not be read back from the shader store");
			loaded = bytes;
			return bytes;
		}

		/** @brief Kept for the session, since a stage serves many pipelines and reading a DXIL module takes about a millisecond. a_copy gives the bytes. */
		const SpirvReflection& Reflection(const StageBinary& a_copy) const
		{
			std::call_once(reflected, [&] {
				if (!reflection.Parse(a_copy.Bytes()))
					throw std::runtime_error("a compiled stage's declarations can't be read");
			});
			return reflection;
		}
		/** @brief The same for a pixel stage's effect on the depth test. DXC disassembles the whole module for it. */
		bool DefersDepth(const StageBinary& a_copy) const
		{
			std::call_once(depthRead, [&] {
				const auto bytes = a_copy.Bytes();
				if (org::services::IsDxil(bytes)) {
					defersDepth = org::services::DxilFragment(bytes).defersDepth;
				} else {
					const auto facts = org::services::SpirvFragment(bytes);
					defersDepth = !facts.known || facts.discards || facts.writesMemory || facts.exportsDepth || facts.exportsSampleMask;
				}
			});
			return defersDepth;
		}

		const std::size_t size;
		const std::uint64_t hash;

	private:
		org::services::ShaderStoreArtifact saved;
		std::shared_ptr<const std::vector<std::byte>> kept;
		mutable std::mutex mutex;
		mutable std::weak_ptr<const std::vector<std::byte>> loaded;
		mutable std::once_flag reflected, depthRead;
		mutable SpirvReflection reflection;
		mutable bool defersDepth = true;
	};

	std::size_t StageBinary::size() const { return module ? module->size : 0; }

	StageBinary StageBinary::ForBuild() const
	{
		StageBinary copy(module);
		copy.forBuild = true;
		return copy;
	}

	std::span<const std::byte> StageBinary::Bytes() const
	{
		if (!module)
			return {};
		if (!forBuild)
			throw std::logic_error("a stage's bytes were asked of a program that no build made its own");
		if (!bytes)
			bytes = module->Load();
		return *bytes;
	}

	std::uint64_t StageBinary::Hash() const { return module->hash; }
	const SpirvReflection& StageBinary::Reflection() const { return module->Reflection(*this); }
	bool StageBinary::DefersDepth() const { return module->DefersDepth(*this); }

	ShaderProgram ShaderProgram::ForBuild() const
	{
		ShaderProgram copy = *this;
		for (auto& stage : copy.stages)
			stage = stage.ForBuild();
		return copy;
	}

	namespace
	{
		/** @brief How a stage's compile ended. */
		struct CompiledStage
		{
			CompiledStage() = default;
			explicit CompiledStage(const org::services::ShaderArtifact& a_artifact) :
				module(a_artifact ? std::make_shared<const StageModule>(a_artifact) : nullptr), diagnostics(a_artifact.diagnostics), fromCache(a_artifact.fromCache) {}
			/** @brief Whether it compiled. */
			explicit operator bool() const { return module != nullptr; }

			std::shared_ptr<const StageModule> module;
			std::string diagnostics;
			bool fromCache = false;
		};

		/** @brief One stage's compile. */
		class Stage
		{
		public:
			/** @brief Any thread. a_done runs once the compile ended, on the thread that ended it, or here when it has. */
			void Then(std::function<void()> a_done)
			{
				{
					const std::lock_guard lock(mutex);
					if (!done) {
						waiting.push_back(std::move(a_done));
						return;
					}
				}
				a_done();
			}
			/** @brief Once. */
			void Finish(CompiledStage a_result)
			{
				std::vector<std::function<void()>> then;
				{
					const std::lock_guard lock(mutex);
					result = std::move(a_result);
					done = true;
					then.swap(waiting);
				}
				for (const auto& next : then)
					next();
			}

			// Written before the stage is shared.
			StageKey key;
			std::uint32_t vertexAttributes = 0;  // 0 for a pulled one
			std::uint64_t sourcesGeneration = 0;
			CompiledStage result;  // for Then's callbacks and what they lead to

		private:
			std::mutex mutex;
			bool done = false;
			std::vector<std::function<void()>> waiting;
		};
		using StagePtr = std::shared_ptr<Stage>;

		struct ProgramStage
		{
			StageRole role;
			StagePtr stage;
		};
		const StagePtr& StageOf(const StagePtr& a_stage) { return a_stage; }
		const StagePtr& StageOf(const ProgramStage& a_stage) { return a_stage.stage; }

		/** @brief a_done runs once every stage's compile ended, on the thread that ended the last, or here. */
		template <class Stages>
		void WhenAllDone(const Stages& a_stages, std::function<void()> a_done)
		{
			struct Join
			{
				std::atomic<std::size_t> remaining;
				std::function<void()> done;
			};
			const auto join = std::make_shared<Join>(a_stages.size(), std::move(a_done));
			for (const auto& stage : a_stages)
				StageOf(stage)->Then([join] {
					if (join->remaining.fetch_sub(1, std::memory_order_acq_rel) == 1)
						join->done();
				});
		}

		struct FinishedProgram
		{
			ProgramId key;
			std::uint64_t generation = 0;  // the entries' (FollowSources)
		};

		/** @brief The programs whose stages are done. Pushed from any thread, drained by the pipeline lane. */
		RenderGraph::Frame::EventQueue<FinishedProgram>& FinishedPrograms()
		{
			// Never destroyed: a compile may complete while the process tears down.
			static auto* queue = new RenderGraph::Frame::EventQueue<FinishedProgram>;
			return *queue;
		}
	}

	template <class P, std::size_t N>
	struct ShaderPrograms::ProgramEntry
	{
		using Made = P;
		std::array<StagePtr, N> stages;
		std::shared_ptr<const P> program;  // shared with the builds made from it
		bool failed = false;
		std::string error;  // a failed stage's name and messages. Empty without a compiler
	};

	/** @brief A program and what makes it. The pipeline lane's. */
	struct ShaderPrograms::LaneProgram
	{
		std::vector<ProgramStage> stages;
		std::shared_ptr<const ShaderProgram> program;  // shared with the builds made from it
		bool failed = false;
		std::string error;  // a failed stage's name and messages. Empty without a compiler
	};

	ShaderPrograms& ShaderPrograms::Get()
	{
		static ShaderPrograms programs;
		return programs;
	}

	bool ShaderPrograms::Enabled() const
	{
		return RenderGraphRuntime::Get().ShaderCompiler() != nullptr;
	}

	std::uint64_t ShaderPrograms::CurrentSourcesGeneration()
	{
		const auto* registry = RenderGraphRuntime::PipelineRegistry();
		return registry ? registry->SourcesGeneration() : 0;
	}

	namespace
	{
		std::vector<std::byte> ReadShaderFile(const std::filesystem::path& a_path)
		{
			std::ifstream file(a_path, std::ios::binary);
			const std::vector<char> chars((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
			std::vector<std::byte> bytes(chars.size());
			if (!chars.empty())
				std::memcpy(bytes.data(), chars.data(), chars.size());
			return bytes;
		}

		static_assert(PulledSource::kEngineTextures == kPixelTextureSlots && PulledSource::kFeatureTextures == Extensions::kFeatureTextureSlots);
		PulledSource::Options PulledOptions(const std::unordered_set<std::string>& a_eager)
		{
			PulledSource::Options options;
			for (std::uint32_t r = 0; r < options.materialTexture.size(); ++r)
				options.materialTexture[r] = (r < PulledSource::kEngineTextures && r != kShadowMaskSlot) || Extensions::FeatureTextureSlotOf(r) >= 0;
			options.shadowMaskSlot = kShadowMaskSlot;
			options.eager = &a_eager;
			return options;
		}

		/**
		 * @brief Reads a_path into a_source, and its pulled form into a_pulled. DCLF ships these files and can't draw without them, so a first read
		 * that fails ends the game. On a reload both keep what they hold.
		 */
		void ReadSource(std::string_view a_path, bool a_first, std::vector<std::byte>& a_source, std::vector<std::byte>* a_pulled = nullptr,
			const PulledSource::Options& a_options = {})
		{
			const auto failed = [&](const std::string& a_why) {
				if (a_first)
					::RenderGraph::Fatal("DCLF shaders", a_why);
				logger::error("[DCLF] shader reload: {}. The version before the edit stays in use", a_why);
			};
			auto source = ReadShaderFile(a_path);
			if (source.empty())
				return failed(fmt::format("{} is missing or empty", a_path));
			if (a_pulled) {
				const auto result = PulledSource::Rewrite(std::string_view(reinterpret_cast<const char*>(source.data()), source.size()), a_options);
				if (!result.error.empty())
					return failed(fmt::format("{} can't be rewritten to read its rows: {}", a_path, result.error));
				logger::info("[DCLF] Pulled source of {}: {} texture, {} sampler and {} block member declarations read from the draw's rows ({} where used)",
					a_path, result.textures, result.samplers, result.members, result.lazy);
				a_pulled->resize(result.source.size());
				std::memcpy(a_pulled->data(), result.source.data(), result.source.size());
			}
			a_source = std::move(source);
		}
	}

	/** @brief The shader files of one sources generation, without includes, which the compiler records per stage. Immutable. */
	struct ShaderPrograms::Sources
	{
		/** @brief a_previous is null for the first. */
		Sources(std::uint64_t a_generation, const Sources* a_previous);

		std::uint64_t generation = 0;
		std::vector<std::byte> source;
		std::vector<std::byte> pulledSource;
		std::vector<std::byte> utilitySource;
		std::array<std::vector<std::byte>, kDrawFamilyLanes> drawFamilySources;
		std::array<std::vector<std::byte>, Extensions::kProgramFamilies> familySources, familyPulledSources;

		struct Resolved
		{
			std::span<const std::byte> source;
			const char* name = nullptr;
			SourceKind kind = SourceKind::Lighting;
			bool pulled = false;
		};
		Resolved Resolve(const RE::BSShader& a_shader, const ShaderStageSpec& a_stage) const;
		/** @brief A new stage of these files and its compile. */
		std::pair<StagePtr, org::services::ShaderCompileRequest> MakeStage(const RE::BSShader& a_shader, const ShaderStageSpec& a_spec) const;
	};

	ShaderPrograms::Sources::Sources(std::uint64_t a_generation, const Sources* a_previous)
	{
		if (a_previous)
			*this = *a_previous;
		generation = a_generation;
		const bool first = !a_previous;
		const auto& dependencies = RenderGraphRuntime::ShaderSourceFiles();
		const auto eager = PulledSource::EagerRowNames(dependencies);
		const auto pulledOptions = PulledOptions(eager);
		ReadSource(kSourcePath, first, source, &pulledSource, pulledOptions);
		ReadSource(kUtilitySourcePath, first, utilitySource);
		for (std::size_t f = 0; f < kDrawFamilyLanes; ++f)
			ReadSource(Extensions::DrawFamilies()[f].program.sourcePath, first, drawFamilySources[f]);
		for (std::size_t f = 0; f < Extensions::kProgramFamilies; ++f)
			ReadSource(Extensions::ProgramFamilies()[f].sourcePath, first, familySources[f], &familyPulledSources[f], pulledOptions);
		logger::info("[DCLF] SPIR-V builds of {}: {} shader files seen (sources generation {})", kSourcePath, dependencies.size(), generation);
	}

	namespace
	{
		const char* SourceLogName(SourceKind a_kind, const RE::BSShader& a_shader)
		{
			const auto type = static_cast<std::uint8_t>(a_shader.shaderType.get());
			switch (a_kind) {
			case SourceKind::Lighting:
				return "Lighting";
			case SourceKind::Utility:
				return "Utility";
			case SourceKind::DrawFamily:
				return Extensions::DrawFamilyOf(Extensions::DrawFamilyOfShader(type)).program.name.data();
			case SourceKind::ProgramFamily:
				return Extensions::ProgramFamilyOf(Extensions::FamilyOfShader(type)).name.data();
			}
			return "";
		}

		std::uint64_t StageKeyBitOf(Api::ProgramFamily a_family)
		{
			return a_family == Api::ProgramFamily::Count ? 0ull : ProgramFamilySlotOf(a_family).stageKeyBit;
		}
		std::uint64_t DrawStageKeyBitOf(Api::DrawFamily a_family)
		{
			return a_family == Api::DrawFamily::Count ? 0ull : DrawFamilyLaneSlotOf(a_family).stageKeyBit;
		}

		// Must match DCLFPulledInput in LightingVertexStages.hlsli and Effect.hlsl, and WaterPulledInput in Water.hlsl. Lighting.hlsl defines VC
		// itself under TREE_ANIM or LANDSCAPE. Particle.hlsl's DCLF build reads its vertices from the palette block, so it reads no stream.
		std::uint32_t VertexAttributesOf(std::span<const org::services::ShaderDefine> a_defines, bool a_lighting, RE::BSShader::Type a_type)
		{
			if (a_type == RE::BSShader::Type::Particle)
				return 0;
			constexpr std::uint32_t kPosition = 1u << 0, kTexcoord0 = 1u << 1, kNormal = 1u << 3, kBinormal = 1u << 4, kColor = 1u << 5,
									kSkinning = 1u << 6, kLandData = 1u << 7, kEyeData = 1u << 8;
			auto has = [&](std::wstring_view a_name) { return std::ranges::any_of(a_defines, [&](const org::services::ShaderDefine& a_define) { return a_define.name == a_name; }); };
			std::uint32_t attributes = 0;
			if (a_lighting) {
				attributes = kPosition | kTexcoord0;
				if (!has(L"MODELSPACENORMALS"))
					attributes |= kNormal | kBinormal;
				if (has(L"VC") || has(L"TREE_ANIM") || has(L"LANDSCAPE"))
					attributes |= kColor | (has(L"LANDSCAPE") ? kLandData : 0u);
				if (has(L"SKINNED"))
					attributes |= kSkinning;
				if (has(L"EYE"))
					attributes |= kEyeData;
				return attributes;
			}
			// Quads and strips read no stream.
			if (has(L"PARTICLES") || has(L"STRIP_PARTICLES"))
				return 0;
			if (has(L"WATER")) {
				attributes = kPosition;
				if (has(L"NORMAL_TEXCOORD") && (has(L"SPECULAR") || has(L"UNDERWATER") || has(L"STENCIL") || has(L"SIMPLE")))
					attributes |= kTexcoord0;
				// Water.hlsl reads only the colour's alpha, as the depth.
				if (has(L"VC") && has(L"VERTEX_ALPHA_DEPTH"))
					attributes |= kColor;
				return attributes;
			}
			attributes = kPosition;
			if (has(L"TEXCOORD"))
				attributes |= kTexcoord0;
			if (has(L"NORMALS") || has(L"MOTIONVECTORS_NORMALS"))
				attributes |= kNormal;
			if (has(L"BINORMAL_TANGENT"))
				attributes |= kBinormal;
			if (has(L"VC"))
				attributes |= kColor;
			if (has(L"SKINNED"))
				attributes |= kSkinning;
			return attributes;
		}

		/** @brief Shared by the lane and the registry's rebuilds, so one request means one compiler key. */
		org::services::ShaderCompileRequest MakeStageRequest(std::span<const std::byte> a_source, const RE::BSShader& a_lighting, const ShaderStageSpec& a_stage, bool a_pulled,
			SourceKind a_kind, const char* a_sourceName, std::uint32_t& a_vertexAttributes)
		{
			const bool lighting = a_kind == SourceKind::Lighting, utility = a_kind == SourceKind::Utility, family = a_kind == SourceKind::ProgramFamily;
			const bool a_pixel = a_stage.pixel, a_depthOnly = a_stage.depth;
			const std::uint32_t a_descriptor = a_stage.descriptor;
			a_vertexAttributes = 0;
			org::services::ShaderCompileRequest request{};
			DCLF_ZONE("CS.DCLF.Shaders.RequestStage");
			request.sourceName = a_sourceName;
			request.source = a_source;
			request.entryPoint = L"main";
			// Shader Model 6.8 for SV_StartInstanceLocation (DCLF_START_INSTANCE).
			const bool startInstance = ::RenderGraph::Backend::IsD3D12() && !::RenderGraph::Backend::D3D12InstanceWord();
			const bool compute = a_stage.foliage == FoliageStage::Pose || a_stage.foliage == FoliageStage::Light;
			request.target = std::wstring(compute ? L"cs" : a_pixel ? L"ps" :
																	  L"vs") +
			                 (startInstance ? L"_6_8" : L"_6_6");
			::RenderGraph::ShaderTarget::Apply(request);
			request.warningsAsErrors = false;
			request.debugInfo = ShaderDebug();
			request.languageVersion = L"2018";  // CS's shaders are written for FXC's semantics
			if (a_pixel && !a_depthOnly && lighting) {
				static const auto s_arguments = ::Switches::List("CS_LIGHTING_DXC_ARGS");
				for (const auto& argument : s_arguments)
					request.arguments.push_back(Widen(argument));
			}
			// The stage cache holds each stage and reads its bytes from the store (StageModule).
			request.keepInMemory = false;
			request.includeDirectories = { kShaderDirectory };
			// The window caster bit is CS's own, so the engine's defines come from the technique without it.
			const bool windowCaster = utility && (a_descriptor & kShadowWindowCasterTechnique);
			for (const auto& [name, value] : SIE::GetCompileDefines(a_lighting.shaderType.get(), a_pixel ? SIE::ShaderClass::Pixel : SIE::ShaderClass::Vertex,
					 a_descriptor & (windowCaster ? ~kShadowWindowCasterTechnique : ~0u)))
				request.defines.push_back({ Widen(name), Widen(value) });
			if (windowCaster)
				request.defines.push_back({ L"INTERIOR_WINDOW_CASTER", L"1" });
			const bool colourPixel = a_pixel && !a_depthOnly;
			const auto addDefine = [&](bool a_on, std::wstring a_name, std::wstring a_value = L"1") {
				if (a_on)
					request.defines.push_back({ std::move(a_name), std::move(a_value) });
			};
			addDefine(true, L"DCLF_ORG");
			// Pixel stages too: they read a pulled draw's sequence by its instance (DCLFDrawSequence).
			addDefine(startInstance, L"DCLF_START_INSTANCE");
			// Compiles away everything past the alpha test, and so every per-frame pixel binding.
			addDefine(a_depthOnly, L"DCLF_DEPTH_ONLY");
			addDefine(true, L"DCLF_BINDLESS");
			addDefine(true, L"DCLF_BINDLESS_DRAW");
			// Without Light Limit Fix.
			addDefine(true, L"DCLF_POINT_LIGHT_TABLE_LIGHTS", std::to_wstring(Draws::kPointLightTableLights));
			addDefine(a_pulled, L"DCLF_PULLED");
			addDefine(a_pulled && (lighting || family), L"DCLF_PULLED_ROWS");
			// The runtime descriptors as literals (DCLFObjects.hlsli, DCLFPermutationVertexDescriptor), so the compiler folds the branches.
			addDefine(a_pulled && (a_stage.literals & kLiteralVertex), L"DCLF_RUNTIME_VS_DESCRIPTOR", Widen(fmt::format("0x{:08X}u", a_stage.runtimeVertex)));
			addDefine(a_pulled && (a_stage.literals & kLiteralPixel), L"DCLF_RUNTIME_PS_DESCRIPTOR", Widen(fmt::format("0x{:08X}u", a_stage.runtimePixel)));
			addDefine(a_pulled && a_stage.depthTex, L"DCLF_DEPTH_TEX");
			addDefine(a_pulled && a_stage.depthAlpha, L"DCLF_DEPTH_ALPHA");
			addDefine(a_stage.foliage == FoliageStage::Id, L"DCLF_FOLIAGE_ID");
			addDefine(compute, L"DCLF_FOLIAGE");
			addDefine(a_stage.foliage == FoliageStage::Pose, L"DCLF_FOLIAGE_POSE");
			addDefine(a_stage.foliage == FoliageStage::Light, DxilStages::kFoliageLightDefine);
			addDefine(a_stage.foliage == FoliageStage::Light && FoliageVisibility::Checked(), L"DCLF_FOLIAGE_CHECK");
			addDefine(colourPixel && a_stage.lateDepth, L"DCLF_LATE_DEPTH");
			if (a_pixel && a_stage.pixelView)
				addDefine(true, Widen(std::string(Extensions::ViewEntryOf(Api::ViewSetAt(a_stage.pixelView - 1u)).keys.pixelDefine)));
			// On D3D12 a pulled build also reads the pass's bindings itself, rewritten by DxilStages before it compiles.
			const bool spirv = ::RenderGraph::ShaderTarget::IsSpirv();
			addDefine(a_pulled && !spirv, DxilStages::kFrameDefine);
			addDefine(a_pulled && !spirv && utility, DxilStages::kShadowFrameDefine);
			// The CPU pipeline's draw records also hold the rows' addresses then (IndirectDrawPrefix), and Lighting's colour pixel stage reads the
			// rows its draw binds.
			if (a_pulled && ::RenderGraph::Backend::BoundDrawRows()) {
				addDefine(true, L"DCLF_DRAW_RECORD_STRIDE", std::to_wstring(IndirectDrawStride()));
				addDefine(colourPixel && lighting && !compute, L"DCLF_BOUND_ROWS");
			}
			// D3D12 indexes device refs as uniform, since drivers wrap every non-uniform load in a slow loop. Pushed refs and backing slots are
			// constants, and per-sequence refs come from the draw's sequence, so they are uniform while a wave's lanes are one draw's. Texture and
			// sampler indices don't rely on that and keep NonUniformResourceIndex, and so do the material rows, which are in two buffers.
			//
			// NVIDIA's Effect, Water and Particle pixel stages shade every draw of a wave together (DCLF_UNKEYED_DRAWS), because its D3D12 driver
			// compiles a stage inside the loop over a wave's draws to much slower code. Their refs are then not uniform, so they leave
			// DEVICE_REF_ASSUME_UNIFORM out. Lighting is unkeyed without DCLF_KEYED_DRAWS, on any vendor.
			constexpr std::uint32_t kNvidia = 0x10DE;
			const std::string_view stageFile = std::string_view(a_sourceName).substr(std::string_view(a_sourceName).find_last_of('/') + 1);
			const bool effectStage = stageFile == "Effect.hlsl" || stageFile == "Water.hlsl" || stageFile == "Particle.hlsl";
			const bool unkeyed = colourPixel && a_pulled && effectStage && RenderGraphRuntime::VendorId() == kNvidia;
			addDefine(unkeyed, L"DCLF_UNKEYED_DRAWS");
			addDefine(!spirv && !unkeyed, L"DEVICE_REF_ASSUME_UNIFORM");
			// AMD's and Intel's Vulkan drivers loop over the distinct indices of every non-uniform read. These pixel stages shade one draw of a wave at
			// a time (Lighting.hlsl only with this define), so their refs and texture indices are marked uniform there (DCLF_ROW_INDEX).
			constexpr std::uint32_t kAmd = 0x1002, kIntel = 0x8086;
			const std::uint32_t vulkanVendor = spirv ? RenderGraphRuntime::VendorId() : 0;
			// The foliage's: a group's pixels are of one pipeline row and one material row (FoliageListsCS.hlsl).
			const bool keyed = a_stage.foliage == FoliageStage::Light ||
			                   (colourPixel && a_pulled && (vulkanVendor == kAmd || vulkanVendor == kIntel) && (stageFile == "Lighting.hlsl" || effectStage));
			addDefine(keyed, L"DCLF_KEYED_DRAWS");
			addDefine(keyed && spirv, L"DEVICE_REF_ASSUME_UNIFORM");
			// An AMD vertex wave holds one draw's vertices, and a pulled draw has one instance, which the compiler can't tell. Other vendors may mix draws.
			addDefine(!a_pixel && a_pulled && vulkanVendor == kAmd, L"DCLF_VERTEX_WAVE_ONE_DRAW");
			// For the CPU pipeline's pushed draws, which take their buffers from the push data. No pipeline has input assembly.
			if (!a_pixel && !a_pulled && (lighting || family)) {
				addDefine(true, L"DCLF_PULLED_VERTICES");
				a_vertexAttributes = VertexAttributesOf(request.defines, lighting, a_lighting.shaderType.get());
			}
			// A define, so a run without streaming keeps its shaders and pipelines.
			addDefine(colourPixel && (lighting || std::string_view(a_sourceName).ends_with("/RunGrass.hlsl")) && TextureStreaming::Enabled(), L"DCLF_TEX_FEEDBACK");
			// To reproduce builds with the DXC command line.
			static std::atomic<std::uint32_t> logged = 0;
			if (logged.fetch_add(1) < 4) {
				std::string text;
				for (const auto& define : request.defines)
					text += fmt::format(" -D {}{}{}", Util::WStringToString(define.name), define.value.empty() ? "" : "=", Util::WStringToString(define.value));
				logger::info("[DCLF] {} build of {} {}{} {:08X} defines:{}", ::RenderGraph::ShaderTarget::FormatName(), SourceLogName(a_kind, a_lighting), a_pixel ? (a_depthOnly ? "PS (depth)" : "PS") : "VS",
					a_pulled ? " (pulled)" : "", a_descriptor, text);
			}
			const auto shift = [&](const wchar_t* a_flag, std::uint32_t a_value) {
				request.arguments.insert(request.arguments.end(), { a_flag, std::to_wstring(a_value), L"0" });
			};
			// On D3D12 a stage keeps its HLSL registers.
			if (spirv) {
				shift(L"-fvk-b-shift", kBindingShiftB);
				shift(L"-fvk-t-shift", kBindingShiftT);
				shift(L"-fvk-s-shift", kBindingShiftS);
				shift(L"-fvk-u-shift", kBindingShiftU);
			}
			return request;
		}

		void CompileStage(org::services::ShaderCompiler& a_compiler, org::services::ShaderCompileRequest a_request, org::services::ShaderCompiler::CompletionCallback a_done)
		{
			// For the capture's stages.csv.
			{
				PipelineCensus::StageNote note{ a_request.sourceName, Util::WStringToString(a_request.target), {} };
				for (const auto& define : a_request.defines)
					note.defines += fmt::format("{}-D {}{}{}", note.defines.empty() ? "" : " ", Util::WStringToString(define.name), define.value.empty() ? "" : "=",
						Util::WStringToString(define.value));
				a_done = [done = std::move(a_done), note = std::move(note)](const org::services::ShaderArtifact& a_artifact) {
					if (a_artifact)
						PipelineCensus::Census().NoteStage(a_artifact.binary, note);
					done(a_artifact);
				};
			}
			if (DxilStages::NeedsFrameSource(a_request))
				DxilStages::AddFrameTransform(a_request);
			(void)a_compiler.CompileAsync(std::move(a_request), std::move(a_done));
		}

		std::atomic<std::uint32_t> stagesRequested{ 0 }, stagesFinished{ 0 };

		// StageKeyOf's first word: the descriptor, then these fields and the families' bits (ProgramFamilySlots.h, DrawFamilyLaneSlots.h).
		constexpr std::uint32_t kStagePixelBit = 32, kStageDepthBit = 33, kStageUtilityBit = 34, kStagePulledBit = 35, kStageLiteralsShift = 40, kStageDepthTexBit = 48,
								kStageDepthAlphaBit = 49, kStageLateDepthBit = 50, kStagePixelViewShift = 51, kStageFoliageShift = 57;

		/** @brief For messages. */
		std::string StageName(const StageKey& a_key)
		{
			const auto has = [&](std::uint32_t a_bit) { return ((a_key.base >> a_bit) & 1) != 0; };
			std::string_view shader = has(kStageUtilityBit) ? "Utility" : "Lighting";
			for (const auto& slot : kProgramFamilySlots)
				if (a_key.base & slot.stageKeyBit)
					shader = Extensions::ProgramFamilyOf(slot.family).name;
			for (const auto& slot : kDrawFamilyLaneSlots)
				if (a_key.base & slot.stageKeyBit)
					shader = Extensions::DrawFamilyOf(slot.family).program.name;
			static constexpr const char* kFoliage[] = { "", " foliage IDs", " foliage pose", " foliage lighting" };
			return fmt::format("{} {} {:08X}{}{}{}{}", shader, has(kStagePixelBit) ? "PS" : "VS", static_cast<std::uint32_t>(a_key.base), has(kStageDepthBit) ? " depth" : "",
				has(kStageDepthTexBit) ? " depth texture" : "", has(kStagePulledBit) ? " pulled" : "", kFoliage[(a_key.base >> kStageFoliageShift) & 3]);
		}

		/** @brief a_stage failed. */
		std::string StageError(const Stage& a_stage)
		{
			return fmt::format("the build of {} failed:\n{}", StageName(a_stage.key), a_stage.result.diagnostics.substr(0, 1500));
		}

		void CompileInto(org::services::ShaderCompiler& a_compiler, const StagePtr& a_stage, org::services::ShaderCompileRequest a_request)
		{
			// The future is not kept, and with it the binary goes. The stage holds what is needed to read it again.
			CompileStage(a_compiler, std::move(a_request), [a_stage](const org::services::ShaderArtifact& a_artifact) { a_stage->Finish(CompiledStage(a_artifact)); });
		}

		// Up to a view set's index plus one.
		constexpr std::uint64_t kStagePixelViewMask = std::bit_ceil(std::uint64_t{ Api::kMaxViewSets } + 1) - 1;

		/** @brief Two stages whose fields shared a bit would take each other's shader. */
		constexpr bool StageKeyFieldsApart()
		{
			std::uint64_t taken = 0xFFFFFFFFull;
			bool apart = true;
			const auto take = [&](std::uint64_t a_bits) {
				apart = apart && a_bits && !(taken & a_bits);
				taken |= a_bits;
			};
			for (const std::uint32_t bit : { kStagePixelBit, kStageDepthBit, kStageUtilityBit, kStagePulledBit, kStageDepthTexBit, kStageDepthAlphaBit, kStageLateDepthBit })
				take(1ull << bit);
			take(std::uint64_t{ kLiteralBoth } << kStageLiteralsShift);
			take(kStagePixelViewMask << kStagePixelViewShift);
			take(std::uint64_t{ 3 } << kStageFoliageShift);
			for (const auto& slot : kProgramFamilySlots)
				take(slot.stageKeyBit);
			for (const auto& slot : kDrawFamilyLaneSlots)
				take(slot.stageKeyBit);
			return apart;
		}
		static_assert(StageKeyFieldsApart(), "two fields of a stage key share a bit");

		/** @brief Only a pulled build takes literals. */
		StageKey StageKeyOf(const RE::BSShader& a_shader, const ShaderStageSpec& a_stage, bool& a_pulled)
		{
			const bool utility = a_shader.shaderType.get() == RE::BSShader::Type::Utility;
			const auto drawFamily = Extensions::DrawFamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get()));
			const auto family = Extensions::FamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get()));
			a_pulled = family != Api::ProgramFamily::Count ? a_stage.pulled :
			                                                 (a_stage.pulled || utility || (drawFamily != Api::DrawFamily::Count && DrawFamilyLaneSlotOf(drawFamily).pulled));
			const std::uint8_t literals = a_pulled ? a_stage.literals : std::uint8_t(0);
			const std::uint64_t runtime = ((literals & kLiteralVertex) ? std::uint64_t(a_stage.runtimeVertex) << 32 : 0ull) |
			                              ((literals & kLiteralPixel) ? a_stage.runtimePixel : 0u);
			return { a_stage.descriptor | (std::uint64_t(a_stage.pixel) << kStagePixelBit) | (std::uint64_t(a_stage.depth) << kStageDepthBit) |
						 (std::uint64_t(utility) << kStageUtilityBit) | (std::uint64_t(a_pulled) << kStagePulledBit) | DrawStageKeyBitOf(drawFamily) | StageKeyBitOf(family) |
						 (std::uint64_t(literals) << kStageLiteralsShift) | (std::uint64_t(a_pulled && a_stage.depthTex) << kStageDepthTexBit) |
						 (std::uint64_t(a_pulled && a_stage.depthAlpha) << kStageDepthAlphaBit) |
						 (std::uint64_t(a_stage.pixel && !a_stage.depth && a_stage.lateDepth) << kStageLateDepthBit) |
						 (std::uint64_t(a_stage.pixel ? a_stage.pixelView : 0u) << kStagePixelViewShift) | (std::uint64_t(a_stage.foliage) << kStageFoliageShift),
				runtime };
		}

		// The stage lists, shared by the lane's requests and the registry's rebuilds, so both make the same requests and fingerprints. Pulled pixel
		// stages take both runtime descriptors as literals, and a family's pulled vertex stage the vertex one, which Water's reads.
		std::array<ShaderStageSpec, 6> FamilyStages(const ProgramDescriptors& a_key)
		{
			// In Program's order. The depth slots repeat the pixel stages: a stage listed twice is waited for twice, harmlessly.
			const std::uint32_t v = a_key.vertex, p = a_key.pixel, rv = a_key.runtimeVertex, rp = a_key.runtimePixel;
			const ShaderStageSpec pulledPixel{ true, p, false, true, kLiteralBoth, rv, rp };
			return { ShaderStageSpec{ false, v }, ShaderStageSpec{ true, p }, ShaderStageSpec{ true, p }, ShaderStageSpec{ false, v, false, true, kLiteralVertex, rv, rp },
				pulledPixel, pulledPixel };
		}
		std::array<ShaderStageSpec, 6> DrawFamilyStages(Api::DrawFamily a_family)
		{
			// With one colour program the second pair repeats the first, and KeepColourPrograms empties it.
			const auto& program = Extensions::DrawFamilyOf(a_family).program;
			const auto& descriptors = program.descriptors;
			const std::uint32_t colour2 = program.colours == 2 ? descriptors.colour2 : descriptors.colour;
			return { ShaderStageSpec{ false, descriptors.colour }, ShaderStageSpec{ true, descriptors.colour }, ShaderStageSpec{ false, descriptors.depth },
				ShaderStageSpec{ true, descriptors.depth }, ShaderStageSpec{ false, colour2 }, ShaderStageSpec{ true, colour2 } };
		}
		void KeepColourPrograms(Api::DrawFamily a_family, ShaderPrograms::DrawProgram& a_program)
		{
			if (Extensions::DrawFamilyOf(a_family).program.colours == 2)
				return;
			a_program.vertex2 = {};
			a_program.pixel2 = {};
		}

		struct RoleStage
		{
			StageRole role;
			ShaderStageSpec spec;
		};

		/** @brief The stages of a program. The lane and the reload both take them from here, so they make the same requests and fingerprints. */
		std::vector<RoleStage> StagesOf(const ProgramId& a_id)
		{
			const auto& descriptors = a_id.descriptors;
			const std::uint32_t v = descriptors.vertex, p = descriptors.pixel, rv = descriptors.runtimeVertex, rp = descriptors.runtimePixel;
			switch (a_id.kind) {
			case ProgramKind::Shadow:
				return { { StageRole::Vertex, { false, v } }, { StageRole::Pixel, { true, p } } };
			case ProgramKind::Forward:
				// The Z-prepass's vertex stage and the colour pixel stage. A forward pipeline writes depth (BuildForward), so a pixel stage that can
				// discard keeps the late depth test.
				return { { StageRole::Vertex, { false, v, false, true } },
					{ StageRole::Pixel, { true, p, false, true, kLiteralBoth, rv, rp, false, ShaderPrograms::LightingPixelDiscards(p), false,
											static_cast<std::uint8_t>(descriptors.pixelView) } } };
			case ProgramKind::DrawFamilyForward:
				{
					// Writes depth (BuildForward), so the pixel stage keeps the late depth test.
					const std::uint32_t forward = Extensions::DrawFamilyOf(static_cast<Api::DrawFamily>(a_id.family)).program.descriptors.forward;
					return { { StageRole::Vertex, { false, forward } }, { StageRole::Pixel, { true, forward, false, false, 0, 0, 0, false, true } } };
				}
			}
			return {};
		}
	}

	namespace
	{
		/** @brief A program without foliage stages has its first stage repeated in their places. */
		void KeepFoliageStages(ShaderPrograms::Program& a_program, bool a_has)
		{
			if (!a_has)
				a_program.foliageIdVertex = a_program.foliageIdPixel = a_program.foliagePose = a_program.foliageLight = {};
		}
	}

	namespace
	{
		std::array<ShaderStageSpec, ShaderPrograms::kLightingStages> LightingStages(const ProgramDescriptors& a_key)
		{
			// Lighting.hlsl's vertex stage reads neither runtime descriptor, so its pulled builds take no literals and are shared between keys. The
			// pulled depth pixel stage reads its texture indices from the pulled depth texture vertex stage.
			const std::uint32_t v = a_key.vertex, p = a_key.pixel, rv = a_key.runtimeVertex, rp = a_key.runtimePixel;
			const bool late = a_key.lateDepth != 0, alpha = ShaderPrograms::LightingDepthAlpha(p);
			// vertex, pixel, depth pixel, pulled vertex, pulled depth pixel, pulled pixel, pulled depth vertex, pulled depth texture vertex
			std::array<ShaderStageSpec, ShaderPrograms::kLightingStages> list{ ShaderStageSpec{ false, v }, ShaderStageSpec{ true, p, false, false, 0, 0, 0, false, late }, ShaderStageSpec{ true, p, true },
				ShaderStageSpec{ false, v, false, true }, ShaderStageSpec{ true, p, true, true, kLiteralBoth, rv, rp, true, false, alpha },
				ShaderStageSpec{ true, p, false, true, kLiteralBoth, rv, rp, false, late }, ShaderStageSpec{ false, v, true, true },
				ShaderStageSpec{ false, v, false, true, 0, 0, 0, true, false, alpha }, ShaderStageSpec{ false, v }, ShaderStageSpec{ false, v }, ShaderStageSpec{ false, v },
				ShaderStageSpec{ false, v } };
			if (FoliageVisibility::ProgramHasStages(p, rv)) {
				list[8] = list[7];
				list[9] = list[4];
				list[8].foliage = list[9].foliage = FoliageStage::Id;
				list[10] = list[3];
				list[10].foliage = FoliageStage::Pose;
				// A compute stage tests no depth of its own.
				list[11] = ShaderStageSpec{ true, p, false, true, kLiteralBoth, rv, rp };
				list[11].foliage = FoliageStage::Light;
			}
			return list;
		}
	}

	ProgramId ProgramId::Of(const PipelineKey& a_key)
	{
		const auto family = KeyFamily(a_key.rasterFlags);
		const bool member = family != Api::ProgramFamily::Count;
		return { member ? ProgramKind::Family : ProgramKind::Lighting, member ? static_cast<std::uint32_t>(family) : 0u,
			{ a_key.vertexDescriptor, a_key.pixelDescriptor, a_key.runtimeVertex, a_key.runtimePixel, !member && ShaderPrograms::LateDepthOf(a_key) ? 1u : 0u } };
	}

	std::string ShaderPrograms::SourcePathOf(const RE::BSShader& a_shader)
	{
		if (a_shader.shaderType.get() == RE::BSShader::Type::Utility)
			return kUtilitySourcePath;
		if (const auto drawFamily = Extensions::DrawFamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get())); drawFamily != Api::DrawFamily::Count)
			return std::string(Extensions::DrawFamilyOf(drawFamily).program.sourcePath);
		if (const auto family = Extensions::FamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get())); family != Api::ProgramFamily::Count)
			return std::string(Extensions::ProgramFamilyOf(family).sourcePath);
		return kSourcePath;
	}

	ShaderPrograms::Sources::Resolved ShaderPrograms::Sources::Resolve(const RE::BSShader& a_shader, const ShaderStageSpec& a_stage) const
	{
		const bool utility = a_shader.shaderType.get() == RE::BSShader::Type::Utility;
		const auto drawFamily = Extensions::DrawFamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get()));
		const auto family = Extensions::FamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get()));
		Resolved out{ source, kSourcePath, SourceKind::Lighting };
		(void)StageKeyOf(a_shader, a_stage, out.pulled);
		if (utility)
			out = { utilitySource, kUtilitySourcePath, SourceKind::Utility, out.pulled };
		else if (drawFamily != Api::DrawFamily::Count)
			out = { drawFamilySources[static_cast<std::size_t>(drawFamily)], Extensions::DrawFamilyOf(drawFamily).program.sourcePath.data(), SourceKind::DrawFamily, out.pulled };
		else if (family != Api::ProgramFamily::Count)
			out = { (out.pulled ? familyPulledSources : familySources)[static_cast<std::size_t>(family)], Extensions::ProgramFamilyOf(family).sourcePath.data(),
				SourceKind::ProgramFamily, out.pulled };
		else if (out.pulled)
			out.source = pulledSource;
		return out;
	}

	std::pair<StagePtr, org::services::ShaderCompileRequest> ShaderPrograms::Sources::MakeStage(const RE::BSShader& a_shader, const ShaderStageSpec& a_spec) const
	{
		const auto resolved = Resolve(a_shader, a_spec);
		auto stage = std::make_shared<Stage>();
		bool pulled = false;
		stage->key = StageKeyOf(a_shader, a_spec, pulled);
		stage->sourcesGeneration = generation;
		auto request = MakeStageRequest(resolved.source, a_shader, a_spec, resolved.pulled, resolved.kind, resolved.name, stage->vertexAttributes);
		return { std::move(stage), std::move(request) };
	}

	struct ShaderPrograms::StageCache
	{
		std::mutex mutex;
		std::mutex requestMutex;
		ankerl::unordered_dense::map<StageKey, StagePtr, StageKeyHash> stages;
		// The compiler pointed at DCLF's build executor. A runtime restart replaces it.
		org::services::ShaderCompiler* configured = nullptr;

		// a_startup: StartupStages counts it if this call makes the request. Null without a compiler. Stages belong to one sources generation.
		StagePtr Request(ShaderPrograms& owner, const RE::BSShader& shader, const ShaderStageSpec& spec, bool a_startup = false)
		{
			bool effectivePulled = false;
			const StageKey key = StageKeyOf(shader, spec, effectivePulled);
			const std::uint64_t generation = CurrentSourcesGeneration();
			{
				std::lock_guard lock(mutex);
				if (const auto found = stages.find(key); found != stages.end() && found->second->sourcesGeneration == generation)
					return found->second;
			}
			// Cache hits must not wait behind another permutation's filesystem key construction.
			std::lock_guard requestLock(requestMutex);
			const auto current = owner.SourcesLocked();
			{
				std::lock_guard lock(mutex);
				if (const auto found = stages.find(key); found != stages.end() && found->second->sourcesGeneration == current->generation)
					return found->second;
			}
			auto* compiler = RenderGraphRuntime::Get().ShaderCompiler();
			if (!compiler)
				return {};
			if (configured != compiler) {
				// Every request takes requestMutex, so none is submitted before this.
				compiler->Configure(BuildSubmitter(BuildKind::Stage), BuildSubmitter(BuildKind::Reload));
				configured = compiler;
			}
			auto [stage, request] = current->MakeStage(shader, spec);
			stagesRequested.fetch_add(1, std::memory_order_relaxed);
			if (a_startup)
				StartupStages::Begin();
			// The compile holds the stage while this runs.
			stage->Then([made = stage.get(), a_startup] {
				stagesFinished.fetch_add(1, std::memory_order_release);
				if (!a_startup)
					return;
				static std::atomic<std::uint32_t> logged{ 0 };
				if (!made->result && logged.fetch_add(1, std::memory_order_relaxed) < 8)
					logger::warn("[DCLF] startup: {}", StageError(*made));
				StartupStages::End();
			});
			CompileInto(*compiler, stage, std::move(request));
			{
				std::lock_guard lock(mutex);
				stages.insert_or_assign(key, stage);
			}
			return stage;
		}

		template <std::size_t N>
		std::array<StagePtr, N> RequestAll(ShaderPrograms& owner, const RE::BSShader& shader, const std::array<ShaderStageSpec, N>& a_stages)
		{
			std::array<StagePtr, N> out;
			for (std::size_t i = 0; i < N; ++i)
				out[i] = Request(owner, shader, a_stages[i]);
			return out;
		}

		/** @brief Empty without a compiler. */
		std::vector<ProgramStage> RequestAll(ShaderPrograms& owner, const RE::BSShader& shader, const std::vector<RoleStage>& a_stages)
		{
			std::vector<ProgramStage> out;
			for (const auto& [role, spec] : a_stages) {
				auto stage = Request(owner, shader, spec);
				if (!stage)
					return {};
				out.push_back({ role, std::move(stage) });
			}
			return out;
		}
	};

	ShaderPrograms::ShaderPrograms() : stages(std::make_unique<StageCache>()) {}
	ShaderPrograms::~ShaderPrograms() = default;

	std::shared_ptr<const ShaderPrograms::Sources> ShaderPrograms::SourcesLocked()
	{
		const std::uint64_t generation = CurrentSourcesGeneration();
		if (!sources || sources->generation != generation) {
			sources = std::make_shared<const Sources>(generation, sources.get());
			// Old stages stay with the entries and builds that hold them.
			std::lock_guard lock(stages->mutex);
			stages->stages.clear();
		}
		return sources;
	}

	std::shared_ptr<const ShaderPrograms::Sources> ShaderPrograms::CurrentSources()
	{
		std::lock_guard lock(stages->requestMutex);
		return SourcesLocked();
	}

	namespace
	{
		// As NoteFamilyShader last saw them (FamilyShader).
		std::array<std::atomic<const RE::BSShader*>, Extensions::kProgramFamilies> precompileFamilyShaders{};
		std::atomic<const RE::BSShader*> loadedLightingShader{ nullptr }, loadedUtilityShader{ nullptr };
	}

	const RE::BSShader* ShaderPrograms::FamilyShader(Api::ProgramFamily a_family)
	{
		const auto f = static_cast<std::size_t>(a_family);
		return f < precompileFamilyShaders.size() ? precompileFamilyShaders[f].load(std::memory_order_acquire) : nullptr;
	}

	const RE::BSShader* ShaderPrograms::LoadedLightingShader()
	{
		return loadedLightingShader.load(std::memory_order_acquire);
	}

	bool ShaderPrograms::CanPrepareStages()
	{
		return RenderGraphRuntime::Get().ShaderCompiler() && loadedUtilityShader.load(std::memory_order_acquire);
	}

	void ShaderPrograms::PrepareStages(const ProgramId& a_key, const RE::BSShader& a_shader)
	{
		if (a_key.kind == ProgramKind::Lighting)
			(void)stages->RequestAll(*this, a_shader, LightingStages(a_key.descriptors));
		else
			(void)stages->RequestAll(*this, a_shader, FamilyStages(a_key.descriptors));
	}

	ShaderPrograms::StageCounts ShaderPrograms::CountStages()
	{
		// The finished ones first, so they never pass the requested ones.
		const auto finished = stagesFinished.load(std::memory_order_acquire);
		return { stagesRequested.load(std::memory_order_relaxed), finished };
	}

	void ShaderPrograms::NoteFamilyShader(const RE::BSShader& a_shader)
	{
		if (a_shader.shaderType.get() == RE::BSShader::Type::Lighting)
			loadedLightingShader.store(&a_shader, std::memory_order_release);
		if (a_shader.shaderType.get() == RE::BSShader::Type::Utility)
			loadedUtilityShader.store(&a_shader, std::memory_order_release);
		if (const auto family = Extensions::FamilyOfShader(static_cast<std::uint8_t>(a_shader.shaderType.get())); family != Api::ProgramFamily::Count)
			precompileFamilyShaders[static_cast<std::size_t>(family)].store(&a_shader, std::memory_order_release);
	}

	void ShaderPrograms::QueueStartupStages(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor)
	{
		const auto type = a_shader.shaderType.get();
		const bool lighting = type == RE::BSShader::Type::Lighting, utility = type == RE::BSShader::Type::Utility;
		const auto family = Extensions::FamilyOfShader(static_cast<std::uint8_t>(type));
		if (!lighting && !utility && (family == Api::ProgramFamily::Count || !Extensions::FamilyRules(ProgramFamilySlotOf(family).keyBit).deferredRanges))
			return;
		StartupStages::Queue([this, shader = &a_shader, lighting, utility, a_pixel, a_descriptor] {
			DCLF_ZONE("CS.DCLF.Shaders.StartupStages");
			// A pulled pixel stage, and a family's pulled vertex stage, take their key's runtime descriptors as literals, which are not known here.
			// They compile on demand.
			const auto request = [&](const ShaderStageSpec& a_stage) {
				const auto stage = stages->Request(*this, *shader, a_stage, true);
				// Without these stages of the engine's own the game can't be drawn, and only a shader bug fails them.
				if (stage && (lighting || utility))
					stage->Then([made = stage.get()] {
						if (!made->result)
							RenderGraph::Fatal("DCLF shaders", StageError(*made));
					});
			};
			request({ a_pixel, a_descriptor });
			if (lighting && a_pixel)
				request({ true, a_descriptor, true });
			if (lighting && !a_pixel) {
				request({ false, a_descriptor, false, true });
				request({ false, a_descriptor, true, true });
			}
			// The shadow views' merged pipelines draw with a technique's canonical form.
			if (utility)
				if (const std::uint32_t canonical = CanonicalShadowTechnique(a_descriptor); canonical != a_descriptor)
					request({ a_pixel, canonical });
		});
	}

	void ShaderPrograms::QueueDerivedStages(const RE::BSShader& a_utility)
	{
		StartupStages::Queue([this, utility = &a_utility] {
			DCLF_ZONE("CS.DCLF.Shaders.DerivedStages");
			const auto derived = Draws::EnumerateDerivedUtilityTechniques();
			logger::info("[DCLF] derived Utility stages: {} techniques ({} shadow from {} caster techniques in {} modes, {} occlusion, refraction)", derived.techniques.size(),
				derived.shadow, derived.casterBases, Draws::kFirstOcclusionMode, derived.occlusion);
			// Not required: the set is closed form, so it may hold a technique no caster draws with. What uses it is not drawn.
			for (const std::uint32_t technique : derived.techniques)
				for (const auto& stage : StagesOf(ProgramId::Shadow(technique)))
					(void)stages->Request(*this, *utility, stage.spec, true);
		});
	}

	bool ShaderPrograms::FollowSources()
	{
		const std::uint64_t generation = CurrentSourcesGeneration();
		if (generation == entriesGeneration)
			return false;
		entriesGeneration = generation;
		// Their stages may still compile. UpdateLane ignores the programs of an earlier generation, which then never count as ready or failed.
		std::size_t dropped = 0;
		const auto drop = [&](auto& a_entries) {
			dropped += a_entries.size();
			laneStats.requested.fetch_sub(static_cast<std::uint32_t>(std::ranges::count_if(a_entries, [](const auto& a_entry) { return !a_entry.second->program && !a_entry.second->failed; })),
				std::memory_order_relaxed);
			a_entries.clear();
		};
		drop(entries);
		drop(programs);
		drop(drawFamilyEntries);
		drop(familyEntries);
		logger::info("[DCLF] shader programs: sources generation {}; {} program entries of the files before dropped, made again as they are asked for", generation, dropped);
		return true;
	}

	template <class E, class MakeStages>
	auto ShaderPrograms::FindIn(EntryMap<E>& a_entries, const ProgramId& a_key, const RE::BSShader& a_shader, MakeStages&& a_makeStages, ProgramFailure* a_failed)
	{
		std::shared_ptr<const typename E::Made> program;
		if (a_failed)
			*a_failed = {};
		if (!Enabled())
			return program;
		auto& entry = a_entries[a_key];
		if (!entry) {
			entry = std::make_unique<E>();
			entry->stages = stages->RequestAll(*this, a_shader, a_makeStages());
			laneStats.requested.fetch_add(1, std::memory_order_relaxed);
			if (std::ranges::contains(entry->stages, nullptr)) {
				entry->failed = true;
				laneStats.failed.fetch_add(1, std::memory_order_relaxed);
			} else {
				WhenAllDone(entry->stages, [a_key, generation = entriesGeneration] {
					FinishedPrograms().Push({ a_key, generation });
					WakePipelineLane();
				});
			}
		}
		if (a_failed && entry->failed)
			*a_failed = { true, entry->error };
		program = entry->program;
		return program;
	}

	std::shared_ptr<const ShaderPrograms::Program> ShaderPrograms::Find(const ProgramId& a_key, const RE::BSShader& a_lighting, ProgramFailure* a_failed)
	{
		return FindIn(entries, a_key, a_lighting, [&] { return LightingStages(a_key.descriptors); }, a_failed);
	}

	std::shared_ptr<const ShaderPrograms::Program> ShaderPrograms::FindFamily(const ProgramId& a_key, const RE::BSShader& a_shader, ProgramFailure* a_failed)
	{
		return FindIn(familyEntries, a_key, a_shader, [&] { return FamilyStages(a_key.descriptors); }, a_failed);
	}

	std::shared_ptr<const ShaderProgram> ShaderPrograms::FindProgram(const ProgramId& a_id, const RE::BSShader& a_shader, ProgramFailure* a_failed)
	{
		if (a_failed)
			*a_failed = {};
		if (!Enabled())
			return {};
		auto& made = programs[a_id];
		if (!made) {
			made = std::make_unique<LaneProgram>();
			made->stages = stages->RequestAll(*this, a_shader, StagesOf(a_id));
			laneStats.requested.fetch_add(1, std::memory_order_relaxed);
			if (made->stages.empty()) {
				made->failed = true;
				laneStats.failed.fetch_add(1, std::memory_order_relaxed);
			} else {
				WhenAllDone(made->stages, [a_id, generation = entriesGeneration] {
					FinishedPrograms().Push({ a_id, generation });
					WakePipelineLane();
				});
			}
		}
		if (a_failed && made->failed)
			*a_failed = { true, made->error };
		return made->program;
	}

	std::shared_ptr<const ShaderPrograms::DrawProgram> ShaderPrograms::FindDrawFamily(const ProgramId& a_key, const RE::BSShader& a_shader, ProgramFailure* a_failed)
	{
		return FindIn(drawFamilyEntries, a_key, a_shader, [&] { return DrawFamilyStages(static_cast<Api::DrawFamily>(a_key.family)); }, a_failed);
	}

	namespace
	{
		template <class P>
		struct MadeProgram
		{
			std::shared_ptr<const P> program;  // null when a stage failed
			std::string error;
			std::uint32_t cached = 0;  // stages from the store
		};

		/** @brief a_stages are done. */
		template <class P, std::size_t N>
		MadeProgram<P> MakeProgram(const ProgramId& a_key, const std::array<StagePtr, N>& a_stages)
		{
			MadeProgram<P> made;
			std::uint64_t fingerprint = 0xcbf29ce484222325ull, generation = ~0ull;
			for (const auto& stage : a_stages) {
				if (!stage->result) {
					made.error = StageError(*stage);
					return made;
				}
				fingerprint = MixBinary(fingerprint, stage->result.module->hash);
				generation = std::min(generation, stage->sourcesGeneration);
				made.cached += stage->result.fromCache ? 1u : 0u;
			}
			auto program = [&]<std::size_t... S>(std::index_sequence<S...>) {
				return std::make_shared<P>(P{ StageBinary(a_stages[S]->result.module)... });
			}(std::make_index_sequence<N>{});
			program->fingerprint = fingerprint;
			program->sourcesGeneration = generation;
			if constexpr (std::is_same_v<P, ShaderPrograms::DrawProgram>)
				KeepColourPrograms(static_cast<Api::DrawFamily>(a_key.family), *program);
			// DrawPipelines checks that the key's vertex layout has these attributes.
			if constexpr (std::is_same_v<P, ShaderPrograms::Program>)
				program->vertexAttributes = a_stages[0]->vertexAttributes;
			if constexpr (N == ShaderPrograms::kLightingStages)
				KeepFoliageStages(*program, FoliageVisibility::ProgramHasStages(a_key.descriptors.pixel, a_key.descriptors.runtimeVertex));
			made.program = std::move(program);
			return made;
		}
	}

	namespace
	{
		/** @brief a_stages are done. */
		MadeProgram<ShaderProgram> JoinProgram(std::span<const ProgramStage> a_stages)
		{
			MadeProgram<ShaderProgram> made;
			auto program = std::make_shared<ShaderProgram>();
			program->fingerprint = 0xcbf29ce484222325ull;
			program->sourcesGeneration = ~0ull;
			for (const auto& [role, stage] : a_stages) {
				if (!stage->result) {
					made.error = StageError(*stage);
					return made;
				}
				(*program)[role] = StageBinary(stage->result.module);
				program->fingerprint = MixBinary(program->fingerprint, stage->result.module->hash);
				program->sourcesGeneration = std::min(program->sourcesGeneration, stage->sourcesGeneration);
				made.cached += stage->result.fromCache ? 1u : 0u;
			}
			made.program = std::move(program);
			return made;
		}
	}

	void ShaderPrograms::FinishProgram(LaneProgram& a_program)
	{
		auto made = JoinProgram(a_program.stages);
		if (!made.program) {
			a_program.failed = true;
			a_program.error = std::move(made.error);
			laneStats.failed.fetch_add(1, std::memory_order_relaxed);
			logger::error("[DCLF] {}", a_program.error);
			return;
		}
		a_program.program = std::move(made.program);
		laneStats.ready.fetch_add(1, std::memory_order_relaxed);
		laneStats.fromCache.fetch_add(made.cached, std::memory_order_relaxed);
	}

	template <class E>
	void ShaderPrograms::FinishEntry(E& a_entry, const ProgramId& a_key)
	{
		auto made = MakeProgram<typename E::Made>(a_key, a_entry.stages);
		if (!made.program) {
			a_entry.failed = true;
			a_entry.error = std::move(made.error);
			laneStats.failed.fetch_add(1, std::memory_order_relaxed);
			logger::error("[DCLF] {}", a_entry.error);
			return;
		}
		a_entry.program = std::move(made.program);
		laneStats.ready.fetch_add(1, std::memory_order_relaxed);
		laneStats.fromCache.fetch_add(made.cached, std::memory_order_relaxed);
	}

	void ShaderPrograms::UpdateLane(std::vector<ProgramId>& a_finished)
	{
		FinishedPrograms().Drain([&](FinishedProgram&& a_program) {
			if (a_program.generation != entriesGeneration)
				return;
			const auto& key = a_program.key;
			const auto finish = [&](auto& a_entries) { FinishEntry(*a_entries.find(key)->second, key); };
			switch (key.kind) {
			case ProgramKind::Lighting:
				finish(entries);
				break;
			case ProgramKind::Family:
				finish(familyEntries);
				break;
			case ProgramKind::DrawFamily:
				finish(drawFamilyEntries);
				break;
			default:
				FinishProgram(*programs.find(key)->second);
			}
			a_finished.push_back(key);
		});
	}

	template <class P, std::size_t N>
	void ShaderPrograms::CompileProgram(const ProgramId& a_key, const RE::BSShader& a_shader, const std::array<ShaderStageSpec, N>& a_stages, Rebuilt<P> a_done)
	{
		auto* compiler = RenderGraphRuntime::Get().ShaderCompiler();
		const auto current = CurrentSources();
		if (!compiler)
			return a_done(nullptr, "no runtime shader compiler");
		// Past the stage cache: a reload may be forced, and its compiles can be abandoned.
		std::array<StagePtr, N> made;
		for (std::size_t i = 0; i < N; ++i) {
			auto [stage, request] = current->MakeStage(a_shader, a_stages[i]);
			request.abandoned = a_done.superseded;
			request.background = true;
			made[i] = stage;
			CompileInto(*compiler, stage, std::move(request));
		}
		WhenAllDone(made, [a_key, made, done = std::move(a_done)] {
			auto program = MakeProgram<P>(a_key, made);
			done(std::move(program.program), std::move(program.error));
		});
	}

	void ShaderPrograms::Rebuild(const ProgramId& a_key, const RE::BSShader& a_shader, Rebuilt<Program> a_done)
	{
		if (a_key.kind == ProgramKind::Lighting)
			CompileProgram<Program>(a_key, a_shader, LightingStages(a_key.descriptors), std::move(a_done));
		else
			CompileProgram<Program>(a_key, a_shader, FamilyStages(a_key.descriptors), std::move(a_done));
	}

	void ShaderPrograms::RebuildProgram(const ProgramId& a_id, const RE::BSShader& a_shader, Rebuilt<ShaderProgram> a_done)
	{
		auto* compiler = RenderGraphRuntime::Get().ShaderCompiler();
		const auto current = CurrentSources();
		if (!compiler)
			return a_done(nullptr, "no runtime shader compiler");
		// Past the stage cache: a reload may be forced, and its compiles can be abandoned.
		std::vector<ProgramStage> made;
		for (const auto& [role, spec] : StagesOf(a_id)) {
			auto [stage, request] = current->MakeStage(a_shader, spec);
			request.abandoned = a_done.superseded;
			request.background = true;
			CompileInto(*compiler, stage, std::move(request));
			made.push_back({ role, std::move(stage) });
		}
		WhenAllDone(made, [made, done = std::move(a_done)] {
			auto program = JoinProgram(made);
			done(std::move(program.program), std::move(program.error));
		});
	}

	void ShaderPrograms::RebuildDrawFamily(const ProgramId& a_key, const RE::BSShader& a_shader, Rebuilt<DrawProgram> a_done)
	{
		CompileProgram<DrawProgram>(a_key, a_shader, DrawFamilyStages(static_cast<Api::DrawFamily>(a_key.family)), std::move(a_done));
	}
}
