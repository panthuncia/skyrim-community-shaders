// A plugin that goes on storing into the materials it gave: every store is seen after the run that made it, once, and a property is let go
// as soon as nothing else holds it.

#include "SceneRenderer/Shading/FollowedWrites.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace
{
	using SceneRenderer::MaterialWrites::FollowedWrites;
	using SceneRenderer::MaterialWrites::ValuesSeen;

	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "FollowedWritesTests: %s\n", a_what);
		std::abort();
	}

	/** @brief A property with its material's alpha and its own flags. */
	struct Property
	{
		std::uint64_t alpha = 100;
		std::uint64_t flags = 1;
	};
	using Held = std::shared_ptr<Property>;

	struct Run
	{
		std::vector<ValuesSeen> moved;
		std::size_t dropped = 0;
	};

	ValuesSeen Read(const Held& a_property)
	{
		return { a_property->alpha, a_property->flags };
	}

	Run Compare(FollowedWrites<Held>& a_followed)
	{
		Run run;
		a_followed.Compare([](const Held& a_property) { return a_property.use_count() == 1; }, &Read,
			[&](const Held&, const ValuesSeen& a_before, const ValuesSeen& a_now) {
				Require(a_before != a_now, "an unmoved property was reported");
				run.moved.push_back(a_now);
			},
			[&](Held a_property) {
				Require(a_property.use_count() == 1, "the list kept a dropped property");
				++run.dropped;
			});
		return run;
	}
}

int main()
{
	FollowedWrites<Held> followed;
	auto trail = std::make_shared<Property>();
	auto other = std::make_shared<Property>();

	// Given in the setter's hook, then stored into in the same run.
	followed.Follow(trail, Read(trail));
	followed.Follow(other, Read(other));
	trail->alpha = 80;
	auto run = Compare(followed);
	Require(run.moved.size() == 1 && run.moved[0].material == 80, "the store after the setter was missed");
	Require(Compare(followed).moved.empty(), "a run without a store reported one");

	// Later runs store with no setter.
	for (std::uint64_t alpha : { 60u, 40u, 20u, 0u }) {
		trail->alpha = alpha;
		run = Compare(followed);
		Require(run.moved.size() == 1 && run.moved[0].material == alpha, "a later run's store was missed");
	}
	other->flags = 3;
	run = Compare(followed);
	Require(run.moved.size() == 1 && run.moved[0].property == 3, "a property's own value was missed");

	// A second material for one property is not a second entry.
	followed.Follow(trail, Read(trail));
	Require(followed.Size() == 2, "a property was followed twice");

	// The game lets one go: it leaves, without a read, and the other stays.
	trail->alpha = 5;
	trail.reset();
	run = Compare(followed);
	Require(run.dropped == 1 && run.moved.empty() && followed.Size() == 1, "a property only the list held stayed");

	std::size_t cleared = 0;
	followed.Clear([&](Held) { ++cleared; });
	Require(cleared == 1 && followed.Size() == 0 && other.use_count() == 1, "the world's end left a property held");
	std::puts("FollowedWritesTests: passed");
	return 0;
}
