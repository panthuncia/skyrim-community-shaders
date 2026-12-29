#include "Utils/Runtime.h"

namespace Util::Runtime
{
	std::string Names(Set a_set)
	{
		static constexpr std::pair<Set, std::string_view> kNames[]{ { kSe1597, "SE 1.5.97" }, { kAe1170, "AE 1.6.1170" }, { kAe17104, "AE 1.7.104" }, { kAeGog1179, "AE 1.6.1179 GOG" } };
		std::string out;
		for (Set left = a_set & kAll; const auto& [game, name] : kNames) {
			if (!(left & game))
				continue;
			left &= ~game;
			if (!out.empty())
				out += left ? ", " : " and ";
			out += name;
		}
		return out.empty() ? std::string("no runtime") : out;
	}
}
