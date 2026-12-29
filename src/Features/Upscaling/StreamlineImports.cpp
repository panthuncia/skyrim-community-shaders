// The Streamline functions BasicRHI's D3D12 backend calls by name (slSetD3DDevice, slUpgradeInterface, slGetNativeInterface, and
// its own slInit and slShutdown, which CS never asks for). CS links no import library for sl.interposer.dll: the DLL is in CS's own
// folder, which the loader does not search, so a load-time import would keep CommunityShaders.dll from loading. These forwarders
// take each export from the interposer CS loaded (Streamline::Initialize) when they are first called.

#include <sl.h>

#include <atomic>
#include <utility>

namespace
{
	/** @brief Calls the interposer's export, which a_function keeps once it is found. */
	template <class F, class... Args>
	sl::Result Forward(std::atomic<F*>& a_function, const char* a_name, Args&&... a_args)
	{
		F* function = a_function.load(std::memory_order_acquire);
		if (!function) {
			if (const HMODULE interposer = ::GetModuleHandleW(L"sl.interposer.dll"))
				function = reinterpret_cast<F*>(::GetProcAddress(interposer, a_name));
			a_function.store(function, std::memory_order_release);
		}
		return function ? function(std::forward<Args>(a_args)...) : sl::Result::eErrorNotInitialized;
	}
}

extern "C" sl::Result slInit(const sl::Preferences& a_pref, uint64_t a_sdkVersion)
{
	static std::atomic<PFun_slInit*> s_function{ nullptr };
	return Forward(s_function, "slInit", a_pref, a_sdkVersion);
}

extern "C" sl::Result slShutdown()
{
	static std::atomic<PFun_slShutdown*> s_function{ nullptr };
	return Forward(s_function, "slShutdown");
}

extern "C" sl::Result slSetD3DDevice(void* a_device)
{
	static std::atomic<PFun_slSetD3DDevice*> s_function{ nullptr };
	return Forward(s_function, "slSetD3DDevice", a_device);
}

extern "C" sl::Result slUpgradeInterface(void** a_interface)
{
	static std::atomic<PFun_slUpgradeInterface*> s_function{ nullptr };
	return Forward(s_function, "slUpgradeInterface", a_interface);
}

extern "C" sl::Result slGetNativeInterface(void* a_proxy, void** a_native)
{
	static std::atomic<PFun_slGetNativeInterface*> s_function{ nullptr };
	return Forward(s_function, "slGetNativeInterface", a_proxy, a_native);
}
