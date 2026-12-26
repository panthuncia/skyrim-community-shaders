#include "PCH.h"

#include "Input/CursorGate.h"

#include "Utils/RealignedEntry.h"
#include "Utils/Switches.h"

#include <detours/detours.h>

#include <atomic>
#include <mutex>

namespace Input::CursorGate
{
	namespace
	{
		decltype(&::ClipCursor) g_clipCursor = nullptr;
		decltype(&::SetCursorPos) g_setCursorPos = nullptr;
		decltype(&::ShowCursor) g_showCursor = nullptr;
		decltype(&::SetCursor) g_setCursor = nullptr;
		decltype(&::SetCapture) g_setCapture = nullptr;
		decltype(&::SetForegroundWindow) g_setForegroundWindow = nullptr;
		decltype(&::SetActiveWindow) g_setActiveWindow = nullptr;
		decltype(&::SetFocus) g_setFocus = nullptr;
		decltype(&::BringWindowToTop) g_bringWindowToTop = nullptr;
		decltype(&::ShowWindow) g_showWindow = nullptr;
		decltype(&::SetWindowPos) g_setWindowPos = nullptr;

		struct Shared
		{
			std::atomic<HWND> window{ nullptr };
			std::atomic<DWORD> thread{ 0 };         // the window's
			std::atomic<bool> background{ false };  // opened with CS_WINDOW_BACKGROUND=1, and nobody has given it the focus yet
			std::atomic<bool> hadFocus{ false };
			std::atomic<bool> hidden{ false };                 // the callers' display count hides the cursor
			std::atomic<bool> sizing{ false }, menu{ false };  // Windows' own loops for the frame and the system menu
			std::mutex mutex;                                  // confining and releasing, so a release never misses a clip being set
			bool confined = false;
			RECT clip{};  // as Windows took it
		};

		// The window thread's own.
		struct Cursor
		{
			bool known = false;
			int count = 0;  // the display count the callers see
			int shown = 0;  // the display count Windows has
			bool replaced = false;
			HCURSOR wanted = nullptr;  // what a caller set while the arrow stood in for it
			bool captured = false;
			LONG_PTR addedStyle = 0;  // extended style bits the window did not have
		};

		Shared& Get()
		{
			static Shared shared;
			return shared;
		}

		Cursor& WindowCursor()
		{
			static Cursor cursor;
			return cursor;
		}

		constexpr LONG_PTR kBackgroundStyle = WS_EX_NOACTIVATE | WS_EX_APPWINDOW;  // the second keeps the task bar button the first removes

		bool ProcessFocused()
		{
			DWORD process = 0;
			if (const HWND foreground = GetForegroundWindow())
				GetWindowThreadProcessId(foreground, &process);
			return process == GetCurrentProcessId();
		}

		bool Focused()
		{
			const HWND window = Get().window.load(std::memory_order_acquire);
			return window ? GetForegroundWindow() == window : ProcessFocused();
		}

		bool OnWindowThread()
		{
			return Get().thread.load(std::memory_order_acquire) == GetCurrentThreadId();
		}

