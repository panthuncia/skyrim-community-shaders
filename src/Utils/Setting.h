#pragma once

// Feature settings that raise an event when their value changes.
// No ORG includes here. Feature headers include this file.

#include "Utils/AdoptedSettingCell.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <nlohmann/json_fwd.hpp>

namespace CS
{
	/// Names the frame variable a setting raises. Zero means unbound.
	using SettingVariableId = std::uint32_t;

	/**
	 * @brief Setting ids, the address of each bound setting, and the hook that raises their events. Any thread, under one lock. Code that
	 * runs in a frame reads a setting with Setting::Adopted or AdoptedSetting, which take none.
	 */
	class SettingRegistry
	{
	public:
		/// Receives a raise with the value's bytes (null for an unbound id). Wired to the frame variables. Called outside the registry lock.
		using RaiseHook = void (*)(std::uint32_t a_id, std::string_view a_name, const void* a_bytes, std::size_t a_size);

		/** @brief The id for a_name, made on first use. Never zero. The same name always gives the same id. */
		static SettingVariableId Declare(std::string_view a_name);

		/** @brief The declared name of a_id, or empty for an unknown id. The view stays valid for the process. */
		static std::string_view Name(SettingVariableId a_id);

		/** @brief Installs the hook every raise calls, or none with nullptr. Returns the hook it replaces, for a test to restore. */
		static RaiseHook SetRaiseHook(RaiseHook a_hook);

		/**
		 * @brief Records that a_id's value lives at a_address (a_size bytes). Its current bytes count as raised, and as adopted
		 * until a revision adopts another value. An id bound again while revisions run keeps its adopted value: a new instance's
		 * defaults were never adopted. Setting::Bind calls it. Returns the id's adopted cell.
		 */
		static const AdoptedSettingCell* Attach(SettingVariableId a_id, const void* a_address, std::size_t a_size);

		/** @brief Forgets the binding at a_address, if any. A bound setting's destructor calls it. */
		static void Detach(const void* a_address);

		/** @brief Raises a_id. It records the current bytes as raised and calls the hook. Setting::Set calls it on a change. */
		static void Raise(SettingVariableId a_id);

		/**
		 * @brief Raises the setting whose value holds a_address, if its bytes differ from the ones last raised. For code that wrote through a
		 * raw address, such as the scene widget interceptor.
		 */
		static void RaiseAt(const void* a_address);

		/** @brief Copies the bytes a_id last raised (or had when bound) into a_out. False when a_id is not bound at this size. */
		static bool RaisedBytes(SettingVariableId a_id, void* a_out, std::size_t a_size);

		/** @brief The bound ids whose bytes differ from the ones last raised. For the missed-writer check. */
		static std::vector<SettingVariableId> Unraised();

		/** @brief At the adoption point: stores a_id's adopted value and copies the old one into a_before. False when a_id is not bound at this size. */
		static bool PublishAdopted(SettingVariableId a_id, const void* a_bytes, std::size_t a_size, void* a_before);

		/** @brief Any thread. a_id's adopted cell, which never moves, or null when a_id was never bound. */
		static const AdoptedSettingCell* AdoptedCell(SettingVariableId a_id);

		/** @brief Any thread. Whether frame revisions adopt settings, so a raise hook is installed. */
		static bool Adopting() noexcept { return adopting.load(std::memory_order_acquire); }

	private:
		static inline std::atomic<bool> adopting{ false };
	};

	/** @brief A setting's adopted value, found by name, so the setting's object may be replaced meanwhile. Make it after the first Bind. */
	template <class T>
	class AdoptedSetting
	{
		static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= kAdoptedSettingCapacity, "a frame variable carries settings of 32 bytes or fewer");

	public:
		explicit AdoptedSetting(std::string_view a_name) :
			id(SettingRegistry::Declare(a_name)), cell(SettingRegistry::AdoptedCell(id)) {}

		/** @brief Any thread. Without frame revisions, the value last raised. T{} for a setting that was never bound. */
		T Get() const
		{
			T out{};
			if (cell && SettingRegistry::Adopting())
				cell->Load(&out, sizeof(T));
			else
				SettingRegistry::RaisedBytes(id, &out, sizeof(T));
			return out;
		}

