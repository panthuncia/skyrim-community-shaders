#include "DxvkLoader.h"

#include "EnginePorts/Tripwire/Tripwire.h"
#include "Utils/FileSystem.h"
#include "Utils/Logging.h"

#include <filesystem>

namespace DxvkLoader
{
	namespace
	{
		/** @brief DXVK's foreign object resolver: the DXVK object a Tripwire handle wraps, null for a native one. Any thread. */
		IUnknown* __stdcall ResolveForeignObject(IUnknown* a_object)
		{
			return RenderGraph::Engine::Tripwire::UnwrapObject(a_object);
		}

		std::string ModuleNameAt(const void* a_address)
		{
			HMODULE owner = nullptr;
			if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(a_address), &owner))
				return "<no module>";
			wchar_t buf[MAX_PATH]{};
			const DWORD n = ::GetModuleFileNameW(owner, buf, MAX_PATH);
			return n ? Util::PathHelpers::ToUtf8(std::filesystem::path(std::wstring(buf, n)).filename()) : "<unknown module>";
		}

		/**
		 * @brief An export's address read from the module's own export table, not through GetProcAddress.
		 *
		 * Capture tools that hook D3D11 (RenderDoc, loaded in-process by the RenderDoc feature) hook
		 * GetProcAddress too, and match the libraries they hook by name substring: `dxvk_d3d11.dll` counts
		 * as `d3d11.dll` and `dxvk_dxgi.dll` as `dxgi.dll`. GetProcAddress on the DXVK DLLs then returns the
		 * tool's own entry point, which forwards to the *system* runtime, and the call fails later on whatever
		 * only DXVK supports. The export table is data in the mapped image and cannot be redirected. A mismatch with GetProcAddress
		 * is logged with the module that answered, so an interposer is named in the log instead of guessed.
		 */
		FARPROC ResolveExport(HMODULE a_module, const char* a_name)
		{
			const auto base = reinterpret_cast<const std::byte*>(a_module);
			const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];

			FARPROC direct = nullptr;
			if (dir.VirtualAddress && dir.Size) {
				const auto exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
				const auto names = reinterpret_cast<const DWORD*>(base + exports->AddressOfNames);
				const auto ordinals = reinterpret_cast<const WORD*>(base + exports->AddressOfNameOrdinals);
				const auto functions = reinterpret_cast<const DWORD*>(base + exports->AddressOfFunctions);
				for (DWORD i = 0; i < exports->NumberOfNames; ++i) {
					if (std::strcmp(reinterpret_cast<const char*>(base + names[i]), a_name) != 0)
						continue;
					const DWORD rva = functions[ordinals[i]];
					// A forwarder's RVA points at a "dll.function" string inside the export directory.
					if (rva < dir.VirtualAddress || rva >= dir.VirtualAddress + dir.Size)
						direct = reinterpret_cast<FARPROC>(const_cast<std::byte*>(base + rva));
					break;
				}
			}

			const FARPROC viaLoader = ::GetProcAddress(a_module, a_name);
			if (!direct)
				return viaLoader;
			if (viaLoader != direct)
				logger::warn("[DXVK] GetProcAddress({}) is interposed: it returns {} in {} instead of DXVK's {}; calling DXVK directly",
					a_name, reinterpret_cast<const void*>(viaLoader), viaLoader ? ModuleNameAt(reinterpret_cast<const void*>(viaLoader)) : "<null>", reinterpret_cast<const void*>(direct));
			return direct;
		}
	}

	// Resolve relative to the plugin for mod-manager VFS compatibility.
	std::filesystem::path GetRuntimeDir()
	{
		HMODULE self = nullptr;
		if (!::GetModuleHandleExW(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&GetRuntimeDir),
				&self)) {
			return {};
		}
		wchar_t buf[MAX_PATH]{};
		const DWORD n = ::GetModuleFileNameW(self, buf, MAX_PATH);
		if (n == 0 || n >= MAX_PATH) {
			return {};
		}
		return std::filesystem::path(buf).parent_path() / L"CommunityShaders" / L"bin";
	}

	HMODULE LoadForForeignDraws()
	{
		static const HMODULE s_module = []() -> HMODULE {
			const auto dir = GetRuntimeDir();
			if (dir.empty()) {
				logger::error("[DXVK] other plugins' device: the plugin directory is unknown, so DXVK is not loaded");
				return nullptr;
			}
			if (const auto logDir = logger::log_directory())
				::SetEnvironmentVariableW(L"DXVK_LOG_PATH", logDir->wstring().c_str());
			// path::string() throws on a letter the ANSI code page doesn't have.
			const auto dirText = Util::PathHelpers::ToUtf8(dir);
			const auto dxgiPath = (dir / L"dxvk_dxgi.dll").wstring();
			const auto d3d11Path = (dir / L"dxvk_d3d11.dll").wstring();
			// dxvk_d3d11.dll imports dxvk_dxgi.dll by base name.
			if (!::LoadLibraryExW(dxgiPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) {
				logger::error("[DXVK] other plugins' device: dxvk_dxgi.dll did not load from '{}' (error {})", dirText, ::GetLastError());
				return nullptr;
			}
			const HMODULE module = ::LoadLibraryExW(d3d11Path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
			if (!module) {
				logger::error("[DXVK] other plugins' device: dxvk_d3d11.dll did not load from '{}' (error {})", dirText, ::GetLastError());
				return nullptr;
			}
			// A plugin that passes an engine handle to the device's contexts gets null in its place (a native handle wraps nothing).
			if (const auto resolver = reinterpret_cast<void(__stdcall*)(IUnknown * (__stdcall*)(IUnknown*))>(ResolveExport(module, "dxvkSetForeignObjectResolver")))
				resolver(&ResolveForeignObject);
			else
				logger::error("[DXVK] dxvk_d3d11.dll in '{}' has no dxvkSetForeignObjectResolver, so it is not the one this version ships: a plugin that passes it an engine object can crash", dirText);
			logger::info("[DXVK] loaded from '{}' for other plugins' D3D11 device on the native Vulkan device", dirText);
			return module;
		}();
		return s_module;
	}
}
