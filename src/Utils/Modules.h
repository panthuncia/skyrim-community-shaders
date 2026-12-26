#pragma once

#include <Windows.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

/** @brief Which loaded module an address lies in, for checks and reports. Any thread. */
namespace Util
{
	/** @brief The module a_address lies in, or null. Takes no reference on it. */
	inline HMODULE ModuleAt(const void* a_address) noexcept
	{
		HMODULE module = nullptr;
		if (!::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(a_address), &module))
			return nullptr;
		return module;
	}
	inline HMODULE ModuleAt(std::uintptr_t a_address) noexcept { return ModuleAt(reinterpret_cast<const void*>(a_address)); }

	/** @brief A module's file name in UTF-8, without its folder, since a path can hold the user's name. Empty for null. */
	inline std::string ModuleFileName(HMODULE a_module)
	{
		if (!a_module)
			return {};
		std::wstring path(1024, L'\0');
		path.resize(::GetModuleFileNameW(a_module, path.data(), static_cast<DWORD>(path.size())));
		const auto file = std::filesystem::path(path).filename().u8string();
		return { file.begin(), file.end() };
	}

	/** @brief "file+0x1234" for an address in a module, else the address. */
	inline std::string ModuleOffset(std::uintptr_t a_address)
	{
		const auto module = ModuleAt(a_address);
		return module ? std::format("{}+{:#x}", ModuleFileName(module), a_address - reinterpret_cast<std::uintptr_t>(module)) : std::format("{:#x}", a_address);
	}
	inline std::string ModuleOffset(const void* a_address) { return ModuleOffset(reinterpret_cast<std::uintptr_t>(a_address)); }
}
