#include "CrashDump.h"
#include "CrashDumpShared.h"
#include "HangWatchdog.h"
#include "I18n/I18n.h"
#include "Testing/Testing.h"
#include "Utils/CppException.h"
#include "Utils/FileSystem.h"
#include "Utils/Switches.h"

// The dumps are written out of process, by CommunityShadersCrashDump.exe beside this DLL (tools/crash-dump-helper). MiniDumpWriteDump
// suspends every other thread and then allocates from the process heap and takes loader locks: called in here, a thread suspended
// while holding the heap's lock would hang the game in the dump. The crash handler writes the faulting thread and its exception
// pointers into a shared section (CrashDumpShared.h), signals the helper and waits for it.

#include <array>
#include <csignal>
#include <cstring>
#include <mutex>
#include <thread>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace CrashDump
{
	namespace
	{
		struct Helper
		{
			HANDLE request = nullptr;
			HANDLE done = nullptr;
			HANDLE process = nullptr;
			Shared* shared = nullptr;
		};
		Helper helper;

		// A hang request in flight: the crash path waits for it before it uses the section.
		std::atomic<bool> hangBusy{ false };
		std::mutex hangMutex;

		// How long the faulting thread waits for the helper's dump before the exception goes on.
		constexpr DWORD kCrashDumpWaitMs = 120000;

		// First-chance faults logged per session; a game or driver that probes memory in a loop would flood the log otherwise.
		constexpr std::uint32_t kFirstChanceLogLimit = 16;

		// The thread whose unhandled exception is being handled, 0 for none, and how long another thread's waits for it.
		std::atomic<DWORD> crashingThread{ 0 };
		constexpr DWORD kOtherCrashWaitMs = 60000;

		// The session's first-chance dump (DumpsAtFirstChance): asked for once, of this thread's fault at this address.
		std::atomic<bool> firstChanceDumped{ false };
		std::atomic<DWORD> firstChanceThread{ 0 };
		std::atomic<const void*> firstChanceAddress{ nullptr };

		// Set by the first unhandled exception. Later ones only go on to the other filters.
		std::atomic<bool> unhandledReported{ false };

		// The thread whose crash dump is being written, 0 for none: another's waits for it.
		std::atomic<DWORD> dumpingThread{ 0 };

		// The SIGABRT handler that was installed before ours.
		void(__cdecl* previousAbort)(int) = SIG_DFL;

		// The unhandled exception filter that was installed before ours; ours calls it after the dump.
		LPTOP_LEVEL_EXCEPTION_FILTER previousFilter = nullptr;

		// The filter that had replaced ours by KeepFilter. It may chain to ours, which then goes on to previousFilter.
		std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> laterFilter{ nullptr };

		bool IsFault(DWORD a_code)
		{
			return a_code == EXCEPTION_ACCESS_VIOLATION || a_code == EXCEPTION_ILLEGAL_INSTRUCTION || a_code == EXCEPTION_STACK_OVERFLOW ||
			       a_code == EXCEPTION_INT_DIVIDE_BY_ZERO;
		}

		/**
		 * @brief Whether a fault at this address is dumped at first chance: one in the DLLs of other plugins' D3D11 device (DXVK), in ntdll or in
		 * Engine Fixes. None has a __try that expects it. A fault in ntdll is almost always a corrupt heap, which ends the process by fail-fast with no unhandled
		 * filter. Engine Fixes routes the game's heap to its tbbmalloc, so a fault there is a corrupt game heap; a crash logger's filter
		 * that runs first then often faults or hangs on that heap while it symbolizes, and the unhandled filter never comes.
		 */
		bool DumpsAtFirstChance(const void* a_address)
		{
			HMODULE module = nullptr;
			if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(a_address), &module) ||
				!module)
				return false;
			return module == GetModuleHandleA("dxvk_d3d11.dll") || module == GetModuleHandleA("dxvk_dxgi.dll") || module == GetModuleHandleA("ntdll.dll") ||
			       module == GetModuleHandleA("EngineFixes.dll");
		}

		/** @brief The file name of the module an address is in. */
		std::string ModuleOf(const void* a_address)
		{
			HMODULE module = nullptr;
			char path[MAX_PATH]{};
			if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(a_address), &module) ||
				!GetModuleFileNameA(module, path, MAX_PATH))
				return "no module";
			const char* slash = std::strrchr(path, '\\');
			return slash ? slash + 1 : path;
		}

		/** @brief Walks a faulting thread's stack for functions of both NVIDIA's Vulkan driver and DXGI. Nothing here has a destructor: a fault ends it. */
		__declspec(noinline) bool WalkPresentStack(const CONTEXT& a_context)
		{
			CONTEXT walk = a_context;
			bool driver = false, dxgi = false;
			for (int frame = 0; frame < 96 && walk.Rip && !(driver && dxgi); ++frame) {
				DWORD64 base = 0;
				auto* function = RtlLookupFunctionEntry(walk.Rip, &base, nullptr);
				// A hook's trampoline is in no module, and a wrapper's dxgi.dll counts like Windows' own.
				HMODULE module = nullptr;
				char path[MAX_PATH]{};
				if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(walk.Rip), &module) &&
					GetModuleFileNameA(module, path, MAX_PATH)) {
					const char* slash = std::strrchr(path, '\\');
					const char* file = slash ? slash + 1 : path;
					driver = driver || _stricmp(file, "nvoglv64.dll") == 0;
					dxgi = dxgi || _stricmp(file, "dxgi.dll") == 0;
				}
				if (function) {
					void* handlerData = nullptr;
					DWORD64 establisher = 0;
					RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, walk.Rip, function, &walk, &handlerData, &establisher, nullptr);
				} else {
					walk.Rip = *reinterpret_cast<const volatile DWORD64*>(walk.Rsp);
					walk.Rsp += sizeof(DWORD64);
				}
			}
			return driver && dxgi;
		}

		// This thread is in GuardedWalk: a fault in it is the walk's own, and OnFirstChance leaves it alone.
		thread_local bool t_walking = false;

		/** @brief Whether the fault is in a present that NVIDIA's Vulkan driver makes through DXGI. A broken stack counts as no. */
		bool InDriverPresent(const CONTEXT& a_context)
		{
			struct Walk
			{
				const CONTEXT& context;
				bool found;
			} walk{ a_context, false };
			const bool whole = GuardedWalk([](void* a_data) {
				auto& data = *static_cast<Walk*>(a_data);
				data.found = WalkPresentStack(data.context);
			},
				&walk);
			return whole && walk.found;
		}

		// The stacks logged for faults in this DLL, and what one takes at most.
		constexpr std::uint32_t kStackLimit = 8;
		constexpr std::size_t kStackFrames = 24;

		struct StackFrame
		{
			std::uintptr_t base = 0;    // of the image, 0 outside every image (a hook's trampoline)
			std::uintptr_t offset = 0;  // from base
			char module[32]{};
		};
		struct FaultStack
		{
			const CONTEXT* context = nullptr;
			std::array<StackFrame, kStackFrames> frames;
			std::size_t count = 0;
		};

		/** @brief The base of the image a_address is in, or 0. It asks the system and not the loader, whose lock another thread may hold. */
		std::uintptr_t ImageOf(std::uintptr_t a_address)
		{
			MEMORY_BASIC_INFORMATION info{};
			if (!VirtualQuery(reinterpret_cast<LPCVOID>(a_address), &info, sizeof(info)) || info.State != MEM_COMMIT || info.Type != MEM_IMAGE)
				return 0;
			return reinterpret_cast<std::uintptr_t>(info.AllocationBase);
		}

		/** @brief An image's name from its own export table, empty for one with none. */
		void NameImage(std::uintptr_t a_base, char (&a_out)[32])
		{
			const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(a_base);
			const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(a_base + dos->e_lfanew);
			const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
			if (!directory.VirtualAddress || !directory.Size)
				return;
			const auto* name = reinterpret_cast<const char*>(a_base + reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(a_base + directory.VirtualAddress)->Name);
			for (std::size_t at = 0; at + 1 < sizeof(a_out) && name[at] > ' ' && name[at] <= '~'; ++at)
				a_out[at] = name[at];
		}

		/** @brief GuardedWalk's: the faulting thread's frames, the fault's own first. No allocation and no loader call. What it has when a fault ends it stays. */
		void WalkFaultStack(void* a_data)
		{
			auto& stack = *static_cast<FaultStack*>(a_data);
			CONTEXT walk = *stack.context;
			while (walk.Rip && stack.count < stack.frames.size()) {
				auto& frame = stack.frames[stack.count];
				frame.base = ImageOf(walk.Rip);
				frame.offset = walk.Rip - frame.base;
				++stack.count;
				if (frame.base)
					NameImage(frame.base, frame.module);
				DWORD64 base = 0;
				if (auto* function = RtlLookupFunctionEntry(walk.Rip, &base, nullptr)) {
					void* handlerData = nullptr;
					DWORD64 establisher = 0;
					RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, walk.Rip, function, &walk, &handlerData, &establisher, nullptr);
				} else {
					walk.Rip = *reinterpret_cast<const volatile DWORD64*>(walk.Rsp);
					walk.Rsp += sizeof(DWORD64);
				}
			}
		}

		/**
		 * @brief The callers of a fault in this DLL, as module+offset, so a report names the hook and the plugin that led to it. The text is made on
		 * the stack, in lines short enough for the logger's own buffer. Called after the fault's own line, so the logger is known to work here.
		 */
		void LogFaultStack(const EXCEPTION_POINTERS& a_exception)
		{
			const auto self = reinterpret_cast<std::uintptr_t>(&__ImageBase);
			if (!a_exception.ContextRecord || ImageOf(reinterpret_cast<std::uintptr_t>(a_exception.ExceptionRecord->ExceptionAddress)) != self)
				return;
			static std::atomic<std::uint32_t> logged{ 0 };
			if (logged.fetch_add(1, std::memory_order_relaxed) >= kStackLimit)
				return;
			FaultStack stack{ .context = a_exception.ContextRecord };
			(void)GuardedWalk(&WalkFaultStack, &stack);
			const auto game = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
			constexpr std::size_t kPerLine = 3;
			for (std::size_t first = 0; first < stack.count; first += kPerLine) {
				char line[192];
				char* to = line;
				const auto room = [&] { return static_cast<std::size_t>(std::end(line) - to); };
				to = fmt::format_to_n(to, room(), "[CRASH] stack {}:", first).out;
				for (std::size_t at = first; at < (std::min)(first + kPerLine, stack.count); ++at) {
					const auto& frame = stack.frames[at];
					const char* const name = frame.base == game ? "game" : static_cast<const char*>(frame.module);
					if (*name)
						to = fmt::format_to_n(to, room(), " {}+{:#x}", name, frame.offset).out;
					else
						to = fmt::format_to_n(to, room(), " {:#x}+{:#x}", frame.base, frame.offset).out;
				}
				spdlog::default_logger_raw()->log(spdlog::level::warn, spdlog::string_view_t(line, static_cast<std::size_t>(to - line)));
			}
		}

		/**
		 * @brief Logs what a player can try when a fault is in the driver's present, where other programs hook in. It runs at first chance
		 * because the first presents come before KeepFilter: a crash logger's filter may take such a crash without calling OnUnhandled.
		 */
		void LogPresentAdvice(const EXCEPTION_POINTERS& a_exception)
		{
			static std::atomic<bool> logged{ false };
			if (!a_exception.ContextRecord || !GetModuleHandleW(L"nvoglv64.dll") || !InDriverPresent(*a_exception.ContextRecord) || logged.exchange(true))
				return;
			logger::warn("[CRASH] the fault is in a present of NVIDIA's driver, which goes through DXGI. {}",
				T("ui.crash.nvidia_present",
					"The cause is not known. If Skyrim closed here, these are worth trying, one at a time:\n"
					"- If the game folder has a dxgi.dll (ReShade and similar tools add one), rename it.\n"
					"- Turn off overlays, such as those of Steam, Discord and RivaTuner.\n"
					"- In the NVIDIA Control Panel, set \"Vulkan/OpenGL present method\" to \"Prefer native\"."));
		}

		/** @brief The faulting code as module+offset, and an access violation's kind and address, for the log. */
		std::string Describe(const EXCEPTION_RECORD& a_record)
		{
			const auto* address = a_record.ExceptionAddress;
			HMODULE module = nullptr;
			char moduleName[MAX_PATH] = "no module";
			if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &module) &&
				module) {
				char path[MAX_PATH]{};
				if (GetModuleFileNameA(module, path, MAX_PATH)) {
					const char* slash = std::strrchr(path, '\\');
					strncpy_s(moduleName, slash ? slash + 1 : path, _TRUNCATE);
				}
			}
			const auto offset = module ? reinterpret_cast<std::uintptr_t>(address) - reinterpret_cast<std::uintptr_t>(module) : 0;
			// ExceptionInformation[0] of an access violation: 0 read, 1 write, 8 execute.
			std::string access;
			if (a_record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && a_record.NumberParameters >= 2) {
				const auto kind = a_record.ExceptionInformation[0];
				const char* verb = "reading";
				if (kind == 8)
					verb = "executing";
				else if (kind == 1)
					verb = "writing";
				access = fmt::format(", {} {:#x}", verb, a_record.ExceptionInformation[1]);
			}
			return fmt::format("{:#x} at {} ({}+{:#x}{}) on thread {}", a_record.ExceptionCode, fmt::ptr(address), moduleName, offset, access,
				GetCurrentThreadId());
		}

		/** @brief For a C++ exception, its type and message, which its code and address don't tell. Empty for another one. */
		std::string DescribeCpp(const EXCEPTION_RECORD& a_record)
		{
			if (a_record.ExceptionCode != Util::CppException::kCode)
				return {};
			struct Reading
			{
				const EXCEPTION_RECORD& record;
				Util::CppException::Text text;
			} reading{ a_record, {} };
			const bool whole = GuardedWalk([](void* a_data) {
				auto& data = *static_cast<Reading*>(a_data);
				Util::CppException::Describe(data.record, data.text);
			},
				&reading);
			if (!whole)
				return ". A C++ exception whose message can't be read";
			return fmt::format(". C++ exception {}: {}", reading.text.type, *reading.text.what ? reading.text.what : "it has no message");
		}

		void WriteCrashDump(EXCEPTION_POINTERS* a_exception);

		/**
		 * @brief First chance: a vectored handler runs before the frame handlers of the code that raised the exception, so a handler
		 * further down may still catch it (a driver's probe, a __try). It logs, and dumps only a fault that DumpsAtFirstChance
		 * names. The fault that ends the process is dumped by OnUnhandled, over the dump of a fault that was caught.
		 */
		LONG CALLBACK OnFirstChance(EXCEPTION_POINTERS* a_exception)
		{
			if (!a_exception || !a_exception->ExceptionRecord || t_walking)
				return EXCEPTION_CONTINUE_SEARCH;
			const DWORD code = a_exception->ExceptionRecord->ExceptionCode;
			// Ignore the benign codes the game raises constantly (C++ EH, debugger notifications). A stack overflow has no stack
			// left to format a line on; the unhandled path dumps it.
			if (!IsFault(code) || code == EXCEPTION_STACK_OVERFLOW)
				return EXCEPTION_CONTINUE_SEARCH;

			// The process can end by fail-fast after such a fault, which skips the unhandled filter, so the dump is written now. It comes
			// before any line: the heap may be corrupt, and a line allocates.
			if (helper.shared && !firstChanceDumped.load(std::memory_order_acquire) && !unhandledReported.load(std::memory_order_acquire) &&
				DumpsAtFirstChance(a_exception->ExceptionRecord->ExceptionAddress) && !firstChanceDumped.exchange(true)) {
				firstChanceAddress.store(a_exception->ExceptionRecord->ExceptionAddress, std::memory_order_relaxed);
				firstChanceThread.store(GetCurrentThreadId(), std::memory_order_release);
				WriteCrashDump(a_exception);
			}

			static std::atomic<std::uint32_t> logged{ 0 };
			const auto index = logged.fetch_add(1, std::memory_order_relaxed);
			if (index >= kFirstChanceLogLimit)
				return EXCEPTION_CONTINUE_SEARCH;
			logger::warn("[CRASH] first-chance exception {}; a handler may still catch it{}", Describe(*a_exception->ExceptionRecord),
				index + 1 == kFirstChanceLogLimit ? " (later first-chance faults are not logged)" : "");
			spdlog::default_logger()->flush();
			LogFaultStack(*a_exception);
			LogPresentAdvice(*a_exception);
			spdlog::default_logger()->flush();
			return EXCEPTION_CONTINUE_SEARCH;
		}

		/**
		 * @brief Signals the request the section holds and waits for its answer, or for the helper's end (a program may have closed it). An
		 * answer to an earlier request, given up on, is passed over.
		 */
		bool Ask(DWORD a_timeoutMs)
		{
			const auto number = ++helper.shared->request;
			ResetEvent(helper.done);
			SetEvent(helper.request);
			const auto end = GetTickCount64() + a_timeoutMs;
			const HANDLE either[]{ helper.done, helper.process };
			for (auto now = GetTickCount64(); now < end; now = GetTickCount64()) {
				if (WaitForMultipleObjects(2, either, FALSE, static_cast<DWORD>(end - now)) != WAIT_OBJECT_0)
					return false;
				ResetEvent(helper.done);
				if (helper.shared->answered == number)
					return true;
			}
			return false;
		}

		/** @brief Asks the helper for the crash dump and waits for it. Calls nothing that needs much stack before the request. */
		void WriteCrashDump(EXCEPTION_POINTERS* a_exception)
		{
			// Another thread's crash dump being written holds the section, and so does a hang dump. The helper answers them first.
			const DWORD self = GetCurrentThreadId();
			DWORD none = 0;
			for (DWORD waited = 0; !dumpingThread.compare_exchange_strong(none, self) && none != self && waited < kCrashDumpWaitMs; waited += 50) {
				Sleep(50);
				none = 0;
			}
			for (DWORD waited = 0; hangBusy.load(std::memory_order_acquire) && waited < kCrashDumpWaitMs; waited += 50)
				Sleep(50);
			helper.shared->threadId = self;
			helper.shared->kind = RequestKind::kCrash;
			helper.shared->exceptionPointers = reinterpret_cast<std::uintptr_t>(a_exception);
			const bool answered = Ask(kCrashDumpWaitMs);
			const auto written = helper.shared->written;
			const auto bytes = helper.shared->bytes;
			const auto error = helper.shared->error;
			dumpingThread.store(0);
			if (!answered && WaitForSingleObject(helper.process, 0) == WAIT_OBJECT_0)
				logger::critical("[CRASH] no crash dump: another program ended the crash dump helper");
			else if (!answered)
				logger::critical("[CRASH] the crash dump helper did not answer within {} s", kCrashDumpWaitMs / 1000);
			else if (written)
				logger::critical("[CRASH] wrote CommunityShaders.dmp ({} KB)", bytes / 1024);
			else
				logger::critical("[CRASH] CommunityShaders.dmp could not be written (error {})", error);
			spdlog::default_logger()->flush();
		}

		/**
		 * @brief Last chance: no frame handler took the exception, so the process is ending. Writes the session's crash dump for this
		 * fault, then hands the exception to the filter installed before this one (a crash logger, the CRT's).
		 */
		LONG WINAPI OnUnhandled(EXCEPTION_POINTERS* a_exception)
		{
			// A corrupt heap often faults two threads close together. Going on would end the process under the first one's dump and crash log.
			const DWORD self = GetCurrentThreadId();
			DWORD first = 0;
			for (DWORD waited = 0; !crashingThread.compare_exchange_strong(first, self) && first != self && waited < kOtherCrashWaitMs; waited += 50) {
				Sleep(50);
				first = 0;
			}
			// The frames stop because of the crash, so they are not a hang.
			HangWatchdog::Ignore();
			if (a_exception && a_exception->ExceptionRecord && !unhandledReported.exchange(true)) {
				const auto& record = *a_exception->ExceptionRecord;
				const bool overflow = record.ExceptionCode == EXCEPTION_STACK_OVERFLOW;
				// A test run's status first (best effort): the dump can take a while, and the harness may end the process.
				if (!overflow)
					Testing::ReportCrash(static_cast<std::uint32_t>(record.ExceptionCode), record.ExceptionAddress);
				// The dump before any line: a line allocates, and the heap may be corrupt or the stack used up. A fault dumped at first
				// chance has its dump, unless that one was caught and this is another.
				const bool dumped = firstChanceThread.load(std::memory_order_acquire) == self && firstChanceAddress.load(std::memory_order_relaxed) == record.ExceptionAddress;
				if (helper.shared && !dumped)
					WriteCrashDump(a_exception);
				if (overflow)
					logger::critical("[CRASH] unhandled stack overflow on thread {}", self);
				else
					logger::critical("[CRASH] unhandled exception {}{}{}", Describe(record), DescribeCpp(record), helper.shared ? "" : ". No dump: the helper is not running");
				spdlog::default_logger()->flush();
			}
			static std::atomic<bool> passedOn{ false };
			LONG result = EXCEPTION_CONTINUE_SEARCH;
			if (const auto later = laterFilter.load(std::memory_order_acquire); later && !passedOn.exchange(true))
				result = later(a_exception);
			else if (previousFilter)
				result = previousFilter(a_exception);
			// Reached with the process alive when a filter had the thread go on.
			if (result == EXCEPTION_CONTINUE_EXECUTION)
				crashingThread.store(0);
			return result;
		}

		/**
		 * @brief abort, which std::terminate and a pure virtual call end in, closes the process by fail-fast with no unhandled filter.
		 * It is reported like an unhandled exception, of this thread as it stands.
		 */
		void __cdecl OnAbort(int a_signal)
		{
			CONTEXT context{};
			RtlCaptureContext(&context);
			EXCEPTION_RECORD record{};
			record.ExceptionCode = static_cast<DWORD>(STATUS_FATAL_APP_EXIT);
			record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
			record.ExceptionAddress = _ReturnAddress();
			EXCEPTION_POINTERS pointers{ &record, &context };
			OnUnhandled(&pointers);
			if (previousAbort != SIG_DFL && previousAbort != SIG_IGN && previousAbort != SIG_ERR)
				previousAbort(a_signal);
		}

		void StartHelper()
		{
			HMODULE module = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&StartHelper), &module);
			wchar_t modulePath[MAX_PATH]{};
			GetModuleFileNameW(module, modulePath, MAX_PATH);
			const auto exe = std::filesystem::path{ modulePath }.parent_path() / L"CommunityShadersCrashDump.exe";
			wchar_t gamePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, gamePath, MAX_PATH);
			const auto dump = std::filesystem::path{ gamePath }.parent_path() / L"CommunityShaders.dmp";
			if (!std::filesystem::exists(exe)) {
				logger::warn("[CRASH] {} is missing: crashes and hangs write no dump", Util::PathHelpers::ToUtf8(exe));
				return;
			}

			SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
			winrt::handle process;
			DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), process.put(),
				PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE | SYNCHRONIZE, TRUE, 0);
			winrt::handle request{ CreateEventW(&inherit, TRUE, FALSE, nullptr) };
			winrt::handle done{ CreateEventW(&inherit, TRUE, FALSE, nullptr) };
			winrt::handle section{ CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(Shared), nullptr) };
			auto* shared = section ? static_cast<Shared*>(MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, sizeof(Shared))) : nullptr;
			if (!process || !request || !done || !shared) {
				logger::warn("[CRASH] the crash dump helper's handles could not be made (error {}): crashes and hangs write no dump", GetLastError());
				return;
			}

			// The helper inherits these four handles only, not every inheritable handle of the game.
			HANDLE inherited[4]{ process.get(), request.get(), done.get(), section.get() };
			SIZE_T attributeBytes = 0;
			InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
			std::vector<std::byte> attributeStorage(attributeBytes);
			auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeStorage.data());
			InitializeProcThreadAttributeList(attributes, 1, 0, &attributeBytes);
			UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr);
			STARTUPINFOEXW startup{};
			startup.StartupInfo.cb = sizeof(startup);
			startup.lpAttributeList = attributes;
			std::wstring command = std::format(L"\"{}\" {} {} {} {} \"{}\"", exe.wstring(),
				reinterpret_cast<std::uintptr_t>(process.get()), reinterpret_cast<std::uintptr_t>(request.get()), reinterpret_cast<std::uintptr_t>(done.get()),
				reinterpret_cast<std::uintptr_t>(section.get()), dump.wstring());
			PROCESS_INFORMATION info{};
			const BOOL started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
				CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo, &info);
			const DWORD startError = GetLastError();
			DeleteProcThreadAttributeList(attributes);
			if (!started) {
				UnmapViewOfFile(shared);
				logger::warn("[CRASH] {} could not be started (error {}): crashes and hangs write no dump", Util::PathHelpers::ToUtf8(exe), startError);
				return;
			}
			CloseHandle(info.hThread);
			// A program that another plugin starts with inherited handles must not get these: it would keep the game's process object alive.
			SetHandleInformation(request.get(), HANDLE_FLAG_INHERIT, 0);
			SetHandleInformation(done.get(), HANDLE_FLAG_INHERIT, 0);
			helper = { request.detach(), done.detach(), info.hProcess, shared };
			logger::info("[CRASH] crash dumps are written by {} (pid {}) to {}", exe.filename().string(), info.dwProcessId, Util::PathHelpers::ToUtf8(dump));
		}

