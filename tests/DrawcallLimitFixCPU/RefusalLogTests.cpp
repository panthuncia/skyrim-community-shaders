// What the log says about a call that is refused in every frame (RefusalLog).

#include "Utils/RefusalLog.h"

#include <cstdio>
#include <cstdlib>

namespace
{
	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "RefusalLogTests: %s\n", a_what);
		std::abort();
	}
}

int main()
{
	Util::RefusalLog log;
	Require(log.Accepted() == 0, "a call that always works says nothing");
	Require(log.Refused("no memory"), "a new cause is logged");
	for (int frame = 0; frame < 99; ++frame)
		Require(!log.Refused("no memory"), "the same cause is logged once");
	Require(log.Accepted() == 100, "the recovery is logged, with the number of refusals");
	Require(log.Accepted() == 0, "and once only");

	for (int frame = 0; frame < 10; ++frame) {
		Require(!log.Refused("no memory"), "a known cause stays quiet after a recovery");
		Require(log.Accepted() == 0, "and so does its recovery");
	}

	Require(log.Refused("no memory") == false && log.Refused("bad size"), "another cause is logged");
	Require(!log.Refused("no memory"), "a known cause among new ones stays quiet");
	Require(log.Accepted() == 2, "the count starts at the cause that was logged");
	std::puts("RefusalLogTests: ok");
	return 0;
}
