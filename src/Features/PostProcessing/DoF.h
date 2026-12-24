#pragma once

#include "BokehResources.h"
#include "PostProcessFeature.h"
#include "Utils/Setting.h"

#include <array>
#include <chrono>

struct DoF : public PostProcessFeature
{
	DoF();

	virtual inline std::string GetType() const override { return "Depth of Field"; }
	virtual inline std::string GetDisplayName() const override { return T("feature.post_processing.do_f.name", "Depth of Field"); }
	virtual inline std::string GetDesc() const override { return T("feature.post_processing.do_f.description", "Depth of Field, based on CinematicDOF by Frans Bouma."); }
	virtual inline bool DisableInMainLoadingMenu() const override { return true; }

	struct Settings
	{
		bool AutoFocus = true;
		float TransitionSpeed = 0.5f;
		float2 FocusCoord = float2(0.5f, 0.5f);
		float ManualFocusPlane = 0.4f;
		float FocalLength = 50.0f;
		float FNumber = 5.6f;
		float SensorWidthMM = 36.0f;
		float FarPlaneMaxBlur = 1.0f;
		float NearPlaneMaxBlur = 0.2f;
		// These four set the render graph's pass list, so they are frame variables (CS::Setting).
		CS::Setting<bool> UseAdaptiveGather = true;
		CS::Setting<int> GatherQuality = 0;
		CS::Setting<int> BokehMode = 0;
		int BokehBladeCount = 6;
		float BokehBladeRoundness = 1.0f;
		float BlurQuality = 7.0f;
		float NearFarDistanceCompensation = 1.0f;
		float BokehBusyFactor = 0.5f;
		float HighlightBoost = 0.0f;
		float PostBlurSmoothing = 0.0f;
		float PetzvalStrength = 0.0f;
		CS::Setting<int> HighlightShape = 0;
		float HighlightShapeRotationAngle = 0.0f;
		// Max blur disc radius, as a fraction of the screen width.
		float MaxNearCoCRadius = 0.025f;
		float MaxFarCoCRadius = 0.025f;
		// Read adopted by Post Processing's capture on the game thread (the focus target search).
		CS::Setting<bool> targetFocus = false;
		float targetFocusFocalLength = 50.0f;
		CS::Setting<bool> consoleSelection = true;
	} settings;

	struct alignas(16) DoFCB
	{
		float TransitionSpeed;
		float2 FocusCoord;
		float ManualFocusPlane;
		float FocalLength;
		float FNumber;
		float FarPlaneMaxBlur;
		float NearPlaneMaxBlur;
		float BlurQuality;
		float NearFarDistanceCompensation;
		float BokehBusyFactor;
		float HighlightBoost;
		float PostBlurSmoothing;
		uint HighlightShape;
		float HighlightShapeRotationAngle;
		float PetzvalStrength;
		uint AutoFocus;
		float MaxNearCoCRadius;
		float MaxFarCoCRadius;
		uint TileDilateRadius;
		// packs as HLSL `uint2 CoCTileDim; uint2 HalfResDim;`
		uint CoCTileDimX;
		uint CoCTileDimY;
		uint HalfResDimX;
		uint HalfResDimY;
		uint BokehMode;
		float CustomShapeRadiusScale;
		float BokehMaxRadius;
		float NearMaxReachPx;
		uint BokehBladeCount;
		float BokehBladeRoundness;
		float ProceduralBokehAreaScale;
		float SensorWidthMM;
	};
	static_assert(sizeof(DoFCB) == 128, "DoFCB must match the cbuffer layout in dof.cs.hlsl");

	int cachedBokehBladeCount = -1;
	float cachedBokehBladeRoundness = -1.0f;
	float proceduralBokehMaxRadius = 1.0f;
	float proceduralBokehAreaScale = 1.0f;

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json&) override;
	virtual void SaveSettings(json&) override;

	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;

	void UpdateProceduralBokehSamples(int bladeCount, float bladeRoundness);

	// C4324: the aligned constants pad the struct.
#pragma warning(push)
#pragma warning(disable: 4324)
	/** @brief One frame of DoF (PrepareFrame). */
	struct Frame
	{
		bool run = false;             // false: the image stays as it is this frame (Target Focus without a target)
		bool postSmoothing = false;   // the two post smoothing passes run
		bool adaptiveGather = false;  // the setting, or a Cinematic Camera lens
		bool cameraLens = false;      // a Cinematic Camera lens
		size_t gatherQuality = 0;     // 0: four rings, 1: five
		int customShapeIndex = 0;     // the custom aperture, when constants.BokehMode is 1
		DoFCB constants{};
	};
#pragma warning(pop)

	/**
	 * @brief This frame's lens, focus and bokeh: the Cinematic Camera or the settings, the focus target, the procedural sample table
	 * brought up to date, and the constants for an a_width x a_height image. It resolves the focus target, so call it once a frame.
	 */
	Frame PrepareFrame(float a_width, float a_height);

	/** @brief a_frame's gather sample table: the custom shape's or the procedural one. */
	const std::array<BokehResources::ShapeSample, BokehResources::GATHER_SAMPLE_COUNT>& BokehSamples(const Frame& a_frame) const;

	// The procedural table as last built: the ORG path reads it from the CPU.
	std::array<BokehResources::ShapeSample, BokehResources::GATHER_SAMPLE_COUNT> proceduralSamples{};

	float debugDistance = 0.0f;
	float debugFocusPlane = 0.0f;
	uint currentRef = 0;
};
