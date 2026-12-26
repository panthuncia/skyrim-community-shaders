#pragma once

// How a graph program's own defines and the common ones become one list. No engine types: the CPU tests compile it.

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace RenderGraph::CommonDefines
{
	using Defines = std::vector<std::pair<std::wstring, std::wstring>>;
	/** @brief The common list, as State publishes it. */
	using Common = std::vector<std::pair<std::string, std::string>>;

	/** @brief Marks a program that takes the common defines. Its value is the stage's target. Join takes it out. */
	inline constexpr std::wstring_view kMark = L"CS_ORG_COMMON_DEFINES";

	/** @brief a_own, marked to take the common defines at each build. A program lives longer than a common list, so it never keeps one. */
	inline Defines Mark(Defines a_own, std::wstring_view a_target)
	{
		std::erase_if(a_own, [](const auto& a_define) { return a_define.first == kMark; });
		a_own.emplace_back(kMark, a_target);
		return a_own;
	}

	/** @brief A marked program's own defines, then those of a_common and the stage's that it does not set itself. An unmarked list as it is. */
	inline Defines Join(Defines a_defines, const Common& a_common)
	{
		const auto mark = std::ranges::find(a_defines, kMark, [](const auto& a_define) { return std::wstring_view(a_define.first); });
		if (mark == a_defines.end())
			return a_defines;
		const std::wstring target = std::move(mark->second);
		a_defines.erase(mark);
		const auto add = [&](std::wstring a_name, std::wstring a_value) {
			if (std::ranges::none_of(a_defines, [&](const auto& a_define) { return a_define.first == a_name; }))
				a_defines.emplace_back(std::move(a_name), std::move(a_value));
		};
		// Defines are ASCII.
		for (const auto& [name, value] : a_common)
			add(std::wstring(name.begin(), name.end()), std::wstring(value.begin(), value.end()));
		if (target.starts_with(L"cs_"))
			add(L"COMPUTESHADER", L"");
		else if (target.starts_with(L"vs_"))
			add(L"VSHADER", L"");
		else if (target.starts_with(L"ps_"))
			add(L"PSHADER", L"");
		add(L"WINPC", L"");
		add(L"DX11", L"");
		return a_defines;
	}
}
