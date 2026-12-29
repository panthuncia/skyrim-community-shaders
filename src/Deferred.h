#pragma once

#include <DirectXMath.h>

#include "Buffer.h"
#include "RE/B/BSShadowDirectionalLight.h"
#include "Utils/NativeHooks.h"
#include "Utils/VersionedRelocation.h"

#include <array>

#define ALBEDO RE::RENDER_TARGETS::kINDIRECT
#define SPECULAR RE::RENDER_TARGETS::kINDIRECT_DOWNSCALED
#define REFLECTANCE RE::RENDER_TARGETS::kRAWINDIRECT
#define NORMALROUGHNESS RE::RENDER_TARGETS::kRAWINDIRECT_DOWNSCALED
#define MASKS RE::RENDER_TARGETS::kRAWINDIRECT_PREVIOUS
#define MASKS2 RE::RENDER_TARGETS::kRAWINDIRECT_PREVIOUS_DOWNSCALED

class Deferred
{
public:
	/** @brief Gets the singleton instance. */
	static Deferred* GetSingleton()
	{
		static Deferred singleton;
		return &singleton;
	}

	struct alignas(16) DirectionalShadowLightData
	{
		float4x4 ShadowProj[2];
		float4x4 InvShadowProj[2];
		float2 EndSplitDistances;
		float2 StartSplitDistances;
		// Third sun cascade, which reaches past the two cascades above; Interior Sun samples its window entries.
		float DistantEndSplit;
		uint pad0[3];
		float4x4 DistantShadowProj;
	};
	STATIC_ASSERT_ALIGNAS_16(DirectionalShadowLightData);
	// Mirrored in Common/DirectionalShadowLightData.hlsli, and read field by field by ApShadow.hlsli's latch loader;
	// a layout change here must change both, plus the byte counts ORG and DCLF keep for this record.
	static_assert(sizeof(DirectionalShadowLightData) == 5 * sizeof(float4x4) + 2 * sizeof(float4));

	/** @brief In slot order: kMAIN, motion vectors, then CS's G-buffer from slot 2. */
	static constexpr std::array<RE::RENDER_TARGET, 8> kTargets{ RE::RENDER_TARGET::kMAIN, RE::RENDER_TARGET::kMOTION_VECTOR, NORMALROUGHNESS, ALBEDO, SPECULAR,
		REFLECTANCE, MASKS, MASKS2 };

	/** @brief Sets up the G-buffer clears and the deferred composite on the render graph. */
	void SetupResources();

	/** @brief Tells the engine targets which formats CS gives them, once at hook install, before the render graph makes them. */
	static void PlanTargets();

	/** @brief Runs feature reflection prepasses. */
	void ReflectionsPrepasses();

	/** @brief The reflection prepasses and the IsReflections bit. DCLF's faces read the prepasses once a frame, so a_prepasses is false after the first. */
	void BeginReflectionFace(bool a_prepasses);
	void EndReflectionFace();

	/** @brief Runs early feature prepasses and keeps the sun shadow record after shadow map rendering. */
	void EarlyPrepasses();

	/** @brief Begins deferred rendering: keeps the forward targets, runs the prepasses and overrides the blend states. */
	void StartDeferred();

	/** @brief Replaces engine blend states with deferred-compatible variants for GBuffer output. */
	void OverrideBlendStates();

	/** @brief Restores original forward blend states after deferred pass completes. */
	void ResetBlendStates();

	/** @brief Runs the deferred composite and the post-deferred feature passes. */
	void DeferredPasses();

	/** @brief Ends deferred rendering: DeferredPasses, then the forward blend states. */
	void EndDeferred();

	/** @brief Runs feature prepasses between StartDeferred and geometry rendering. */
	void PrepassPasses();

	/** @brief The main pass's first opaque batch starts (the engine's pre-resolve: its first RenderBatches, SE 99938 +0x8E, AE 106583 +0x84). */
	void WorldStart();

	/** @brief The opaque batches end (the pre-resolve's RenderOpaqueDecals, SE 99938 +0x319, AE 106583 +0x308). */
	void WorldOpaqueEnd();

