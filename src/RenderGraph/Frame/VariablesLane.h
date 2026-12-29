#pragma once

#include "RenderGraph/Frame/Variables.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace org::services
{
	class VariableSet;
	class VariableSnapshot;
}

/** @brief The revision coordinator's side of the frame-wide variables. Render thread, except where a function says otherwise. */
namespace RenderGraph::Frame::Vars::Lane
{
	/** @brief A CS::Setting's bytes, or a counter for a setting too big to carry. */
	struct SettingValue
	{
		static constexpr std::size_t kCapacity = 32;
		static constexpr std::uint32_t kTooBig = UINT32_MAX;
		std::array<std::byte, kCapacity> bytes{};
		std::uint32_t size = 0;  // kTooBig when bytes hold a counter
		friend bool operator==(const SettingValue&, const SettingValue&) = default;
	};

	/** @brief UINT32_MAX for none. Any thread. */
	std::uint32_t IndexOf(std::string_view a_name);

	/** @brief Whether the variable holds constants only (Var::sizes false), so it may not size a texture or buffer. Any thread. */
	bool ConstantsOnly(std::uint32_t a_index);

	/** @brief Declares the setting's variable with a_bytes when it has none yet; null a_bytes only looks, and UINT32_MAX means none. Any thread. */
	std::uint32_t SettingIndex(std::uint32_t a_settingId, std::string_view a_name, const void* a_bytes, std::size_t a_size);

	/** @brief At setup. a_fn runs in Take with the snapshot being built, and only when the dependency changed. Returns the new index. */
	std::uint32_t DeriveUint(std::string a_name, std::uint32_t a_dependency, std::function<std::uint32_t(const org::services::VariableSnapshot&)> a_fn);

	/** @brief For the newest written values (VariableSet::Get). Any thread. */
	const org::services::VariableSet& Set();

	/** @brief The newest values. The same snapshot while nothing changed since the last call. */
	std::shared_ptr<const org::services::VariableSnapshot> Take();

	/** @brief Null before the first adoption. */
	const std::shared_ptr<const org::services::VariableSnapshot>& Adopted();

	/** @brief Inside the adoption point. Publishes the settings' adopted values, then runs the listeners of every value that changed. */
	void Adopt(std::shared_ptr<const org::services::VariableSnapshot> a_snapshot);

	template <class T>
	T ValueIn(const org::services::VariableSnapshot& a_values, Var<T> a_variable);

	/** @brief The variables a_newer changed since a_older, or without that, those written at least once. */
	std::vector<std::uint32_t> ChangedVariables(const org::services::VariableSnapshot& a_newer, const org::services::VariableSnapshot* a_older);

	/** @brief Comma separated. */
	std::string ChangedNames(const org::services::VariableSnapshot& a_newer, const org::services::VariableSnapshot* a_older);
}
