#include "GrassMeshLibrary.h"
#include "Snapshot/Holders.h"

namespace GrassShared
{
	namespace
	{
		// Written by the loader threads' LoadGrassType and the dtor's caller, read by the capture.
		std::mutex meshMutex;
		std::unordered_map<const RE::BSMultiStreamInstanceTriShape*, ::GrassMeshLibrary::RegisteredMesh*> meshByShape;
		std::unordered_map<const RE::BSMultiStreamInstanceTriShape*, GrassWind> windByShape;

		[[maybe_unused]] const bool holders = Snapshot::Holders::Register({ .name = "GrassShared.LodMeshes", .bound = Snapshot::Holders::Bound::Record, .side = Snapshot::Holders::Side::Render, .count = [] { return Snapshot::Holders::Count{ .items = MeshLibrary().LoadedLODMeshes() }; }, .holds = "a grass LOD mesh's model and textures, while a bucket of that grass lives" });
	}

	::GrassMeshLibrary& MeshLibrary()
	{
		static ::GrassMeshLibrary library;
		return library;
	}

	::GrassMeshLibrary::RegisteredMesh* MeshOf(const RE::BSMultiStreamInstanceTriShape* shape)
	{
		std::scoped_lock lock(meshMutex);
		const auto it = meshByShape.find(shape);
		return it == meshByShape.end() ? nullptr : it->second;
	}

	bool RecordMesh(const RE::BSMultiStreamInstanceTriShape* shape, ::GrassMeshLibrary::RegisteredMesh* mesh)
	{
		std::scoped_lock lock(meshMutex);
		auto& entry = meshByShape[shape];
		return std::exchange(entry, mesh) != mesh;
	}

	GrassWind WindOf(const RE::BSMultiStreamInstanceTriShape* shape)
	{
		std::scoped_lock lock(meshMutex);
		const auto it = windByShape.find(shape);
		return it == windByShape.end() ? GrassWind{} : it->second;
	}

	void RecordWind(const RE::BSMultiStreamInstanceTriShape* shape, GrassWind wind)
	{
		std::scoped_lock lock(meshMutex);
		windByShape[shape] = wind;
	}

	void ForgetMesh(const RE::BSMultiStreamInstanceTriShape* shape)
	{
		std::scoped_lock lock(meshMutex);
		meshByShape.erase(shape);
		windByShape.erase(shape);
	}
}