	/** @brief The defines of DeferredCompositeCS.hlsl besides the common ones: INTERIOR, and the loaded features it reads. */
	static std::vector<std::pair<const char*, const char*>> CompositeDefines(bool a_interior, bool a_ssgiSpecular);

	/** @brief Keeps the sun's cascade splits and projections (LastDirectionalShadowLightData), once the shadow maps are rendered. */
	void CopyShadowLightData();

	/** @brief Retains the engine's directional shadow array (the shadow mask's t4) for later medium passes. */
	void CaptureDirectionalShadowMap(ID3D11ShaderResourceView* a_shadowMap);

	/** @brief Returns the directional shadow array only with current-frame cascade data; in a sunlit interior without a shadow mask pass, the cascade depth itself. */
	ID3D11ShaderResourceView* GetDirectionalShadowMap() const;

	/** @brief The directional shadow parameters as of now. False, a_out untouched, without a sun shadow light. */
	bool GetDirectionalShadowLightData(DirectionalShadowLightData& a_out);

	/** @brief Render thread. What CopyShadowLightData kept last: a frame with no sun shadow light leaves the one before. Zero before the first. */
	static const DirectionalShadowLightData& LastDirectionalShadowLightData();

	struct DirectionalShadowLatch
	{
		DirectionalShadowLightData light{};  // zero without a sun shadow light
		bool lit = false;
		ID3D11ShaderResourceView* map = nullptr;  // GetDirectionalShadowMap, null unless lit
	};

	/** @brief As of now, for passes that latch it. Empty before Deferred exists. */
	static DirectionalShadowLatch LatchDirectionalShadow();

	// The engine's blend states as the deferred pass draws with them, null until OverrideBlendStates' first call, and the forward ones.
	ID3D11BlendState* deferredBlendStates[7][2][13][2]{};
	ID3D11BlendState* forwardBlendStates[7][2][13][2]{};

	RE::RENDER_TARGET forwardRenderTargets[4];

	bool deferredPass = false;

	/// Set once DeferredPasses copies the finished opaque depth, cleared at frame start.
	/// Util::GetCurrentSceneDepthSRV returns that final depth while set.
	bool sceneDepthFinal = false;

private:
	winrt::com_ptr<ID3D11ShaderResourceView> directionalShadowMap;
	uint32_t directionalShadowMapFrame = UINT32_MAX;
	uint32_t directionalShadowDataFrame = UINT32_MAX;

public:
	struct Hooks
	{
		struct Main_RenderShadowMaps
		{
			static void thunk();
			static inline REL::Relocation<decltype(thunk)> func;
			/**
			* @brief While one lives, thunk returns at once on this thread. CS's game half calls the call site's chain under it, so
			* the plugins' detours around CS's run on the game thread and CS's shadow maps run only in the render half.
			*/
			struct PluginsOnly
			{
				PluginsOnly() { active = true; }
				~PluginsOnly() { active = false; }
				PluginsOnly(const PluginsOnly&) = delete;
				PluginsOnly& operator=(const PluginsOnly&) = delete;
				static inline thread_local bool active = false;
			};
		};

		struct Main_RenderWorld
		{
			static void thunk(bool a1);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Main_RenderFirstPersonView
		{
			static void thunk(bool, bool);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief Installs all deferred rendering hooks into the game's call sites. */
		static void Install()
		{
			stl::write_thunk_call<Main_RenderShadowMaps>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x2EC, 0x2EC, 0x30A));

			stl::write_thunk_call<Main_RenderWorld>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x831, 0x841, 0x85E));
			NativeHooks::Reached<Main_RenderShadowMaps, Main_RenderWorld>();

			stl::write_thunk_call<Main_RenderFirstPersonView>(REL::RelocationID(35560, 36559).address() + Util::VersionedRelocation::Select(0x944, 0x954, 0x971));
			NativeHooks::Reached<Main_RenderFirstPersonView>("first person");

			PlanTargets();

			logger::info("[Deferred] Installed hooks");
		}
	};
};
