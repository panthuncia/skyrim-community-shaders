#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// What Grass Collision hands to DCLF's grass draws. Nothing in this header includes DCLF.
namespace GrassShared
{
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

	/** @brief The collision texture's published id	/** @brief The collision texture's published id (RenderGraph/PublishedResources.h). */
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
}
