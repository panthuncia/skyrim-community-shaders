#pragma once

#include <cstddef>
#include <cstdint>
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

	/** @brief The grass wind, for GrassWind.hlsli. DCLF's grass cull reads it from its wind row (GrassCullCS.hlsl). */
	struct alignas(16) WindConstants
	{
		static constexpr std::uint32_t kGustSamples = 64;

		// Gust strength setting, 0-2: scales the gust envelope the shader looks up per instance.
		float gust;
		// Flutter gain (strength and rain; the storm gust peak is divided out): the shake is this times the gust at the instance. Phase now and last frame in radians.
		float flutter;
		float flutterPhase;
		float flutterPrevPhase;

		// Gust front: wind direction (unit) and seconds of delay per world unit along it. 0 = the gust reaches everything at once.
		float frontDir[2];
		float frontSecondsPerUnit;
		// Scale of the rolling ripple, 0-1 (lowered in storms).
		float rippleScale;

		// The gust envelope at now + (-GrassCollision::kGustTableHalfWindow .. +kGustTableHalfWindow) seconds.
		float gustTable[kGustSamples];

		// Storm waves: weight 0-1 (storminess) and irregularity 0-1. The storm wave time is per bucket.
		float stormWave;
		float stormVariation;
		// Last frame's time in seconds: the shader reads last frame's gust this far back in the table (0 = same as now).
		float gustPrevSeconds;
		float pad1;
	};
	static_assert(sizeof(WindConstants) == 304 && offsetof(WindConstants, gustTable) == 32 && offsetof(WindConstants, stormWave) == 288 && offsetof(WindConstants, gustPrevSeconds) == 296);

	/** @brief Grass Collision's grass wind for one drawn frame. */
	struct WindFrame
	{
		WindConstants constants{};
		float stormTime[2]{};              // the storm waves' extra time, in the grass timer's units: this frame's and the previous frame's
		float direction[2]{ 0.0f, 1.0f };  // the shared wind's, with followShared
		bool followShared = false;         // false: each shape keeps the engine's direction
		float swayScale = 1.0f;            // multiplies the engine's wind strength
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

	/** @brief Where Grass Collision's displacement texture lies this frame. Its update and RunGrass read it. */
	struct alignas(16) CollisionConstants
	{
		float2 PosOffset;              // cell origin in camera model space
		DirectX::XMUINT2 ArrayOrigin;  // xy: array origin (clipmap wrapping)

		DirectX::XMINT2 ValidMargin;
		float TimeDelta;
		std::uint32_t BoundingBoxCount;

		float CameraHeightDelta;
		float3 pad0;
	};
	static_assert(sizeof(CollisionConstants) == 48);

	/** @brief Publishes the constants of the frame's displacement texture (kCollisionGraphId). */
	void PublishCollision(const CollisionConstants& collision);

	/** @brief The latest published collision state; false when none was ever published. */
	bool LatestCollision(CollisionConstants& out);
}
