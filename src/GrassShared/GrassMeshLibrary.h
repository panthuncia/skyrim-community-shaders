#pragma once

#include "Features/GrassOptimizations/GrassMeshLibrary.h"

/**
 * The grass mesh library both consumers share: Grass Optimizations' GrassMeshLibrary (mesh records by source .nif stem, their
 * LOD meshes loaded off-thread), one instance, and each grass shape's mesh record as LoadGrassType named it. The library's LOD
 * state is the render thread's: either consumer ensures, commits and reads LODs there, and holds a record's activeBuckets
 * while it draws from its LODs (GrassMeshLibrary::ReleaseMesh evicts them at zero).
 */
namespace GrassShared
{
	/** @brief The one library. */
	::GrassMeshLibrary& MeshLibrary();

	/** @brief A grass shape's mesh record, from LoadGrassType; null before it, for a shape it never named, or once the shape is destroyed. Any thread. */
	::GrassMeshLibrary::RegisteredMesh* MeshOf(const RE::BSMultiStreamInstanceTriShape* shape);

	/** @brief How a grass shape takes the wind. */
	struct GrassWind
	{
		GrassWindClass windClass = GrassWindClass::kNormal;
		bool pinBase = true;  // GrassMeshLibrary::NeedsBasePin of the full mesh
	};

	/** @brief A grass shape's wind values, from LoadGrassType; the default where MeshOf is null. Any thread. */
	GrassWind WindOf(const RE::BSMultiStreamInstanceTriShape* shape);
	/** @brief The capture's, after RecordMesh. */
	void RecordWind(const RE::BSMultiStreamInstanceTriShape* shape, GrassWind wind);

	/** @brief The capture's: a shape's mesh record (LoadGrassType; true when it is new for the shape), and its end (the shape's destructor, before the address can be reused). */
	bool RecordMesh(const RE::BSMultiStreamInstanceTriShape* shape, ::GrassMeshLibrary::RegisteredMesh* mesh);
	void ForgetMesh(const RE::BSMultiStreamInstanceTriShape* shape);
}
