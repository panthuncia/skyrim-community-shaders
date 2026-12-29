#pragma once

#include "Feature.h"
#include "SceneRenderer/Api/RayScene.h"

/**
 * @brief Drawcall Limit Fix, Community Shaders' scene renderer: draws what the engine would draw per object, with GPU-driven indirect draws or a
 * CPU-driven pipeline, run by the render graph.
 * See docs/development/dclf-architecture.md.
 *
 * This is the feature's shell. Render thread unless noted. Code that reads the shadow lights includes
 * Features/Shadows/Native/LightSet.h instead; tools/layer-rules.txt lists who may.
 */
struct DrawcallLimitFix : Feature
{
	virtual inline std::string GetName() override { return "Drawcall Limit Fix"; }
	virtual inline std::string GetShortName() override { return "DrawcallLimitFix"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kUtility; }
	virtual bool IsInMenu() const override { return true; }
	/** @brief On by default, unlike other pre-release core features. */
	virtual bool IsDisabledByDefault() const override { return false; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.dclf.description", "Community Shaders' scene renderer. It draws the world, actors, shadows, effects and water with few draw calls."),
			{ T("feature.dclf.key_feature_1", "Follows the scene by the engine's own events"),
				T("feature.dclf.key_feature_2", "Culls on the GPU or the CPU, by rooms, view and depth"),
				T("feature.dclf.key_feature_3", "Can't be switched off: the other features draw through it") } };
	}

	/** @brief SKSE kPostLoad. SceneWriterFramework's provider election. */
	void PostLoad();
	virtual void PostPostLoad() override;
	/** @brief SKSE kDataLoaded. SceneWriterFramework's integrity check, once every plugin has installed its hooks. */
	virtual void DataLoaded() override;
	virtual void GameReset() override;

	/** @brief For the startup gate and the overlay. */
	struct PipelinePrecompileProgress
	{
		bool pending = false;  // the startup gate holds while set, unless shader compilation went to the background
		std::uint32_t total = 0;
		std::uint32_t finished = 0;
		bool preparing = false;  // the pipelines' shader stages are being read or compiled, and none of the pipelines has finished
		std::uint32_t stages = 0;
		std::uint32_t stagesFinished = 0;
	};
	/**
	 * @brief Any thread, when a batch of Community Shaders' startup compile ends. Starts on the shader stages the listed pipelines need.
	 */
	void PreparePipelineStages();
	/**
	 * @brief SKSE kDataLoaded, main thread, once Community Shaders' startup compile is done or skipped. Queues every pipeline the
	 * pipeline manifests list, so no DCLF pipeline builds in play.
	 */
	void StartPipelinePrecompile();
	/** @brief Any thread. */
	PipelinePrecompileProgress GetPipelinePrecompileProgress() const;

	/** @brief The pipeline builds and shader stages play asked for, for the overlay. */
	struct PlayPipelineProgress
	{
		bool active = false;  // builds queued or running
		std::uint64_t total = 0;
		std::uint64_t finished = 0;
		double seconds = 0.0;  // since the batch started
	};
	/** @brief Any thread. */
	PlayPipelineProgress GetPlayPipelineProgress() const;
	/**
	 * @brief Any thread. Whether the scheduler should give background work every worker for DCLF: a load hold keeps the world off
	 * screen, or play's pipeline builds are queued.
	 */
	bool WantsWideBackground() const;

	/**
	 * @brief Any thread. Whether DCLF draws an exterior's loaded land on the GPU, so it can also draw it into the terrain virtual
	 * texture's pages. False on a device or with a setting that draws exteriors CPU-driven, which records no view epochs.
	 */
	bool DrawsExteriorsOnGpu() const;
	/** @brief XSE load, before Main's init: the actor, object and scene publishers' hooks on the game's writers. */
	static void InstallPublishers();
	/** @brief PostPostLoad, whether or not the feature loaded: its sections of the diagnostic capture. */
	static void InstallCaptureSections();
	/** @brief Whether the load hold keeps Present from showing the world. */
	static bool PresentsHeld();
	/** @brief What the load hold waits for, for a screenshot's caption. */
	static std::string DescribeLoadHold();
	/** @brief TESWaterReflections::Update of a reflection CS owns, which no hooked call runs. */
	static void UpdateWaterReflection(RE::TESWaterReflections* a_reflection);
	/** @brief The Lighting technique the engine's GetRenderPasses selects from a property's flags. */
	static std::uint32_t SelectLightingTechnique(std::uint64_t a_flags);
	virtual void SetupResources() override;
	/** @brief After every feature's SetupResources. Sets up the engine draw families. */
	virtual void PostSetupResources() override;
	/** @brief Nothing else draws the world, so a saved or a pack's "Disable at Boot" does not count. */
	virtual bool IsAlwaysEnabled() const override { return true; }
	virtual BootToggleLock GetBootToggleLock() const override;
	virtual void Reset() override;
	/** @brief The Present hook, before the present. */
	void BeforePresent();
	virtual void Prepass() override;
	virtual void EarlyPrepass() override;
	virtual void DrawSettings() override;
	/** @brief A set CS_DCLF_* switch always beats a saved value. */
	virtual void SaveSettings(json& o_json) override;
	virtual void LoadSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	/** @brief Any thread. Rebuilds every live render graph pipeline from the shader files as they are now. */
	virtual void ClearShaderCache() override;

	/** @brief Where the main pass's opaque batches start. */
	void BeforeOpaquePass();
	/**
	 * @brief The Z-prepass, with the views' depth work, called inside the depth pass while the world camera is current.
	 */
	void DepthPassDrawn();
	/**
	 * @brief The end of the main pass's opaque batches. Runs DCLF's colour epoch, because everything drawn after this blends onto the
	 * G-buffer or tests against opaque depth.
	 */
	void AfterOpaquePass();
	/**
	 * @brief The world's membranes, where the engine draws its membrane group (AE 106587): after the opaque pass, the blended decals and the
	 * deferred composite, before the water.
	 */
	void DrawMembranes();

	/** @brief The scene graph and the main camera's cull are final here. */
	void BeforeShadowMaps();
	/** @brief Runs the shadow epoch with the occlusion maps OcclusionReady took. */
	void AfterShadowMaps();

	/** @brief Game thread: the start of CS's frame driver's game half (PrepareFrame), once per routed update. */
	void OnNativeGameHalfStart();
	/**
	 * @brief Before a routed render's Renderer::Begin, whose revision adopts the scene of a_ticket, a SceneRenderer::FrameTicket made by the
	 * game half.
	 */
	void ExpectNativeTicket(std::shared_ptr<const void> a_ticket);
	/** @brief After Renderer::Begin: the expected ticket's render half. */
	void BeginNativeRenderHalf();
	/** @brief Game thread: the SceneRenderer::FrameTicket the last game half made. */
	std::shared_ptr<const void> NativeGameTicket() const;
	/** @brief Game thread, at a publish: a_old's routed snapshot was never rendered; a_fresh's ticket takes its scene if it has none. */
	void NativeTicketSuperseded(const std::shared_ptr<const void>& a_old, const std::shared_ptr<const void>& a_fresh);
	/** @brief Game thread: the end of CS's frame driver's game half (before Main::Draw's tail), every render. */
	void OnNativeGameHalfEnd();

	/**
	 * @brief The occlusion maps, Skylighting's sky map and the precipitation mask, which DCLF draws in its shadow epoch in the engine's place.
	 * A map that was not drawn this frame holds no occluders.
	 */
	enum OcclusionMap : std::uint32_t
	{
		kSkyOcclusion = 0,            // SceneRenderer::Api::OcclusionMap::Sky
		kPrecipitationOcclusion = 1,  // SceneRenderer::Api::OcclusionMap::Precipitation
	};
	/** @brief Before the shadow maps. Asks for the map, and says whether this frame's shadow epoch draws it. */
	bool OcclusionReady(OcclusionMap a_map);
	/** @brief At the engine's occlusion point. */
	bool OcclusionDrawn(OcclusionMap a_map);
	/** @brief Once the map's camera is set up. DCLF's view of the map, from that camera. */
	void OcclusionView(OcclusionMap a_map);
	/** @brief Any thread. Whether the loading screen, or the last picture, stays up until the world is ready to show. */
	bool LoadHeld() const;
	/** @brief Before the shadow maps. Without Skylighting, sets up the precipitation mask DCLF draws this frame. */
	void RenderPrecipitationAtShadowMaps();

	/** @brief Any thread, lock-free. For code that writes a material in place past the hooked writers, such as CS's PBR materials. */
	static void NoteMaterialWritten(const RE::BSShaderMaterial* a_material);
	/** @brief Calls NoteMaterialWritten when the scope ends, for in-place rewrites with early returns. */
	struct MaterialWriteScope
	{
		const RE::BSShaderMaterial* material;
		~MaterialWriteScope() { NoteMaterialWritten(material); }
	};
	/**
	 * @brief CS's own writes to scene objects, made through SceneWriterFramework so every subscriber sees them like engine writes.
	 * A plain store where no provider serves it. Call on the thread the engine allows the write on.
	 */
	static void WriteHidden(RE::NiAVObject* a_object, bool a_hidden);
	static void WriteShaderProperty(RE::BSGeometry* a_geometry, RE::BSShaderProperty* a_property);
	static void WriteAlphaFlags(RE::NiAlphaProperty* a_alpha, std::uint16_t a_flags);
	struct StageOutcome
	{
		bool built = true, fromStore = false;  // fromStore: every stage came from the shader store
	};
	/** @brief Whether PrecompileShader builds stages for a_shader's descriptors and waits for them. */
	static bool HasShaderStages(const RE::BSShader& a_shader);
	/** @brief ShaderCache's precompile of a permutation, for the shaders HasShaderStages names. */
	static StageOutcome PrecompileShader(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor);
	/** @brief A descriptor the engine loaded for a_shader. Builds the engine draw families' ORG stages and keeps the shader object for their defines. */
	static void PrecompileFamilyStages(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor);
	/**
	 * @brief Queues DCLF's Lighting and Utility stages for a descriptor no Community Shaders compile task hands to PrecompileShader
	 * (background compilation on, or no disk cache).
	 */
	static void QueueProgramStages(const RE::BSShader& a_shader, bool a_pixel, std::uint32_t a_descriptor);
	/** @brief The shadow, occlusion and refraction techniques DCLF composes from the engine's Utility shader. */
	static void PrecompileDerivedStages(const RE::BSShader& a_utility);
	/**
	 * @brief Render thread. The ray scene, for a pass outside DCLF that traces it (docs/development/ray-scene.md). Ask at setup whether
	 * there is one, and in the pass's commit whether this frame has built it.
	 */
	static SceneRenderer::Api::RaySceneAccess GetRayScene();
	/** @brief The local maps other plugins asked the engine for, and how many were drawn. */
	struct PluginLocalMaps
	{
		std::uint64_t asked = 0, drawn = 0;
	};
	/** @brief Any thread. */
	static PluginLocalMaps GetPluginLocalMaps();
	/** @brief The scene's draws in the last finished frame. Nothing for those the GPU picks, whose number is not read back. */
	struct DrawCounts
	{
		std::uint32_t main = 0, decals = 0, forward = 0, refraction = 0, water = 0;
		std::optional<std::uint32_t> sunShadows, localShadows;  // spot and point lights
		std::optional<std::uint32_t> otherViews;                // sky and rain occlusion, and the view sets

		std::uint32_t Total() const { return main + decals + forward + refraction + water + sunShadows.value_or(0) + localShadows.value_or(0) + otherViews.value_or(0); }
	};
	/** @brief Render thread. The CPU pipeline's counts, or for a GPU-driven main view its last sampled count. */
	static DrawCounts GetDrawCounts();
	/** @brief Any thread. False until PostPostLoad has run. */
	bool Installed() const { return installed; }

