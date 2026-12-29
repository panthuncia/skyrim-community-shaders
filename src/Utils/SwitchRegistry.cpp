#include "Utils/SwitchRegistry.h"

#include "SceneRenderer/Api/Settings.h"
#include "Utils/SwitchTable.h"

#include <algorithm>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace SwitchRegistry
{
	namespace
	{
		static_assert([] {
			for (std::size_t i = 1; i < std::size(kSwitches); ++i)
				if (!(kSwitches[i - 1].name < kSwitches[i].name))
					return false;
			return true;
		}(),
			"kSwitches is in alphabetical order, each name once");
		static_assert(std::ranges::none_of(kSwitches, [](const Row& a_row) { return a_row.kind == Kind::Other; }), "every row of kSwitches names its kind");

		/** @brief Whether DCLF's features registered a_name. */
		bool FeatureSwitch(std::string_view a_name)
		{
			bool found = false;
			SceneRenderer::Api::ForEachFeatureSwitch([&](std::string_view a_row, std::string_view, bool, std::string_view) { found = found || a_row == a_name; });
			return found;
		}

		std::mutex readMutex;
		std::set<std::string, std::less<>> readNames;
		std::vector<std::string> pendingReads;  // read before DCLF's registry was complete: checked by CheckPendingReads
		bool pendingChecked = false;            // CheckPendingReads ran: later reads are checked at once

		void WarnIfUnknown(std::string_view a_name)
		{
			if (Check(a_name) == Known::No)
				logger::warn("[Switches] {} was read but no switch registry lists it (src/Utils/SwitchTable.h)", a_name);
		}
	}

	const Row* Find(std::string_view a_name)
	{
		const auto* end = std::end(kSwitches);
		const auto* row = std::lower_bound(std::begin(kSwitches), end, a_name, [](const Row& a_row, std::string_view a_wanted) { return a_row.name < a_wanted; });
		return row != end && row->name == a_name ? row : nullptr;
	}

	std::string_view KindName(Kind a_kind)
	{
		static constexpr std::string_view kNames[] = { "feature", "parity", "diagnostic", "test", "other" };
		static_assert(std::size(kNames) == static_cast<std::size_t>(Kind::Other) + 1);
		return kNames[static_cast<std::size_t>(a_kind)];
	}

	Known Check(std::string_view a_name)
	{
		if (Find(a_name) || FeatureSwitch(a_name))
			return Known::Yes;
		for (const auto prefix : kPrefixes)
			if (a_name.starts_with(prefix) && a_name.size() > prefix.size())
				return Known::Yes;
		if (a_name.starts_with("CS_DCLF_") && !SceneRenderer::Api::FeatureSwitchesRegistered())
			return Known::Unchecked;
		return Known::No;
	}

	void NoteRead(std::string_view a_name)
	{
		{
			std::scoped_lock lock(readMutex);
			if (!readNames.emplace(a_name).second)
				return;
			// DCLF's features register on the main thread: their rows are read only once that is done.
			if (!SceneRenderer::Api::FeatureSwitchesRegistered() && !pendingChecked) {
				pendingReads.emplace_back(a_name);
				return;
			}
		}
		WarnIfUnknown(a_name);
	}

	void CheckPendingReads()
	{
		std::vector<std::string> pending;
		{
			std::scoped_lock lock(readMutex);
			pending.swap(pendingReads);
			pendingChecked = true;
		}
		for (const auto& name : pending)
			WarnIfUnknown(name);
	}
}
