#pragma once

// The graphics mode, worked out once at boot from the switches GraphicsAPI::ApplyAtBoot leaves (CS_ORG_NATIVE_BACKEND,
// CS_ORG_NATIVE_LOCKSTEP). Native::Active() asks whether the device exists yet.

namespace RenderGraph::Mode
{
	enum class Kind
	{
		NativeVulkan,
		NativeD3D12,
	};

	/** @brief Once, right after GraphicsAPI::ApplyAtBoot. Fatal for an unknown backend, or d3d12 in a build without it. */
	void Resolve();

	/** @brief Fatal before Resolve. Any thread. */
	Kind Current();

	const char* Name(Kind a_kind);

	/** @brief The menu's "Multithreaded engine" off: every update renders on the game thread right after its game frame, with no render
	*  thread, simulation lane or presentation interpolation. Any thread. */
	bool Lockstep();

	inline bool NativeD3D12() { return Current() == Kind::NativeD3D12; }
}