private:
	struct Hooks
	{
		/** @brief The main camera's depth pass, which CS draws in the engine's place. */
		struct Main_RenderDepth
		{
			static void thunk(bool a_firstPerson, bool a_a2);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Main::Draw's first call, before the main cull jobs are queued. The frame's scene phase starts here. */
		struct Main_Draw_Early
		{
			static std::int64_t thunk(void* a_main);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/**
		 * @brief The function Main::Update's first call goes to (SE 68163 / AE 69510), which has no other caller, on the main thread before the
		 * frame's job lists start. The owned roots' kAccumulated writes and fade write-backs go here, where every reader sees them in the same frame.
		 */
		struct Main_Update_Entry
		{
			static void thunk(void* a_stages);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Main::Draw's call of Precipitation::RenderOcclusion (AE 26175), hooked only without Skylighting. */
		struct Main_Precipitation_RenderOcclusion
		{
			static void thunk();
			static inline REL::Relocation<decltype(thunk)> func;
		};

		static void Preflight();
		static void Install();
	};

	bool installed = false;

	void BeginSceneFrame();
	// Ends the game when the scene pump has stopped, rather than keeping the last snapshot forever.
	void WatchScenePump();
	bool pumpLagging = false;
	std::uint32_t pumpLagDone = 0;   // the last scene pass's frame when pumpLagSince was taken
	std::uint64_t pumpLagSince = 0;  // HangWatchdog::AwakeMs
	json savedSettings;              // applied once the toggles are seeded, and again at each load
	void ApplySavedSettings();
};
