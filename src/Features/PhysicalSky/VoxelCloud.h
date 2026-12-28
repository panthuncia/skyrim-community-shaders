#pragma once

#include "Ndf.h"
#include "Utils/Game.h"

// Scene endpoints hold placements, rather than interpolating the volume transform.
struct VoxelCloudPlacement
{
	std::string asset;
	std::string worldspace;
	bool enabled = true;
	float3 center = {};    // metres, Z relative to Physical Sky's worldspace height zero
	float3 rotation = {};  // degrees around X, Y, Z
	float scale = 1.f;
	float strength = 1.f;
	float density = 1.f;
	// Zero inherits the asset. The adjustment distance may itself be zero.
	float boxSize = 0.f;
	float noiseFrequency = 0.f;
	float noiseFrequencyAdjustmentDistance = -1.f;
	float noiseMipDistance = 0.f;
	int noiseMipsEnabled = -1;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VoxelCloudPlacement, asset, worldspace, enabled, center, rotation, scale, strength, density, boxSize, noiseFrequency, noiseFrequencyAdjustmentDistance, noiseMipDistance, noiseMipsEnabled)

struct VoxelCloudAsset
{
	std::string name;
	std::string modeling = "Modeling.dds";
	std::string distance = "Distance.dds";
	float3 size = { 4096.f, 4096.f, 512.f };
	float boxSize = 0.f;  // Longest box axis; zero keeps the legacy explicit size
	float noiseFrequency = 1.2f;
	float noiseFrequencyAdjustmentDistance = 256.f;  // Reference high-quality frequency adjustment distance
	float noiseMipDistance = 1500.f;
	bool noiseMipsEnabled = true;
	VoxelCloudPlacement placement;
};
void from_json(const nlohmann::json& json, VoxelCloudAsset& asset);

struct VoxelCloudData
{
	float4 centerWeight;
	float4 axisX, axisY, axisZ;  // orthonormal local axes, inverse extent in w
	float4 parameters;           // native distance scale, density, reveal strength, asset slot
	float4 noise;                // frequency, inverse mip distance (zero disables), native adjustment distance, reserved
};
static_assert(sizeof(VoxelCloudData) == 96);

/** @brief The placed voxel clouds. */
struct VoxelCloudSet
{
	std::vector<VoxelCloudData> active;
	float2 altitude = {};

	uint32_t Count() const { return static_cast<uint32_t>(active.size()); }
	bool Empty() const { return active.empty(); }
	Util::ScreenRect ScreenRect(float bottomZ, uint32_t width, uint32_t height) const;
};

struct VoxelCloudManager
{
	static constexpr uint32_t kAssetSlots = 8;
	/** @brief Reads the instance files on a worker. The last assets and volumes stay until the new ones are there. */
	void LoadInstances();
	void Update(const SceneBlend& selection, const std::string& worldspace, bool enabled);
	/** Asks for the shared noise independently of whether a voxel placement is active. Null until a worker read it. */
	ID3D11ShaderResourceView* Noise();
	/**
	* @brief Picks the slices of the lighting cache to build this frame, for the cloud renderer (VolumetricCloudsPasses), which dispatches it.
	* @param drawn The clouds the frame draws, which the bound cache belongs to.
	* @return The first slice and the slice count to update this frame, or nothing.
	*/
	std::optional<std::array<uint32_t, 2>> PlanLighting(const VoxelCloudSet& drawn, float3 direction);
	const VoxelCloudSet& Clouds() const { return clouds; }
	/** @brief Counts the sets of maps the placements needed (CloudMapSets). */
	uint64_t MapSet() const { return mapSet; }
	/** @brief The lighting cache's contents are lost (a new target), so PlanLighting builds it all again. */
	void InvalidateLighting() { lightingValid = false; }
	void DrawSettings(SceneBlend& selection, const std::string& worldspace, float3 cameraMeters);
	/** @brief The file textures the shader reads from t60 on: modeling 0-7, distance 0-7, the noise volume. */
	const std::array<ID3D11ShaderResourceView*, kAssetSlots * 2 + 1>& Bindings() const { return bindings; }
	/** @brief The noise volume if Noise() loaded it, else null. */
	ID3D11ShaderResourceView* LoadedNoise() const { return noiseVoxel.get(); }
	/** @brief The lighting cache (t85), null before the first placement. */
	CloudTexture Lighting() const { return lighting; }

private:
	/** @brief An asset's volumes (modeling, distance) or the noise volume, as a worker read them. */
	struct Volumes
	{
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 2> views;
		std::string error;
	};
	struct Resource
	{
		std::array<winrt::com_ptr<ID3D11ShaderResourceView>, 2> views;
		Util::FileRead<Volumes> read;
		bool attempted = false;
	};
	struct AssetFiles
	{
		std::map<std::string, VoxelCloudAsset> assets;
		std::string error;
	};
	static AssetFiles ReadAssets();
	/** @brief Applies what the workers read. Only Update calls it, as it replaces the views bindings names. */
	void TakeLoaded();
	std::map<std::string, VoxelCloudAsset> assets;
	std::map<std::string, Resource> resources;
	VoxelCloudSet clouds;
	uint64_t mapSet = 0;
	std::array<ID3D11ShaderResourceView*, kAssetSlots * 2 + 1> bindings{};
	winrt::com_ptr<ID3D11ShaderResourceView> noiseVoxel;
	Util::FileRead<Volumes> noiseRead;
	bool noiseAttempted = false;
	Util::FileRead<AssetFiles> assetRead;
	CloudMap2D lighting;
	std::vector<VoxelCloudData> lightingGeometry;
	float3 lightingDirection{};
	uint32_t lightingNextSlice = 0, lightingRemaining = 0;
	bool lightingValid = false;
	uint32_t plannedSlices = 0;  // PlanLighting's lighting array size
	std::string key, error;
	bool scanned = false;
	Resource& LoadResource(const std::string& id, const VoxelCloudAsset& asset);
	/** @brief Makes the lighting cache for the current placements (32 slices each) if it is missing or the wrong size. */
	void EnsureLighting();
};
