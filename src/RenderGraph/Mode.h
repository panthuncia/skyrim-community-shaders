#pragma once

// The graphics mode: which API the game runs on, and whether the engine is multithreaded. It is worked out once at boot (Resolve),
// from the switches GraphicsAPI::ApplyAtBoot leaves: CS_ORG_NATIVE_BACKEND and CS_ORG_NATIVE_LOCKSTEP.
// Every "which mode is this" question reads it. Native::Active() asks something else: whether the device exists yet.

namespace RenderGraph::Mode
{
	enum class Kind
	{
		NativeVulkan,  // BasicRHI's Vulkan device
		NativeD3D12,   // CS_ORG_NATIVE_BACKEND=d3d12: BasicRHI's D3D12 device
	};

	/**
	 * @brief Works the mode out from the switches and logs it. Once, at plugin load, right after GraphicsAPI::ApplyAtBoot. Fatal for
	 * a backend that is not vulkan or d3d12, or d3d12 in a build without it.
	 */
	void Resolve();

	/** @brief The mode Resolve worked out. Fatal before Resolve. Any thread. */
	Kind Current();

	const char* Name(Kind a_kind);

	/** @brief Whether CS renders on its own device, without DXVK. Every mode does. */
	constexpr bool Native() { return true; }

	/** @brief Whether the game renders on DXVK's device with the render graph beside it. No mode does. */
	constexpr bool Guest() { return false; }

	/**
	 * @brief Lockstep (CS_ORG_NATIVE_LOCKSTEP=1, the menu's "Multithreaded engine" off): every routed update renders on
	 * the game thread right after its game frame, and the game thread waits for it before the next update. No render thread, no
	 * simulation lane, no presentation interpolation. Any thread, after Resolve.
	 */
	bool Lockstep();

	inline bool NativeD3D12() { return Current() == Kind::NativeD3D12; }
}
