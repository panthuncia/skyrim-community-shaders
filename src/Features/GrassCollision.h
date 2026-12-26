#pragma once

#include "Buffer.h"
#include "GrassShared/GrassFrame.h"
#include "Snapshot/FrameSnapshot.h"
#include "Utils/Setting.h"

#include <numbers>
#include <optional>

struct GrassCollision : Feature
{
public:
	/** @brief Binds the settings that shape the frame. */
	GrassCollision();

	virtual inline std::string GetName() override { return "Grass Collision"; }
	virtual std::string GetDisplayName() override { return T("feature.grass_collision.name", "Grass Collision"); }
	virtual inline std::string GetShortName() override { return "GrassCollision"; }
	virtual inline std::string_view GetShaderDefineName() override { return "GRASS_COLLISION"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kGrass; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.grass_collision.description", "Enables dynamic grass interactions where grass bends and moves in response to actors walking through it, creating more immersive environmental reactions."),
			{ T("feature.grass_collision.key_feature_1", "Real-time grass deformation from actor movement"),
				T("feature.grass_collision.key_feature_2", "Collision detection for up to 256 simultaneous interactions"),
				T("feature.grass_collision.key_feature_3", "Dynamic tracking of actor positions for grass response"),
				T("feature.grass_collision.key_feature_4", "Performance-optimized collision calculation"),
				T("feature.grass_collision.key_feature_5", "Seamless integration with existing grass rendering") } };
	};

	/** @brief Returns true only for Grass shader type. */
	bool HasShaderDefine(RE::BSShader::Type shaderType) override;

	struct Settings
	{
		CS::Setting<bool> EnableGrassCollision = true;
		bool TrackRagdolls = 1;
		bool EnableBlur = 1;
		// Grass wind: lean along the shared Wind service direction, and sway harder with storminess (0 = off).
		bool WindFollowShared = true;
		float WindStormBoost = 1.0f;
		// Gusts: 0 = off.
		float WindGustStrength = 1.0f;
		// Flutter: fast shaking of the grass during gusts. Strength 0 = off; speed in shakes per second.
		float WindFlutterStrength = 0.2f;
		float WindFlutterSpeed = 2.5f;
		// Share of the rolling ripple left in a full storm (1 = unchanged); storms are then mostly gusts and flutter.
		float WindStormRipple = 0.30f;
		// Storm waves: extra speed (0 = vanilla speed) and how irregular their length and height are (0 = regular).
		float WindStormWaveSpeed = 1.0f;
		float WindStormWaveVariation = 0.5f;
		// Gust front: the gust sweeps across the land along the wind at this speed (world units per second). Off = everywhere at once.
		bool WindGustFront = true;
		float WindFrontSpeed = 1200.0f;  // world units per second, at least kMinFrontSpeed
	};

	struct alignas(16) BoundingBoxPacked
	{
		float2 MinExtent = { 0, 0 };
		float2 MaxExtent = { 0, 0 };
		uint IndexStart = 0;
		uint IndexEnd = 0;
		float2 pad0 = { 0, 0 };

		bool operator==(const BoundingBoxPacked&) const = default;
	};
	STATIC_ASSERT_ALIGNAS_16(BoundingBoxPacked);

	struct alignas(16) PerFrame
	{
		float2 PosOffset;              // cell origin in camera model space
		DirectX::XMUINT2 ArrayOrigin;  // xy: array origin (clipmap wrapping)

		DirectX::XMINT2 ValidMargin;
		float TimeDelta;
		uint BoundingBoxCount;

		float CameraHeightDelta;
		float3 pad0;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);

	Settings settings;

	/**
	* @brief The frame's colliders, gathered on the game thread from the actors near the main camera. Shapes are relative to the
	* snapshot's main camera position, the eye the frame's update uses.
	*/
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::GrassCollision;
		/** @brief A box's actor and the presentation clock of its bodies (Simulation::Publication::Clock, or kNoClock: not blended). */
		struct Source
		{
			RE::FormID formID = 0;
			std::uint8_t clock = kNoClock;
			bool operator==(const Source&) const = default;
		};
		static constexpr std::uint8_t kNoClock = 0xFF;
		std::vector<BoundingBoxPacked> boxes;  // at most MAX_BOUNDING_BOXES
		std::vector<float4> collisions;        // the shapes the boxes index: centre (relative to eye) and radius
		std::vector<Source> sources;           // by box
		RE::NiPoint3 eye{};                    // the game camera's position at the capture, which the shapes and boxes are relative to

		bool operator==(const Block&) const = default;
	};

	/** @brief Gathers the colliders into the block. Registered with Snapshot::RegisterCapture in PostPostLoad. Game thread. */
	static void Capture(Snapshot::Builder& a_builder);

	/** @brief The adopted snapshot's block, or an empty one. */
	static const Block& FrameBlock();

	/**
	* @brief Native with Motion Interpolation on: a_block with each actor's bodies at the render's presentation time, on its clock, as DCLF draws
	* the actor's body. a_block itself when nothing blends. Render owner.
	*/
	static const Block& PresentedBlock(const Block& a_block);

	/** @brief Sets up the collision update on the render graph (GrassCollisionPasses). */
	virtual void SetupResources() override;

	/** @brief Stages this frame's per-frame values and colliders for the EarlyPrepass anchor that runs right after, and publishes the values for DCLF's grass. */
	virtual void EarlyPrepass() override;

	/** @brief Draws the ImGui settings UI for grass collision options. */
	virtual void DrawSettings() override;
	/** @brief Draws the Wind section of the settings page. */
	void DrawWindSettings();

	/** @brief The frame's per-frame values for a_eye and a_block: what changed since the last submitted update. */
	PerFrame NextPerFrame(const RE::NiPoint3& a_eye, const Block& a_block);

	/** @brief The update with NextPerFrame's last values is submitted. One whose stage is dropped leaves its changes to the next. */
	void NoteUpdated();

	/** @brief Logs the colliders of a_block every 120 frames when CS_GRASS_COLLISION_STATS=1. */
	static void LogColliders(const Block& a_block);

	/** @brief Where the collision texture lies: its centre cell, and the eye height its values count from. */
	struct Placement
	{
		float2 cellID{ 0, 0 };
		float eyeZ = 0.0f;
	};
	Placement staged;                      // the frame's
	std::optional<Placement> updated;      // the last submitted update's
	float unspentTime = 0.0f;              // the game time since that update
	Snapshot::UpdateTick steppedSnapshot;  // the snapshot the collision decay last stepped for: a repeat does not step it

	/** @brief Grass wind strength multiplier: 1 in calm weather, up to 1 + Storm Sway Boost in a full storm. */
	[[nodiscard]] float GetWindSwayScale() const;

	struct GrassWindCB;
	/** @brief The grass wind constants for this frame, stepped from the last call's. Once per drawn frame. */
	GrassWindCB StepWindConstants(const RE::NiPoint3& eyePosition);
	/** @brief GrassShared's wind source, for DCLF's grass draws. */
	static bool StepSharedWind(const float (&a_eye)[3], float a_waveStep, GrassShared::WindFrame& a_out);
	/** @brief Advances the storm wave time by the grass wave's own time step. */
	void AdvanceStormTime(float a_step);

	// Gust envelope samples for the gust front: this many, spanning +/- this many seconds around now. GrassWind.hlsli reads them with GustSample.
	static constexpr uint32_t kGustTableSize = 64;
	static constexpr float kGustTableHalfWindow = 8.0f;
	// The shader hard-codes these two numbers in its table lookup (GrassWind.hlsli); change both together.
	static_assert(kGustTableSize == 64 && kGustTableHalfWindow == 8.0f, "the gust lookup in GrassWind.hlsli must match");
	// The table covers +/- kGustTableHalfWindow seconds, so grass further downwind than speed x that window would all read the table's end.
	// 800 units per second covers 6400 units each way; the default grass range is about 8000.
	static constexpr float kMinFrontSpeed = 800.0f;
	/** @brief Time offset in seconds of gust table sample i, from -kGustTableHalfWindow to +kGustTableHalfWindow. */
	static constexpr float GustTableOffset(uint32_t i)
	{
		return -kGustTableHalfWindow + (2.0f * kGustTableHalfWindow) * static_cast<float>(i) / static_cast<float>(kGustTableSize - 1);
	}

	// DCLF's grass cull reads it from its wind row (GrassCullCS.hlsl), for GrassWind.hlsli.
	struct alignas(16) GrassWindCB
	{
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

		// The gust envelope at now + (-kGustTableHalfWindow .. +kGustTableHalfWindow) seconds, kGustTableSize samples.
		float gustTable[kGustTableSize];

		// Storm waves: weight 0-1 (storminess) and irregularity 0-1. The storm wave time is per bucket.
		float stormWave;
		float stormVariation;
		// Last frame's time in seconds: the shader reads last frame's gust this far back in the table (0 = same as now).
		float gustPrevSeconds;
		float pad1;
	};
	STATIC_ASSERT_ALIGNAS_16(GrassWindCB);
	static_assert(sizeof(GrassWindCB) == 304 && offsetof(GrassWindCB, gustTable) == 32 && offsetof(GrassWindCB, gustPrevSeconds) == 296);

	// Extra storm wave time, now and last frame.
	double stormTimeExtra = 0.0;
	double stormTimeExtraPrev = 0.0;
	// Seconds the gust table was shifted by the camera's distance along the front (StepWindConstants); the settings readout uses the same shift.
	float frontCameraDelay = 0.0f;
	// The camera's travel along the front, in seconds of delay, and where it was last measured.
	double frontTravelDelay = 0.0;
	RE::NiPoint3 frontEyePosition{};
	double windSeconds = -1.0;  // Wind::GetSeconds() at the last StepWindConstants

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Registers the capture, the actors' bodies sampler and the grass wind. */
	virtual void PostPostLoad() override;
};
