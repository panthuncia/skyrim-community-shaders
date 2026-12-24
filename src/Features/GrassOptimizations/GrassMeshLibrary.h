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

	/** @brief Retains a mesh loaded from meshes\LOD\Grass\<stem>_LOD0.nif or <stem>_LOD1.nif. */
	struct LODMesh
	{
		RE::NiPointer<RE::NiAVObject> modelRoot;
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

private:
	static bool FindLODShape(RE::NiAVObject* object, RE::BSTriShape*& shape);
	static std::string StemOf(const char* path);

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
