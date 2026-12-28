#include "Features/Effects11/PresetPath.h"

#include <filesystem>
#include <iostream>
#include <string_view>

namespace
{
	const std::filesystem::path kBase = "C:/Games/Skyrim/Data/enbseries";
	int failures = 0;

	/** @brief a_name, seen from a_from, is a_expected below kBase, or refused when a_expected is empty. */
	void Expect(std::string_view a_name, std::string_view a_expected, const std::filesystem::path& a_from = kBase, const std::filesystem::path& a_base = kBase)
	{
		const auto file = PresetPath::Inside(a_base, a_from, a_name);
		const auto expected = a_expected.empty() ? std::filesystem::path() : (kBase / a_expected).lexically_normal();
		if (file == expected)
			return;
		std::cerr << "FAILED: '" << a_name << "' gives '" << file.string() << "', not '" << expected.string() << "'\n";
		++failures;
	}
}

int main()
{
	Expect("noise.dds", "noise.dds");
	Expect("textures/noise.dds", "textures/noise.dds");
	Expect("textures\\noise.dds", "textures/noise.dds");
	Expect("/noise.dds", "noise.dds");
	Expect("textures/../noise.dds", "noise.dds");
	Expect(".hidden", ".hidden");
	// A folder beside the preset's whose name starts the same.
	Expect("../enbseries2/noise.dds", "");

	Expect("..\\other.ini", "");
	Expect("..\\..\\other.ini", "");
	Expect("a/../../other.ini", "");
	Expect(".. /other.ini", "");
	Expect(".../other.ini", "");

	Expect("C:\\other.ini", "");
	Expect("C:other.ini", "");
	Expect("noise.dds:stream", "");
	// A network path is a name below the preset's folder, so no host is asked for it.
	Expect("\\\\host\\share\\noise.dds", "host/share/noise.dds");
	Expect("\\\\?\\C:\\other.ini", "");

	Expect("", "");
	Expect("/", "");
	Expect(".", "");
	Expect("textures/", "");

	// An include, from the folder of the file that includes it.
	Expect("../common.fxh", "common.fxh", kBase / "include");
	Expect("../../common.fxh", "", kBase / "include");
	if (PresetPath::Inside(kBase, kBase / "include", "../../ENBSeries/common.fxh").empty()) {
		std::cerr << "FAILED: case matters\n";
		++failures;
	}
	Expect("noise.dds", "noise.dds", kBase, "C:/Games/Skyrim/Data/enbseries/");

	return failures ? 1 : 0;
}
