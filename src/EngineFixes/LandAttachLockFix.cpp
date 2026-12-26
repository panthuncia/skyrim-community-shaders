#include "LandAttachLockFix.h"
#include "Snapshot/EngineReads.h"

namespace
{
	/** @brief BGSTerrainManager's recursive lock, held by the terrain manager update from before its LOD swaps to after their drain. */
	RE::BSSpinLock& TerrainManagerLock()
	{
		static REL::Relocation<RE::BSSpinLock*> lock{ REL::RelocationID(516179, 402330) };
		return *lock.get();
	}

	/** @brief Whether a_land's cell is in TES's grid of attached cells, the cells TES::InitDistantTextureBlending walks. */
	bool InGrid(const RE::TESObjectLAND* a_land)
	{
		const auto* cell = a_land ? a_land->parentCell : nullptr;
		const auto* tes = CS_ENGINE_READ(TES, Other, RE::TES::GetSingleton());
		const auto* grid = tes ? tes->gridCells : nullptr;
		if (!cell || !grid || !grid->cells)
			return false;
		const auto end = grid->cells + grid->length * grid->length;
		return std::find(grid->cells, end, cell) != end;
	}

	struct AttachQuadMeshes
	{
		static void thunk(RE::TESObjectLAND* a_land, bool a_withCollision)
		{
			if (!InGrid(a_land)) {
				func(a_land, a_withCollision);
				return;
			}
			auto& lock = TerrainManagerLock();
			lock.Lock();
			func(a_land, a_withCollision);
			lock.Unlock();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void LandAttachLockFix::Install()
{
	stl::detour_thunk<AttachQuadMeshes>(REL::RelocationID(18334, 18750));
}
