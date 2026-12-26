#pragma once

#include <utility>

namespace RenderGraph::Engine::Scaleform
{
	/**
	 * @brief A menu whose call is made later in the same frame. The UI's messages may be handled in between, and a menu that they close is
	 * destroyed at once. So this names the menu and holds nothing: Take gives it only while it is on the UI's stack, whose own reference
	 * keeps it alive. A reference here would be the last one at times, and would run the destructor late: BookMenu's clears the text, the
	 * reference and the light scheme that the next book has set by then.
	 */
	class DueMenu
	{
	public:
		/** @brief Names a_menu, which is alive. */
		void Set(const void* a_menu)
		{
			menu = a_menu;
			type = TypeOf(a_menu);
		}

		explicit operator bool() const { return menu != nullptr; }

		/**
		 * @brief The named menu if a_stack still has it, else null. It is named no more. Only where no thread changes the stack until the
		 * call is done. A menu of another type at the same address is a new one. One of the same type is alive and takes the same call.
		 */
		template <class Stack>
		void* Take(const Stack& a_stack)
		{
			const auto* named = std::exchange(menu, nullptr);
			if (!named)
				return nullptr;
			for (const auto& held : a_stack)
				if (void* open = held.get(); open == named && TypeOf(open) == type)
					return open;
			return nullptr;
		}

	private:
		/** @brief The object's vtable. */
		static const void* TypeOf(const void* a_menu) { return *static_cast<const void* const*>(a_menu); }

		const void* menu = nullptr;  // compared, never followed
		const void* type = nullptr;
	};
}
