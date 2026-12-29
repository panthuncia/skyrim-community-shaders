#pragma once

#include <ORGModuleServices/Async/LatestSlot.h>

#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>

namespace RenderGraph::Frame
{
	/** @brief Each value stands alone, so one that nobody took may be lost. */
	struct WholeValue
	{};

	/** @brief Each value holds what changed since the one before. a_join(older, newer) puts a value nobody took in front of the newer one, on
	*  the posting thread. */
	template <auto a_join>
	struct Joined
	{};

	template <class T, class Rule>
	struct LatestSlot;

	/** @brief OMS's latest-wins mailbox with a rule for replaced values. There is no default: a slot whose values hold changes would lose them. */
	template <class T>
	struct LatestSlot<T, WholeValue> : org::async::LatestSlot<T>
	{};

	/** @brief One thread posts at a time, or the joins would not follow the order the values were made in. */
	template <class T, auto a_join>
	struct LatestSlot<T, Joined<a_join>> : private org::async::LatestSlot<T>
	{
		using Base = org::async::LatestSlot<T>;
		using Base::Take;
		using Base::TakeInto;

		void Post(std::unique_ptr<T> a_value)
		{
			static_assert(std::is_invocable_v<decltype(a_join), const T&, T&>);
			// The consumer only empties the slot, so what this takes is all that is waiting.
			if (const auto older = Base::Take())
				a_join(std::as_const(*older), *a_value);
			Base::Post(std::move(a_value));
		}
	};
}
