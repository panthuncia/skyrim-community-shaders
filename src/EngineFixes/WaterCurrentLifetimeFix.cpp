#include "WaterCurrentLifetimeFix.h"

namespace
{
	struct WaterDataDelete
	{
		static void* thunk(RE::ExtraWaterData* a_this, std::uint32_t a_flags)
		{
			if (const auto* currents = a_this ? a_this->currentArray : nullptr) {
				// BGSWaterCollisionManager's list of water phantom nodes. +0x28: the next node. +0x38: the node's current array. The engine
				// adds, removes and walks these nodes without a lock, so there is none to take here. This runs where the engine destroys
				// a purged cell, on the thread that runs the game's update, which is also the one that frees the array below.
				static const auto* nodes = reinterpret_cast<const std::uintptr_t*>(REL::RelocationID(516218, 402382).address());
				for (auto node = *nodes; node; node = *reinterpret_cast<std::uintptr_t*>(node + 0x28)) {
					auto& zones = *reinterpret_cast<const void**>(node + 0x38);
					if (zones == currents)
						zones = nullptr;
				}
			}
			return func(a_this, a_flags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

EngineFix::Result WaterCurrentLifetimeFix::Install()
{
	REL::Relocation<std::uintptr_t> waterData{ RE::VTABLE_ExtraWaterData[0] };
	WaterDataDelete::func = waterData.write_vfunc(0, WaterDataDelete::thunk);
	return Result::Applied;
}
