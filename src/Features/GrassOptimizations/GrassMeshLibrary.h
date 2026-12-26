#pragma once

#include <d3d11.h>

#include <array>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "RenderGraph/Async/Lanes.h"

/** @brief Manages grass mesh identities and optional LOD meshes. */
class GrassMeshLibrary
{
public:
	/** @brief Stops mesh loading before cached resources and their locks are destroyed. */
	~GrassMeshLibrary();

	/** @brief Identifies the distance band served by an LOD mesh. */
	enum class LODTier : uint32_t
	{
		kMiddle = 0,
		kFar = 1,
		kCount = 2
	};

	/** @brief Tracks a tier's asynchronous load and cached result. */
	enum class LoadState : uint8_t
	{
		kUnrequested,
		kQueued,
		kUnavailable,
		kReady
	};

	/**
	 * @brief The textures of an LOD mesh's own material, read once as the mesh is loaded. The diffuse is null without one of its own.
	 * The maps are a True PBR material's, null where it has none or the engine's placeholder.
	 */
	struct LODMaterial
	{
		RE::NiPointer<RE::NiSourceTexture> diffuse, normal, rmaos, features0, features1, emissive, displacement;  // holder: GrassShared.LodMeshes

		/** @brief Whether it has every map that a grass with these PBRShaderFlags reads. */
		bool HasMaps(uint32_t pbrFlags) const;
	};

	/** @brief Retains a mesh loaded from meshes\LOD\Grass\<stem>_LOD0.nif or <stem>_LOD1.nif. */
	struct LODMesh
	{
		RE::NiPointer<RE::NiAVObject> modelRoot;  // holder: GrassShared.LodMeshes
		LODMaterial material;
		ID3D11Buffer* vertexBuffer = nullptr;
		ID3D11Buffer* indexBuffer = nullptr;
		uint32_t indexCount = 0;
		uint32_t vertexCount = 0;
		float canopyHeight = 1.0f;
		float occlusionRadius = 0.0f;
		bool pinBase = true;
		// The LOD .nif is authored separately, so its vertex format need not match the source mesh's.
		uint64_t vertexDesc = 0;
		LoadState state = LoadState::kUnrequested;
	};

	/** @brief Stable identity and render-thread LOD state for a mesh stem. */
	struct RegisteredMesh
	{
		std::string stem;
		uint32_t activeBuckets = 0;
		std::array<LODMesh, (size_t)LODTier::kCount> lodMeshes;
	};

	/** @brief Returns a stable mesh registration for a model path. */
	RegisteredMesh& RegisterMesh(const char* modelPath);
	/** @brief True when vertices near the ground have alpha, so wind would slide the base unless sway is capped by height. */
	static bool NeedsBasePin(RE::BSTriShape* shape);
	/** @brief Queues missing LODs without blocking instance preparation or allocation. */
	void EnsureLODMeshes(RegisteredMesh& mesh);
	/** @brief Publishes completed model loads on the render thread. */
	void CommitLoadedLODMeshes();
	/** @brief Returns a ready tier, with the middle mesh serving an unavailable far tier. */
	static const LODMesh* GetLODMesh(const RegisteredMesh& mesh, LODTier tier);
	/** @brief Evicts ready LODs after the last bucket releases the mesh, retaining failed-load results. */
	static void ReleaseMesh(RegisteredMesh& mesh);
	/** @brief The LOD meshes it holds, those not committed yet included. Render thread. */
	size_t LoadedLODMeshes();

private:
	static bool FindLODShape(RE::NiAVObject* object, RE::BSTriShape*& shape);
	static std::string StemOf(const char* path);
	/** @brief Reads an LOD shape's textures. Runs on the loader lane, which owns the model until it is committed. */
	static LODMaterial ReadMaterial(RE::BSTriShape* shape);
	/** @brief Lets go of an LOD mesh on the main thread, since the last reference to its model runs the engine's destructors. */
	static void Retire(LODMesh&& mesh);

	/** @brief Loads one tier's .nif into an entry. Runs on the loader lane. */
	static void LoadLODMesh(LODMesh& entry, const std::string& stem, LODTier tier);

	struct LODLoadResult
	{
		RegisteredMesh* target;
		LODTier tier;
		LODMesh mesh;
	};

	std::unordered_map<std::string, RegisteredMesh> meshes;
	std::mutex meshMutex;
	std::mutex resultMutex;
	std::vector<LODLoadResult> results;
	// The .nif loads, one at a time in request order, on the blocking lane (they read files). Made at the first request and
	// never destroyed: the library lives as long as the process.
	RenderGraph::Frame::JobLane<std::function<void()>>* loader = nullptr;
};