		/** @brief One log line for each kind of call that is held back, naming the first module that made it. */
		void LogHeld(const char* a_call, void* a_caller)
		{
			static std::mutex s_mutex;
			static std::vector<const char*> s_logged;
			{
				std::scoped_lock lock(s_mutex);
				if (std::ranges::find(s_logged, a_call) != s_logged.end())
					return;
				s_logged.push_back(a_call);
			}
			HMODULE module = nullptr;
			char name[MAX_PATH] = "?";
			if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(a_caller), &module))
				GetModuleFileNameA(module, name, MAX_PATH);
			const std::string_view path(name);
			logger::info("[Cursor] {} held back while the game's window is unfocused; first caller {}+0x{:X}", a_call, path.substr(path.find_last_of('\\') + 1),
				reinterpret_cast<std::uintptr_t>(a_caller) - reinterpret_cast<std::uintptr_t>(module));
		}

		// The whole process calls the detours below, so each is entered through Util::kRealigned, which gives it a_caller.

		BOOL ClipCursorHook(void* a_caller, const RECT* a_rect)
		{
			auto& shared = Get();
			if (!a_rect) {
				if (!Focused()) {
					// Another process may have confined the cursor meanwhile; its clip is not this one's to release.
					ReleaseIfUnfocused();
					return TRUE;
				}
				std::scoped_lock lock(shared.mutex);
				shared.confined = false;
				return g_clipCursor(nullptr);
			}
			if (!Focused()) {
				LogHeld("ClipCursor", a_caller);
				return TRUE;
			}
			BOOL done;
			{
				std::scoped_lock lock(shared.mutex);
				done = g_clipCursor(a_rect);
				if (done)
					shared.confined = GetClipCursor(&shared.clip);
			}
			// The focus may have left between the check and the call.
			ReleaseIfUnfocused();
			return done;
		}

		BOOL SetCursorPosHook(void* a_caller, int a_x, int a_y)
		{
			if (Focused())
				return g_setCursorPos(a_x, a_y);
			LogHeld("SetCursorPos", a_caller);
			return TRUE;
		}

		/** @brief Reads the display count, which only a change to it tells. Window thread. */
		void LearnCount()
		{
			auto& cursor = WindowCursor();
			if (cursor.known)
				return;
			const int shown = g_showCursor(TRUE);
			cursor.shown = g_showCursor(FALSE);
			cursor.count = shown - 1;
			cursor.known = true;
			Get().hidden.store(cursor.count < 0, std::memory_order_release);
		}

		/** @brief Brings Windows' display count to the callers' count, or to a visible one while the window is unfocused. Window thread. */
		void ApplyCount()
		{
			auto& cursor = WindowCursor();
			if (!cursor.known)
				return;
			const int target = Focused() ? cursor.count : std::max(cursor.count, 0);
			// Windows clamps no count, but a caller outside the detour could move it: a step that changes nothing ends the loop.
			while (cursor.shown != target) {
				const int next = g_showCursor(cursor.shown < target);
				if (next == cursor.shown)
					break;
				cursor.shown = next;
			}
		}

		int ShowCursorHook(void* a_caller, BOOL a_show)
		{
			// The count belongs to a thread's input queue: only the window thread's decides over the game's window.
			if (!OnWindowThread())
				return g_showCursor(a_show);
			auto& cursor = WindowCursor();
			LearnCount();
			cursor.count += a_show ? 1 : -1;
			Get().hidden.store(cursor.count < 0, std::memory_order_release);
			if (!a_show && cursor.count < 0 && !Focused())
				LogHeld("ShowCursor", a_caller);
			ApplyCount();
			return cursor.count;
		}

		HCURSOR SetCursorHook(void* a_caller, HCURSOR a_cursor)
		{
			if (!OnWindowThread())
				return g_setCursor(a_cursor);
			auto& cursor = WindowCursor();
			if (a_cursor || Focused()) {
				const bool replaced = std::exchange(cursor.replaced, false);
				const HCURSOR before = g_setCursor(a_cursor);
				return replaced ? cursor.wanted : before;
			}
			LogHeld("SetCursor", a_caller);
			const HCURSOR before = g_setCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));  // IDC_ARROW
			const bool replaced = std::exchange(cursor.replaced, true);
			return replaced ? std::exchange(cursor.wanted, nullptr) : (cursor.wanted = nullptr, before);
		}

		HWND SetCaptureHook(void* a_caller, HWND a_window)
		{
			if (!ProcessFocused()) {
				LogHeld("SetCapture", a_caller);
				return GetCapture();
			}
			if (OnWindowThread())
				WindowCursor().captured = a_window != nullptr;
			return g_setCapture(a_window);
		}

		/** @brief A call that would take the focus for the game's window from another process, which only its user may do. */
		bool Steals(HWND a_window)
		{
			auto& shared = Get();
			const HWND window = shared.window.load(std::memory_order_acquire);
			if (!window || !a_window || (a_window != window && !IsChild(window, a_window)) || ProcessFocused())
				return false;
			return shared.background.load(std::memory_order_acquire) || shared.hadFocus.load(std::memory_order_acquire);
		}

		BOOL SetForegroundWindowHook(void* a_caller, HWND a_window)
		{
			if (!Steals(a_window))
				return g_setForegroundWindow(a_window);
			LogHeld("SetForegroundWindow", a_caller);
			return FALSE;
		}

		HWND SetActiveWindowHook(void* a_caller, HWND a_window)
		{
			if (!Steals(a_window))
				return g_setActiveWindow(a_window);
			LogHeld("SetActiveWindow", a_caller);
			return nullptr;
		}

		HWND SetFocusHook(void* a_caller, HWND a_window)
		{
			if (!Steals(a_window))
				return g_setFocus(a_window);
			LogHeld("SetFocus", a_caller);
			return nullptr;
		}

		BOOL BringWindowToTopHook(void* a_caller, HWND a_window)
		{
			if (!Steals(a_window))
				return g_bringWindowToTop(a_window);
			LogHeld("BringWindowToTop", a_caller);
			return FALSE;
		}

		BOOL ShowWindowHook(void* a_caller, HWND a_window, int a_command)
		{
			if (!Steals(a_window))
				return g_showWindow(a_window, a_command);
			// The same change without the focus. Windows has none for SW_SHOWMAXIMIZED, which passes; the rest take no focus.
			int quiet = SW_SHOWNOACTIVATE;
			switch (a_command) {
			case SW_SHOWNORMAL:
			case SW_SHOWDEFAULT:
			case SW_RESTORE:
				break;
			case SW_SHOW:
				quiet = SW_SHOWNA;
				break;
			case SW_SHOWMINIMIZED:
				quiet = SW_SHOWMINNOACTIVE;
				break;
			default:
				return g_showWindow(a_window, a_command);
			}
			LogHeld("ShowWindow", a_caller);
			const BOOL visible = IsWindowVisible(a_window);
			const bool background = Get().background.load(std::memory_order_acquire);
			if (!background || a_command == SW_SHOWMINIMIZED || a_command == SW_RESTORE)
				g_showWindow(a_window, quiet);
			if (background && a_command != SW_SHOWMINIMIZED)
				g_setWindowPos(a_window, HWND_BOTTOM, 0, 0, 0, 0, SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
			return visible;
		}

		BOOL SetWindowPosHook(void* a_caller, HWND a_window, HWND a_after, int a_x, int a_y, int a_width, int a_height, UINT a_flags)
		{
			if (Steals(a_window)) {
				if (!(a_flags & SWP_NOACTIVATE))
					LogHeld("SetWindowPos", a_caller);
				a_flags |= SWP_NOACTIVATE;
				if (Get().background.load(std::memory_order_acquire))
					a_flags |= SWP_NOZORDER;
			}
			return g_setWindowPos(a_window, a_after, a_x, a_y, a_width, a_height, a_flags);
		}

		// The engine opens the keyboard and the mouse for GetActiveWindow(), which is no window while another process has the focus. The
		// devices would then stay shared and read the keys typed in other windows, so the engine gets its own window there.
		thread_local bool t_openingDevice = false;
		decltype(&::GetActiveWindow) g_getActiveWindow = nullptr;

		HWND WINAPI EngineGetActiveWindow()
		{
			const HWND active = g_getActiveWindow();
			return active || !t_openingDevice ? active : Get().window.load(std::memory_order_acquire);
		}

		struct Keyboard_Initialize
		{
			static void thunk(RE::BSWin32KeyboardDevice* a_device)
			{
				t_openingDevice = true;
				func(a_device);
				t_openingDevice = false;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Mouse_Initialize
		{
			static void thunk(RE::BSWin32MouseDevice* a_device)
			{
				t_openingDevice = true;
				func(a_device);
				t_openingDevice = false;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct Mouse_Reinitialize
		{
			static void thunk(RE::BSWin32MouseDevice* a_device, bool a_background)
			{
				t_openingDevice = true;
				func(a_device, a_background);
				t_openingDevice = false;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		void InstallDeviceHooks()
		{
			g_getActiveWindow = &::GetActiveWindow;
			const auto previous = SKSE::PatchIAT(&EngineGetActiveWindow, "user32.dll", "GetActiveWindow");
			if (!previous) {
				logger::warn("[Cursor] the game's GetActiveWindow import was not found: a game started without the focus reads the keyboard in the background");
				return;
			}
			g_getActiveWindow = reinterpret_cast<decltype(g_getActiveWindow)>(previous);
			stl::write_vfunc<0x1, Keyboard_Initialize>(RE::VTABLE_BSWin32KeyboardDevice[0]);
			stl::write_vfunc<0x1, Mouse_Initialize>(RE::VTABLE_BSWin32MouseDevice[0]);
			stl::write_vfunc<0x9, Mouse_Reinitialize>(RE::VTABLE_BSWin32MouseDevice[0]);
		}

		/** @brief The user chose the window: Windows treats it as any other from now on. Window thread. */
		void LeaveBackground(HWND a_window)
		{
			if (Get().background.exchange(false, std::memory_order_acq_rel))
				SetWindowLongPtrW(a_window, GWL_EXSTYLE, GetWindowLongPtrW(a_window, GWL_EXSTYLE) & ~WindowCursor().addedStyle);
		}

		/** @brief The window has the focus: the callers' cursor state applies. Window thread. */
		void Gained(HWND a_window)
		{
			auto& shared = Get();
			auto& cursor = WindowCursor();
			shared.hadFocus.store(true, std::memory_order_release);
			LeaveBackground(a_window);
			LearnCount();
			ApplyCount();
			if (std::exchange(cursor.replaced, false))
				g_setCursor(cursor.wanted);
		}

		void Lost(HWND a_window)
		{
			ReleaseIfUnfocused();
			ApplyCount();
			if (std::exchange(WindowCursor().captured, false) && GetCapture() == a_window)
				ReleaseCapture();
		}
	}

	void Install()
	{
		InstallDeviceHooks();
		Get().background.store(Switches::On("CS_WINDOW_BACKGROUND"), std::memory_order_release);
		const HMODULE user = GetModuleHandleW(L"user32.dll");
		LONG result = user ? DetourTransactionBegin() : ERROR_MOD_NOT_FOUND;
		if (result == NO_ERROR) {
			DetourUpdateThread(GetCurrentThread());
			const auto attach = [&](auto& a_real, auto a_hook, const char* a_name) {
				a_real = reinterpret_cast<std::remove_reference_t<decltype(a_real)>>(GetProcAddress(user, a_name));
				if (result == NO_ERROR)
					result = a_real ? DetourAttach(reinterpret_cast<PVOID*>(&a_real), reinterpret_cast<PVOID>(a_hook)) : ERROR_PROC_NOT_FOUND;
			};
			attach(g_clipCursor, Util::kRealigned<&ClipCursorHook>, "ClipCursor");
			attach(g_setCursorPos, Util::kRealigned<&SetCursorPosHook>, "SetCursorPos");
			attach(g_showCursor, Util::kRealigned<&ShowCursorHook>, "ShowCursor");
			attach(g_setCursor, Util::kRealigned<&SetCursorHook>, "SetCursor");
			attach(g_setCapture, Util::kRealigned<&SetCaptureHook>, "SetCapture");
			attach(g_setForegroundWindow, Util::kRealigned<&SetForegroundWindowHook>, "SetForegroundWindow");
			attach(g_setActiveWindow, Util::kRealigned<&SetActiveWindowHook>, "SetActiveWindow");
			attach(g_setFocus, Util::kRealigned<&SetFocusHook>, "SetFocus");
			attach(g_bringWindowToTop, Util::kRealigned<&BringWindowToTopHook>, "BringWindowToTop");
			attach(g_showWindow, Util::kRealigned<&ShowWindowHook>, "ShowWindow");
			attach(g_setWindowPos, Util::kRealigned<&SetWindowPosHook>, "SetWindowPos");
			// The functions keep their plain addresses when the transaction is given up.
			if (result == NO_ERROR)
				result = DetourTransactionCommit();
			else
				DetourTransactionAbort();
		}
		if (result == NO_ERROR)
			logger::info("[Cursor] the game acts on the cursor only while its window has the focus{}",
				Get().background.load(std::memory_order_acquire) ? "; CS_WINDOW_BACKGROUND=1: the window opens behind the others" : "");
		else
			logger::error("[Cursor] the cursor functions could not be detoured (error {}): other code can act on the cursor while the game is unfocused", result);
	}

	std::optional<LRESULT> HandleMessage(HWND a_window, UINT a_message, WPARAM a_wParam, LPARAM a_lParam)
	{
		auto& shared = Get();
		// Without the detours the functions behind this are not there to call.
		if (!g_clipCursor)
			return std::nullopt;
		const bool background = shared.background.load(std::memory_order_acquire);
		switch (a_message) {
		case WM_NCCREATE:
			shared.thread.store(GetCurrentThreadId(), std::memory_order_release);
			shared.window.store(a_window, std::memory_order_release);
			if (background) {
				const auto style = GetWindowLongPtrW(a_window, GWL_EXSTYLE);
				WindowCursor().addedStyle = kBackgroundStyle & ~style;
				SetWindowLongPtrW(a_window, GWL_EXSTYLE, style | kBackgroundStyle);
			}
			break;
		case WM_NCDESTROY:
			if (shared.window.load(std::memory_order_acquire) == a_window)
				shared.window.store(nullptr, std::memory_order_release);
			break;
		case WM_ENTERSIZEMOVE:
		case WM_EXITSIZEMOVE:
			shared.sizing.store(a_message == WM_ENTERSIZEMOVE, std::memory_order_release);
			break;
		case WM_ENTERMENULOOP:
		case WM_EXITMENULOOP:
			shared.menu.store(a_message == WM_ENTERMENULOOP, std::memory_order_release);
			break;
		case WM_STYLECHANGING:
			if (background && static_cast<int>(a_wParam) == GWL_EXSTYLE)
				reinterpret_cast<STYLESTRUCT*>(a_lParam)->styleNew |= static_cast<DWORD>(kBackgroundStyle);
			break;
		case WM_MOUSEACTIVATE:
			// A click on a window that asked not to be handed the focus makes it active within the game only. Taking the foreground
			// first makes this an ordinary activation, whose messages the game's other handlers get while the window has the focus.
			if (background && !Focused()) {
				LeaveBackground(a_window);
				TakeForeground();
				return MA_ACTIVATE;
			}
			break;
		case WM_NCACTIVATE:
		case WM_ACTIVATE:
		case WM_ACTIVATEAPP:
		case WM_SETFOCUS:
		case WM_KILLFOCUS:
			if (Focused())
				Gained(a_window);
			else
				Lost(a_window);
			break;
		case WM_SETCURSOR:
			// The engine's window class has no cursor of its own to show.
			if (reinterpret_cast<HWND>(a_wParam) == a_window && LOWORD(a_lParam) == HTCLIENT && !Focused()) {
				ApplyCount();
				auto& cursor = WindowCursor();
				const HCURSOR before = g_setCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));  // IDC_ARROW
				if (!std::exchange(cursor.replaced, true))
					cursor.wanted = before;
				return TRUE;
			}
			break;
		default:
			break;
		}
		return std::nullopt;
	}

	void ReleaseIfUnfocused()
	{
		auto& shared = Get();
		std::scoped_lock lock(shared.mutex);
		if (!shared.confined || Focused())
			return;
		shared.confined = false;
		RECT current{};
		if (GetClipCursor(&current) && EqualRect(&current, &shared.clip))
			g_clipCursor(nullptr);
	}

	bool Hidden()
	{
		return Get().hidden.load(std::memory_order_acquire);
	}

	bool InWindowLoop()
	{
		return Get().sizing.load(std::memory_order_acquire) || Get().menu.load(std::memory_order_acquire);
	}

	bool TakeForeground()
	{
		const HWND window = Get().window.load(std::memory_order_acquire);
		return window && (g_setForegroundWindow ? g_setForegroundWindow : &::SetForegroundWindow)(window);
	}
}
