#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// What Grass Optimizations and Grass Collision publish for DCLF's grass draws. Nothing in this header includes DCLF.
namespace GrassShared
{
	/** @brief The defaults are the vanilla-equivalent settings used without Grass Optimizations. */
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

	void PublishSettings(const CullSettings& settings);

	/** @brief The vanilla-equivalent defaults (valid false) before the first publish. */
	CullSettings Settings();

	/** @brief For GrassWind.hlsli and GrassCullCS.hlsl. */
	struct alignas(16) WindConstants
	{
		static constexpr std::uint32_t kGustSamples = 64;

		// Gust strength setting, 0-2: scales the gust envelope the shader looks up per instance.
		float gust;
		// Strength and rain; the shake is this times the gust at the instance. The phases are in radians.
		float flutter;
		float flutterPhase;
		float flutterPrevPhase;

		// Wind direction (unit) and the gust's delay in seconds per world unit along it. 0: it reaches everything at once.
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

	struct WindFrame
	{
		WindConstants constants{};
		float stormTime[2]{};              // the storm waves' extra time, in the grass timer's units: this frame's and the previous frame's
		float direction[2]{ 0.0f, 1.0f };  // the shared wind's, with followShared
		bool followShared = false;         // false: each shape keeps the engine's direction
		float swayScale = 1.0f;            // multiplies the engine's wind strength
	};

	/** @brief False when it is not available. Render thread. */
	using WindSource = bool (*)(const float (&a_eye)[3], float a_waveStep, WindFrame& a_out);

	void SetWindSource(WindSource a_source);

	/** @brief Call once per drawn frame. False without a source. */
	bool StepWind(const float (&a_eye)[3], float a_waveStep, WindFrame& a_out);

	/** @brief The collision texture's published id (RenderGraph/PublishedResources.h). */
	inline constexpr std::string_view kCollisionGraphId = "GrassCollision::Collision";
	/** @brief Its tile mask's: a texel per 8x8 cells, above 0 where grass can still be displaced. */
	inline constexpr std::string_view kCollisionTileMaskGraphId = "GrassCollision::TileMask";

	/** @brief Where the displacement texture lies this frame. */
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

	void PublishCollision(const CollisionConstants& collision);

	/** @brief False when none was ever published. */
	bool LatestCollision(CollisionConstants& out);
}
