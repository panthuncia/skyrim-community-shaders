// A graph program's defines at each of its builds: its own, then the common ones as they are at that build.

#include "RenderGraph/CommonDefines.h"

#include <cstdio>
#include <cstdlib>

namespace
{
	using namespace RenderGraph::CommonDefines;

	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "CommonDefinesTests: %s\n", a_what);
		std::exit(EXIT_FAILURE);
	}
}

int main()
{
	const Defines own{ { L"OWN", L"1" }, { L"SHARED", L"" } };
	const auto marked = Mark(own, L"cs_6_6");
	const Common linear{ { "SHARED", "" }, { "ENABLE_LL", "" }, { "CS_GAME_GAMMA", "1.6" } };

	const Defines withLinear{ { L"OWN", L"1" }, { L"SHARED", L"" }, { L"ENABLE_LL", L"" }, { L"CS_GAME_GAMMA", L"1.6" }, { L"COMPUTESHADER", L"" }, { L"WINPC", L"" },
		{ L"DX11", L"" } };
	Require(Join(marked, linear, {}) == withLinear, "the common defines follow the program's own, each name once");

	// The common list loses its defines, among them one that the program sets itself.
	const Defines without{ { L"OWN", L"1" }, { L"SHARED", L"" }, { L"COMPUTESHADER", L"" }, { L"WINPC", L"" }, { L"DX11", L"" } };
	Require(Join(marked, {}, {}) == without, "a later build drops the common defines that are gone and keeps the program's own");
	Require(Join(marked, linear, {}) == withLinear, "a build after they came back has them again");

	Require(Join(Mark(marked, L"ps_6_6"), {}, {}).at(2).first == L"PSHADER", "marked again, the last stage counts");
	Require(Join(own, linear, {}) == own, "a program that takes no common defines keeps its own alone");

	auto imageSpace = own;
	imageSpace.emplace_back(kImageSpaceFeatures, L"");
	imageSpace = Mark(std::move(imageSpace), L"cs_6_6");
	const Defines withPreset{ { L"OWN", L"1" }, { L"SHARED", L"" }, { L"EFFECTS11", L"" }, { L"COMPUTESHADER", L"" }, { L"WINPC", L"" }, { L"DX11", L"" } };
	Require(Join(imageSpace, {}, { { "EFFECTS11", "" } }) == withPreset, "a program that asks for the ImageSpace defines gets them");
	Require(Join(imageSpace, {}, {}) == without, "a later build drops the ones a mode change turned off");
	Require(Join(marked, {}, { { "EFFECTS11", "" } }) == without, "a program that does not ask gets none");
	std::printf("CommonDefinesTests: passed\n");
	return EXIT_SUCCESS;
}
