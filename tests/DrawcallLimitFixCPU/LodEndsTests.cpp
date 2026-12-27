// The level ends of a LOD mesh (LodEnds.h) whose file counts them wrong.

#include "SceneRenderer/Scene/Model/LodEnds.h"

#include <cstdio>
#include <cstdlib>

using Ends = std::array<std::uint32_t, 2>;

namespace
{
	void Check(bool a_ok, const char* a_what)
	{
		if (a_ok)
			return;
		std::printf("FAILED: %s\n", a_what);
		std::exit(1);
	}
}

int main()
{
	using SceneRenderer::ClampLodEnds;
	Check(ClampLodEnds({ 30, 60 }, 90) == Ends{ 30, 60 }, "right counts stay");
	Check(ClampLodEnds({ 30, 90 }, 90) == Ends{ 30, 90 }, "a last level without triangles of its own stays");
	Check(ClampLodEnds({ 30, 120 }, 90) == Ends{ 30, 90 }, "a second end past the mesh");
	Check(ClampLodEnds({ 120, 150 }, 90) == Ends{ 90, 90 }, "both ends past the mesh");
	Check(ClampLodEnds({ 60, 30 }, 90) == Ends{ 60, 60 }, "ends that fall");
	Check(ClampLodEnds({ 30, 60 }, 0) == Ends{ 0, 0 }, "no index at all");
	return 0;
}
