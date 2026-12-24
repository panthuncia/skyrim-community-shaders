#pragma once

#include <array>
#include <cstddef>
#include <string_view>

/**
 * What Grass Optimizations and Grass Collision publish for DCLF's grass draws: the cull settings, the grass wind and the collision
 * constants. Nothing in this header includes DCLF.
 */
namespace GrassShared
{
	/** @brief Grass Optimizations' cull settings. The defaults are the vanilla-equivalent ones used without it. */
	struct CullSettings
	{
		float FullDetailPixelSize = 16.0f;
		float MinDensity = 1.0f;
		float MeshCostBias = 0.0f;
		float CostBiasStartDistance = 6000.0f;
		float InvisibleFadeCull = 0.0f;
		float RenderDistanceOverride = 0.0f;
		bool EnableEdgeFade = false;
		float EdgeFadeFraction = 0.0f;
		bool EnableOcclusionCulling = true;
		float SimpleShadingPixelSize = 0.0f;
		float OcclusionDepthBias = 0.02f;
		float OcclusionTightness = 0.9f;
		float CollisionDistance = 2048.0f;
		bool EnableMeshLOD = false;
		bool EnableMidLOD = true;
		float MidLODPixelSize = 8.0f;
		bool EnableFarLOD = true;
		float FarLODPixelSize = 4.0f;
		float MeshLODBandPixels = 3.0f;
		bool valid = false;  // true once Grass Optimizations has published
	};

	/** @brief Publishes Grass Optimizations' settings (load, defaults, every settings-panel draw). */
	void PublishSettings(const CullSettings& settings);

	/** @brief The latest published settings, or the vanilla-equivalent defaults (valid false). */
	CullSettings Settings();

	/** @brief Grass Collision's grass wind for one drawn frame. */
	struct WindFrame
	{
		std::array<std::byte, 304> constants{};  // GrassCollision::GrassWindCB
		float stormTime[2]{};                    // the storm waves' extra time, in the grass timer's units: this frame's and the previous frame's
		float direction[2]{ 0.0f, 1.0f };        // the shared wind's, with followShared
		bool followShared = false;               // false: each shape keeps the engine's direction
		float swayScale = 1.0f;                  // multiplies the engine's wind strength
	};

	/** @brief Advances the grass wind by one drawn frame. False when it is not available. Render thread. */
	using WindSource = bool (*)(const float (&a_eye)[3], float a_waveStep, WindFrame& a_out);

	/** @brief Grass Collision registers its wind in PostPostLoad. */
	void SetWindSource(WindSource a_source);

	/** @brief The frame's grass wind, for DCLF's grass draws. Call once per drawn frame. False without a source. */
	bool StepWind(const float (&a_eye)[3], float a_waveStep, WindFrame& a_out);

	/**
	 * @brief The id Grass Collision publishes its texture under (RenderGraph/PublishedResources.h): DCLF's
	 * grass passes read it by this id, ordered after the update.
	 */
	inline constexpr std::string_view kCollisionGraphId = "GrassCollision::Collision";
	/** @brief The same for its tile mask: a texel per 8x8 cells, above 0 where grass can still be displaced. DCLF's grass cull reads it. */
	inline constexpr std::string_view kCollisionTileMaskGraphId = "GrassCollision::TileMask";

	/** @brief The constants of Grass Collision's displacement texture (kCollisionGraphId), as RunGrass reads them. */
	struct Collision
	{
		std::array<std::byte, 64> perFrame{};  // GrassCollision::PerFrame, zero-padded
	};

	/** @brief Publishes the frame's collision state. */
	void PublishCollision(const Collision& collision);

	/** @brief The latest published collision state; false when none was ever published. */
	bool LatestCollision(Collision& out);
}
