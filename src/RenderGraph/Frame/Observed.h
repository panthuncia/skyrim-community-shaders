#pragma once

#include "RenderGraph/Frame/Declare.h"
#include "Utils/Setting.h"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>

/**
* @brief State that a feature reads from outside CS each frame, as a frame variable. A change is one event, so the next revision carries
* it: a declaration depends on Var() and its key reads Get(a_in), with no Invalidate.
*
* The variable holds a serial, and this object keeps each value until the adopted revision is past it. Render thread only. The object
* must stay at one address, and names must be unique in the session.
*/
namespace RenderGraph::Frame
{
	template <class T>
	class Observed
	{
	public:
		/** @brief Binds the variable "Setting.Observed.<a_name>". */
		explicit Observed(std::string_view a_name)
		{
			std::string name("Observed.");
			name += a_name;
			serial.Bind(CS::SettingRegistry::Declare(name));
		}

		Observed(const Observed&) = delete;
		Observed& operator=(const Observed&) = delete;
		Observed(Observed&&) = delete;
		Observed& operator=(Observed&&) = delete;

		/** @brief Writes what the caller saw. Returns whether it changed. */
		bool Observe(const T& a_value)
		{
			if (!values.empty() && values.rbegin()->second == a_value) {
				Prune();
				return false;
			}
			const std::uint64_t next = serial.Get() + 1;
			values.emplace(next, a_value);
			Prune();
			serial.Set(next);
			return true;
		}

		/** @brief For DependsOn. */
		const CS::Setting<std::uint64_t>& Var() const { return serial; }

		/** @brief The value a revision carries. Null before the first Observe. */
		const T* Get(const Inputs& a_in) const { return Find(a_in.Get(serial)); }

		/** @brief The value of the revision adopted last. Null before one carried it. */
		const T* Adopted() const { return Find(serial.Adopted()); }

		/** @brief The newest value written, or null. Not for keys. */
		const T* Latest() const { return values.empty() ? nullptr : &values.rbegin()->second; }

	private:
		const T* Find(std::uint64_t a_serial) const
		{
			const auto found = values.find(a_serial);
			return found == values.end() ? nullptr : &found->second;
		}

		/** @brief Revisions carry the adopted serial or a newer one, so older values are never read again. */
		void Prune()
		{
			if (values.size() < 2)
				return;
			const std::uint64_t adopted = serial.Adopted();
			while (values.size() > 1 && values.begin()->first < adopted)
				values.erase(values.begin());
		}

		CS::Setting<std::uint64_t> serial;
		std::map<std::uint64_t, T> values;
	};
}
