#pragma once

#include "CinematicCamera.h"
#include "PhysicalLensCamera.h"
#include "PhysicalLensGhostWave.h"
#include "PhysicalLensImagingGPU.h"
#include "PhysicalLensPresets.h"
#include "PhysicalLensZoom.h"
#include "PostProcessFeature.h"
#include "Utils/Setting.h"

struct PhysicalLens : PostProcessFeature
{
	static constexpr unsigned LensPresetCount = PhysicalLensOptics::PresetCount + 1;
	struct Settings
	{
		int LensPreset = 0;
		int MaxSources = 8;
		// Intensity (ghosts on while above zero), ImageEffects and Diffraction set the render graph's pass list, so they are
		// frame variables (CS::Setting).
		CS::Setting<float> Intensity = 1.f;
		float ThresholdEV = 3.f;
		float FNumber = 5.6f;
		int ApertureBlades = 0;  // Zero follows the lens preset; existing manual values remain explicit.
		float ApertureRotation = 0.f;
		float Coating = 1.f;
		float FocusDistanceM = 0.f;  // Zero denotes infinity.
		float ZoomPosition = 0.f;
		CS::Setting<bool> ImageEffects = true;
		CS::Setting<bool> Diffraction = true;
		float StarburstSize = 10.f;
		float StarburstIntensity = .02f;
		float DirtOpacity = 1.f;
		float DirtDensity = 1.f;
		float DirtSize = 1.f;
		float ScratchLength = 1.f;
		float ScratchSpread = 180.f;
		float SurfaceScatter = .25f;
		float GhostDiffraction = .6f;
		float AlignmentVariation = .2f;
	} settings;

	PhysicalLens();

	std::string GetType() const override { return "Physical Lens"; }
	std::string GetDisplayName() const override { return T("feature.post_processing.physical_lens.name", "Physical Lens"); }
	std::string GetDesc() const override { return T("feature.post_processing.physical_lens.description", "Lens ghosts, starbursts, distortion, vignetting and chromatic aberration from highlights visible on screen."); }
	bool IsExperimental() const override { return true; }
	bool DisableInMainLoadingMenu() const override { return true; }
	void RestoreDefaultSettings() override { settings = {}; }
	void LoadSettings(json&) override;
	void SaveSettings(json&) override;
	void DrawSettings() override;
	void DrawLensPresetCombo();
	struct FocalLengthRange
	{
		bool isZoom = false;
		float minMM = 50.0f;
		float maxMM = 50.0f;
	};
	static FocalLengthRange GetPresetFocalLengthRange(int preset);
	/// Resolve preset iris geometry or the user's explicit blade-count override.
	unsigned ApertureBladeCount() const { return PhysicalLensOptics::ApertureBladeCount(settings.LensPreset, settings.ApertureBlades); }
	/// focus.cs.hlsl's FocusConstants.
	struct alignas(16) FocusInputs
	{
		float2 uv;
		float manualKM, speed;
		unsigned automatic, reset;
		float padding[2]{};
	};
	static_assert(sizeof(FocusInputs) == 32);
	/// The focus shader's inputs for this frame: the camera's focus point, its target or the race menu's player.
	FocusInputs FocusInputsFor(const CinematicCamera::PhysicalCameraState& camera, bool reset);
	/// Sets the optical state from the settings or the camera, and rebuilds the lens model when it changed. False when
	/// the lens cannot be configured this frame. Call SanitizeSettings first.
	bool PrepareOptics(float aspect, const CinematicCamera::PhysicalCameraState* camera, float cameraFocusM);
	/// BuildCameraMaps' two constant blocks for the current lens model.
	std::pair<PhysicalLensImaging::GPUParameters, PhysicalLensImaging::CameraTableParameters> CameraMapping(float aspect) const;
	void SanitizeSettings();
	using Parameters = PhysicalLensOptics::Parameters;
	/// The flare passes' constants for an input of this size, from the current lens model. The caller sets beamState. manualExposure is
	/// what the chain exposes the scene with when autoExposure is off.
	Parameters FlareParameters(unsigned width, unsigned height, unsigned outputWidth, unsigned outputHeight, bool autoExposure, float manualExposure) const;
	/// The diffraction cache's and the per-frame diffraction passes' constants for an input of this size. a_mapped: the passes have the
	/// lens's mapping, so the starbursts follow the distorted image.
	struct DiffractionInputs
	{
		PhysicalLensImaging::GPUParameters optics;
		PhysicalLensImaging::CameraTableParameters table;
		PhysicalLensImaging::DiffractionParameters sampling;
	};
	DiffractionInputs DiffractionFor(unsigned width, unsigned height, bool a_mapped) const;
	/// Whether two inputs give the same diffraction cache.
	static bool DiffractionCacheEqual(const DiffractionInputs& a_left, const DiffractionInputs& a_right);
	/// The ghost-wave cache's constants (stage left zero).
	PhysicalLensGhostWave::Parameters GhostWaveFor() const;
	/// The current lens model's ghost paths, MaxPaths entries. The version changes with every new model.
	const std::vector<PhysicalLensOptics::GhostPath>& GhostPaths() const { return ghostPaths; }
	std::uint64_t GhostPathsVersion() const { return ghostPathsVersion; }
	/// For the settings readout. The ORG path resolves the focus.
	void SetResolvedFocus(float metres) { resolvedFocusM = metres; }
	// C4324: the aligned diffraction block pads the struct.
#pragma warning(push)
#pragma warning(disable: 4324)
	/// What the ORG Composite reads this frame, set by the ORG effect's commit before Composite's.
	struct CompositeReads
	{
		bool cameraMap = false, flare = false;
		PhysicalLensImaging::DiffractionParameters diffraction{};
	} compositeReads;
#pragma warning(pop)

	static constexpr unsigned SourceCount = PhysicalLensOptics::SourceCount, TileCount = 64 * 36, CandidateCount = 2 * TileCount;

private:
	struct OpticalState
	{
		float fNumber = 5.6f, focusM = 0, rotation = 0, roundness = 0;
		float focalMM = 0, gateWidthMM = 0;
		unsigned blades = 9;
		bool linked = false;
	} optical;
	float BladeCurvature() const { return optical.linked ? -1.f - optical.roundness : float(cachedImagingModel.minimumFNumber) / optical.fNumber; }
	PhysicalLensImaging::GPUParameters OpticalParameters() const;
	float resolvedFocusM = 10;
	PhysicalLensOptics::Model cachedLens{};
	int cachedPreset = -1;
	float cachedFNumber = 0;
	float cachedCoating = -1;
	float cachedFocusDistance = -1, cachedZoom = -1, cachedFocalMM = -1;
	bool cachedLinked = false, configurationValid = true;
	unsigned cachedCameraBladeCount = 0;
	float cachedCameraRoundness = -1, cameraApertureExtent = 1;
	PhysicalLensImaging::Model cachedImagingModel{}, cachedCameraInfinity{};
	double projectionFocal = 0;
	unsigned cachedPathCount = 0;
	// The lens model's ghost paths, uploaded by the ORG path when their version changes.
	std::vector<PhysicalLensOptics::GhostPath> ghostPaths;
	std::uint64_t ghostPathsVersion = 0;
};
