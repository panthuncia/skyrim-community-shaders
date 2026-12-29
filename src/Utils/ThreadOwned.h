#pragma once

#include "Utils/ThreadSide.h"

#include <cstdint>
#include <source_location>
#include <string_view>
#include <utility>

namespace ThreadSide
{
	enum class Side : std::uint8_t
	{
		Game,
		Render,
	};

	/** @brief A value one side of the split frame owns. Get checks the caller with ExpectRender or ExpectGame, except in Release builds. */
	template <Side kSide, class T>
	class OwnedBy
	{
	public:
		/** @brief a_what names the value in the log and must be a literal. a_initial makes the value. */
		template <class... Initial>
		explicit OwnedBy([[maybe_unused]] const char* a_what, Initial&&... a_initial) :
#ifndef CS_RELEASE_PROFILE
			what(a_what),
#endif
			value(std::forward<Initial>(a_initial)...)
		{}
		OwnedBy(const OwnedBy&) = delete;
		OwnedBy& operator=(const OwnedBy&) = delete;

		T& Get([[maybe_unused]] std::source_location a_where = std::source_location::current())
		{
#ifndef CS_RELEASE_PROFILE
			if constexpr (kSide == Side::Render)
				ExpectRender(what, a_where);
			else
				ExpectGame(what, a_where);
#endif
			return value;
		}

	private:
#ifndef CS_RELEASE_PROFILE
		const char* what;
#endif
		T value;
	};
}
