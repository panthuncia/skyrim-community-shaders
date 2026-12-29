#pragma once

#include "Features/GrassOptimizations/GrassMeshLibrary.h"
#include "GrassShared/GrassWind.h"

// The one grass mesh library (records by source .nif stem), and each grass shape's record. Its LOD state is the render thread's: DCLF
// holds a record's activeBuckets while it draws from its LODs, and GrassMeshLibrary::ReleaseMesh evicts them at zero.
namespace GrassShared
{
	::GrassMeshLibrary& MeshLibrary();

	/** @brief Null before LoadGrassType, for a shape it never named, or once the shape is destroyed. Any thread. */
	::GrassMeshLibrary::RegisteredMesh* MeshOf(const RE::BSMultiStreamInstanceTriShape* shape);

	/** @brief The default where MeshOf is null. Any thread. */
	GrassWind WindOf(const RE::BSMultiStreamInstanceTriShape* shape);
	/** @brief The capture's, after RecordMesh. */
	void RecordWind(const RE::BSMultiStreamInstanceTriShape* shape, GrassWind wind);

	/** @brief The capture's. RecordMesh returns true when the record is new. The end comes from the shape's destructor, before its address is reused. */
	bool RecordMesh(const RE::BSMultiStreamInstanceTriShape* shape, ::GrassMeshLibrary::RegisteredMesh* mesh);
	void ForgetMesh(const RE::BSMultiStreamInstanceTriShape* shape);
}