	private:
		SettingVariableId id = 0;
		const AdoptedSettingCell* cell = nullptr;
	};

	/** @brief A writable element of an array setting. A write sets the whole value, so it raises the event. */
	template <class S, class E>
	class SettingElement
	{
	public:
		SettingElement(S& a_setting, std::size_t a_index) noexcept :
			setting(a_setting), index(a_index) {}

		operator const E&() const noexcept { return setting.Get()[index]; }
		const E& Get() const noexcept { return setting.Get()[index]; }

		SettingElement& operator=(const E& a_value)
		{
			auto value = setting.Get();
			value[index] = a_value;
			setting.Set(value);
			return *this;
		}

	private:
		S& setting;
		std::size_t index;
	};

	/**
	 * @brief A feature setting whose writes raise its frame variable's event. Its address is its value's. A copy is unbound; assigning keeps
	 * the binding.
	 */
	template <class T>
	class Setting
	{
		// The registry compares raw bytes to see whether a raw write changed the value.
		static_assert(std::is_trivially_copyable_v<T>, "CS::Setting holds trivially copyable values only");

	public:
		constexpr Setting(T a_initial = {}) :
			value(a_initial)
		{
			if constexpr (std::is_standard_layout_v<T>)
				static_assert(std::is_standard_layout_v<Setting>, "the value must stay at the setting's address");
		}

		Setting(const Setting& a_other) :
			value(a_other.value)
		{}

		~Setting()
		{
			if (id != 0)
				SettingRegistry::Detach(&value);
		}

		Setting& operator=(const Setting& a_other)
		{
			Set(a_other.value);
			return *this;
		}

		Setting& operator=(const T& a_value)
		{
			Set(a_value);
			return *this;
		}

		operator const T&() const noexcept { return value; }

		const T& Get() const noexcept { return value; }

		template <class U = T>
		auto operator[](std::size_t a_index) const noexcept -> decltype(std::declval<const U&>()[a_index])
		{
			return value[a_index];
		}

		template <class U = T>
		auto operator[](std::size_t a_index) noexcept
			-> SettingElement<Setting, std::remove_cvref_t<decltype(std::declval<const U&>()[a_index])>>
		{
			return { *this, a_index };
		}

		template <class U = T>
		constexpr auto size() const noexcept -> decltype(std::declval<const U&>().size())
		{
			return value.size();
		}

		void Set(const T& a_value)
		{
			if (value == a_value)
				return;
			value = a_value;
			if (id != 0)
				SettingRegistry::Raise(id);
		}

		/** @brief Any thread. The value of the frame revision adopted last. Without frame revisions, or unbound, the value itself. */
		T Adopted() const
		{
			static_assert(sizeof(T) <= kAdoptedSettingCapacity, "a frame variable carries settings of 32 bytes or fewer");
			if (!cell || !SettingRegistry::Adopting())
				return value;
			T out{};
			cell->Load(&out, sizeof(T));
			return out;
		}

		/** @brief The value's address, for code that must have one. Its writes raise nothing until RaiseAt sees them. */
		T* Raw() noexcept { return &value; }
		const T* Raw() const noexcept { return &value; }

		/** @brief Binds this setting to a_id, or unbinds it with zero. Done once, where the feature registers. */
		void Bind(SettingVariableId a_id)
		{
			if (id != 0)
				SettingRegistry::Detach(&value);
			id = a_id;
			cell = id != 0 ? SettingRegistry::Attach(id, &value, sizeof(T)) : nullptr;
		}

		SettingVariableId Id() const noexcept { return id; }

	private:
		T value;
		SettingVariableId id = 0;
		const AdoptedSettingCell* cell = nullptr;  // the registry's, while bound
	};
}

// The JSON holds the plain value, so saved settings keep their form.
namespace nlohmann
{
	template <class T>
	struct adl_serializer<CS::Setting<T>>
	{
		template <class BasicJson>
		static void to_json(BasicJson& a_json, const CS::Setting<T>& a_setting)
		{
			a_json = a_setting.Get();
		}

		template <class BasicJson>
		static void from_json(const BasicJson& a_json, CS::Setting<T>& a_setting)
		{
			a_setting = a_json.template get<T>();
		}
	};
}