#if !defined(CS_RELEASE_PROFILE)
		/** @brief A read of a bad address inside ntdll that is caught, as another plugin's might be. */
		__declspec(noinline) void TestCaughtFault()
		{
			using Compare = SIZE_T(NTAPI*)(const void*, const void*, SIZE_T);
			const auto compare = reinterpret_cast<Compare>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlCompareMemory"));
			const char bytes[16]{};
			__try {
				if (compare)
					compare(bytes, reinterpret_cast<const void*>(std::uintptr_t{ 16 }), sizeof(bytes));
			} __except (EXCEPTION_EXECUTE_HANDLER) {
			}
		}
#endif

		/** @brief Any thread, after CommunityShaders.env was read. */
		void StartTestCrash()
		{
#if !defined(CS_RELEASE_PROFILE)
			// CS_TEST_CRASH=<seconds> (a development switch, not in Release builds): a worker thread faults that long after load, to
			// exercise the handler and the helper end to end. "<seconds> abort" ends through abort instead, and "<seconds> caught" catches
			// a fault in ntdll first.
			if (const auto test = Switches::Value("CS_TEST_CRASH"); !test.empty()) {
				const int seconds = std::max(1, std::atoi(test.c_str()));
				const bool aborts = test.find("abort") != std::string::npos, caught = test.find("caught") != std::string::npos;
				logger::warn("[CRASH] CS_TEST_CRASH: a deliberate {} in {} s", aborts ? "abort" : "access violation", seconds);
				std::thread([seconds, aborts, caught] {
					SetThreadDescription(GetCurrentThread(), L"CS crash test");
					std::this_thread::sleep_for(std::chrono::seconds(seconds));
					if (caught)
						TestCaughtFault();
					if (aborts)
						std::abort();
					*static_cast<volatile int*>(nullptr) = 0;
				}).detach();
			}
#endif
		}

		void CopyPath(wchar_t (&a_to)[1024], const std::filesystem::path& a_from)
		{
			wcsncpy_s(a_to, a_from.c_str(), _TRUNCATE);
		}
	}

	void Start()
	{
		StartHelper();
		AddVectoredExceptionHandler(1, &OnFirstChance);
		// A filter installed later (a crash logger) runs instead of this one unless it chains to it, as this one chains.
		previousFilter = SetUnhandledExceptionFilter(&OnUnhandled);
		previousAbort = std::signal(SIGABRT, &OnAbort);
	}

	void KeepFilter()
	{
		StartTestCrash();
		const auto current = SetUnhandledExceptionFilter(&OnUnhandled);
		if (current == &OnUnhandled)
			return;
		laterFilter.store(current, std::memory_order_release);
		logger::info("[CRASH] {} had replaced the crash handler; it is installed again and runs first",
			current ? ModuleOf(reinterpret_cast<const void*>(current)) : "something");
	}

	__declspec(noinline) bool GuardedWalk(void (*a_walk)(void*), void* a_data)
	{
		bool whole = true;
		t_walking = true;
		__try {
			a_walk(a_data);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			whole = false;
		}
		t_walking = false;
		return whole;
	}

	bool Available() { return helper.shared != nullptr; }

	HangDumpResult RequestHangDump(std::uint32_t a_threadId, const std::filesystem::path& a_dump, const std::filesystem::path& a_text, std::uint32_t a_timeoutMs,
		std::uint32_t& a_error)
	{
		a_error = 0;
		if (!helper.shared)
			return HangDumpResult::NoHelper;
		std::lock_guard lock(hangMutex);
		hangBusy.store(true, std::memory_order_release);
		helper.shared->threadId = a_threadId;
		helper.shared->kind = RequestKind::kHang;
		helper.shared->exceptionPointers = 0;
		CopyPath(helper.shared->dumpPath, a_dump);
		CopyPath(helper.shared->textPath, a_text);
		const bool answered = Ask(a_timeoutMs);
		hangBusy.store(false, std::memory_order_release);
		if (!answered)
			return HangDumpResult::NoAnswer;
		if (!helper.shared->written) {
			a_error = helper.shared->error;
			return HangDumpResult::Failed;
		}
		return HangDumpResult::Written;
	}
}
