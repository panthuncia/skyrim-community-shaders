// The lights a full point light table keeps (NearestLights.h).

#include "Features/DrawcallLimitFix/Features/LocalLights/NearestLights.h"

#include <cstdio>
#include <cstdlib>

namespace
{
	struct Light
	{
		float position[3]{};
		float radius = 0.0f;
	};

	using Indices = std::vector<std::uint32_t>;

	void Check(bool a_ok, const char* a_what)
	{
		if (a_ok)
			return;
		std::printf("FAILED: %s\n", a_what);
		std::exit(1);
	}

	Indices Kept(const std::vector<Light>& a_lights, std::size_t a_room)
	{
		const float eye[3]{ 100.0f, 0.0f, 0.0f };
		return DCLF::NearestLights(std::span<const Light>(a_lights), eye, a_room);
	}
}

int main()
{
	// Far lights attached first, the ones at the eye last.
	std::vector<Light> lights;
	for (int i = 0; i < 128; ++i)
		lights.push_back({ { 5000.0f + static_cast<float>(i), 0.0f, 0.0f }, 200.0f });
	lights.push_back({ { 150.0f, 0.0f, 0.0f }, 200.0f });
	lights.push_back({ { 100.0f, 50.0f, 0.0f }, 200.0f });
	const auto kept = Kept(lights, 128);
	Check(kept.size() == 128, "the table is filled");
	Check(kept[126] == 128 && kept[127] == 129, "the lights at the eye are kept");
	Check(kept[0] == 0 && kept[125] == 125, "the farthest lights go, the others stay in the list's order");

	Check(Kept(lights, 200).size() == lights.size(), "a table with room keeps every light");
	Check(Kept(lights, 0).empty(), "no room keeps none");
	Check(Kept({}, 4).empty(), "no lights");

	// A large light that reaches the eye comes before a near small one that does not.
	Check(Kept({ { { 200.0f, 0.0f, 0.0f }, 10.0f }, { { 1100.0f, 0.0f, 0.0f }, 2000.0f } }, 1) == Indices{ 1 }, "the reach counts, not the centre");
	const Light same{ { 0.0f, 0.0f, 0.0f }, 10.0f };
	Check(Kept({ same, same, same }, 2) == Indices{ 0, 1 }, "equal lights are kept in the list's order");
	std::puts("ok");
	return 0;
}
