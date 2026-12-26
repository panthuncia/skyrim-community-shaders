#pragma once

#include <atomic>
#include <typeinfo>

/**
* @brief CS's hooks on the engine's rendering, and whether they ran.
*
* CS drives the frame itself, so most of the engine's render functions, Main::RenderScene and what it calls among them, are never
* entered. A hook on one of those installs without an error and then never runs: port its work and don't install it.
*
* A hook that does run says so where it is installed, with Reached, and its thunk calls Fired. One that never ran although the world
* was drawn is reported at exit, in the log and under "native_hooks" in cs-test's status file.
*
* tools/check-native-hooks.py fails on a hook without a declaration, and on a declared one whose thunk does not call Fired.
* Release builds keep nothing of this: every call is empty.
*/
namespace NativeHooks
{
#if !defined(CS_RELEASE_PROFILE)
	struct Entry
	{
		std::atomic<bool> declared{ false };
		std::atomic<bool> fired{ false };
		const std::type_info* hook = nullptr;
		const char* when = nullptr;  // what a session must contain for the hook to run, or null
		Entry* next = nullptr;
	};

	template <class Hook>
	inline constinit Entry entryOf{};

	/** @brief Any thread. The first declaration of a hook stays. */
	void Declare(Entry& a_entry, const std::type_info& a_hook, const char* a_when);

	/** @brief The world was drawn by CS's driver, so every declared hook without a condition should have run by the exit. Render thread. */
	void NoteWorldFrame();
#else
	inline void NoteWorldFrame() {}
#endif

	/**
	* @brief Beside the install: these hooks run in native, and their thunks call Fired. a_when names what a session must contain
	* for them to run ("first person"); without it, every session that draws the world runs them. A literal.
	*/
	template <class... Hook>
	void Reached([[maybe_unused]] const char* a_when = nullptr)
	{
#if !defined(CS_RELEASE_PROFILE)
		(Declare(entryOf<Hook>, typeid(Hook), a_when), ...);
#endif
	}

	/** @brief A Reached hook's thunk, any thread: it ran. */
	template <class Hook>
	void Fired()
	{
#if !defined(CS_RELEASE_PROFILE)
		auto& fired = entryOf<Hook>.fired;
		if (!fired.load(std::memory_order_relaxed))
			fired.store(true, std::memory_order_relaxed);
#endif
	}
}
