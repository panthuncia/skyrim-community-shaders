#include "TerrainVTBake.h"

#include "EngineFixes/LandscapeSeamsFix.h"

#include <algorithm>
#include <cmath>

std::vector<std::pair<int32_t, int32_t>> TerrainVTBake::LoadedLandCells()
{
	std::vector<std::pair<int32_t, int32_t>> cells;
	const auto tes = globals::game::tes;
	if (tes && tes->gridCells) {
		const auto& gridCells = tes->gridCells;
		const int32_t length = static_cast<int32_t>(gridCells->length);
		const int32_t offsetX = tes->currentGridX - (length >> 1);
		const int32_t offsetY = tes->currentGridY - (length >> 1);
		for (int32_t y = 0; y < length; ++y) {
			for (int32_t x = 0; x < length; ++x) {
				RE::TESObjectCELL* cell = nullptr;
				if (REL::Module::IsAE() && REL::Module::IsAtLeast(SKSE::RUNTIME_SSE_1_7_99)) {
					// Skyrim 1.7 added a shared lock around the terrain-cell map lookup, as in UnifiedWater.
					static REL::Relocation<RE::BSReadWriteLock*> terrainCellMapLock{ REL::ID(564236) };
					const RE::BSReadLockGuard lock(*terrainCellMapLock);
					cell = gridCells->GetCell(x, y);
				} else {
					cell = gridCells->GetCell(x, y);
				}
				if (cell && cell->IsAttached() && cell->GetRuntimeData().cellLand)
					cells.emplace_back(x + offsetX, y + offsetY);
			}
		}
	}
	return cells;
}

void TerrainVTBake::TrackLoadedCells(TerrainVT& terrainVT, const std::vector<std::pair<int32_t, int32_t>>& a_cells)
{
	std::unordered_set<uint32_t> current;
	for (const auto& [x, y] : a_cells)
		current.insert(CellKey(x, y));
	const auto& cells = a_cells;

	const auto evict = [&](uint32_t key) {
		++terrainVT.counters.cellChanges;
		const int32_t x = static_cast<int16_t>(key & 0xFFFF);
		const int32_t y = static_cast<int16_t>(key >> 16);
		terrainVT.InvalidateWorldRect(static_cast<float>(x * kCellUnits), static_cast<float>(y * kCellUnits),
			static_cast<float>((x + 1) * kCellUnits), static_cast<float>((y + 1) * kCellUnits));
	};
	for (const auto& [x, y] : cells) {
		if (!loadedCells.contains(CellKey(x, y)))
			evict(CellKey(x, y));
	}
	for (const auto key : loadedCells) {
		if (!current.contains(key))
			evict(key);
	}
	loadedCells = std::move(current);
}

bool TerrainVTBake::PassesCoverPage(const TerrainVT::Page& page, const std::unordered_set<uint32_t>& drawnQuads) const
{
	// The border too: filter taps at the page edge read it, and the bake draws into it.
	const auto rect = page.RectWithBorder();
	for (const uint32_t cell : loadedCells) {
		const int32_t cx = static_cast<int16_t>(cell & 0xFFFF);
		const int32_t cy = static_cast<int16_t>(cell >> 16);
		for (int32_t q = 0; q < 4; ++q) {
			const int32_t qx = cx * 2 + (q & 1), qy = cy * 2 + (q >> 1);
			const double minX = qx * kQuadUnits, minY = qy * kQuadUnits;
			if (minX < rect.maxX && minX + kQuadUnits > rect.minX && minY < rect.maxY && minY + kQuadUnits > rect.minY && !drawnQuads.contains(CellKey(qx, qy)))
				return false;
		}
	}
	return true;
}

std::vector<TerrainVT::Page> TerrainVTBake::TakeGraphPages(TerrainVT& terrainVT, float2 eye, const std::vector<std::pair<int32_t, int32_t>>& landCells,
	uint64_t contentKey)
{
	if (!terrainVT.Enabled())
		return {};
	TrackLoadedCells(terrainVT, landCells);
	if (contentKey != bakedContentKey) {
		bakedContentKey = contentKey;
		terrainVT.InvalidateAll();
	}
	return terrainVT.TakeBakes(eye, [&](const TerrainVT::Page& page) { return GraphBakeOf(terrainVT, page, true) != GraphBake::Wait; });
}

void TerrainVTBake::MarkChanged(TerrainVT& terrainVT, const QuadVersions& a_before, const QuadVersions& a_now)
{
	const auto stale = [&](uint32_t a_key) {
		const float x = static_cast<int16_t>(a_key & 0xFFFF), y = static_cast<int16_t>(a_key >> 16);
		constexpr auto kSide = static_cast<float>(kQuadUnits);
		terrainVT.InvalidateWorldRect(x * kSide, y * kSide, (x + 1) * kSide, (y + 1) * kSide);
	};
	for (const auto& [key, version] : a_now)
		if (const auto last = a_before.find(key); last == a_before.end() || last->second != version)
			stale(key);
	for (const auto& [key, version] : a_before)
		if (!a_now.contains(key))
			stale(key);
}

void TerrainVTBake::SetSeams(TerrainVT& terrainVT, const std::shared_ptr<const LandscapeSeamsDrawn>& a_seams)
{
	if (!a_seams || a_seams->serial <= seamSerial)
		return;
	seamSerial = a_seams->serial;
	QuadVersions current;
	for (const auto& quad : a_seams->quads)
		current[CellKey(quad.x, quad.y)] += quad.version;
	MarkChanged(terrainVT, seamQuads, current);
	seamQuads = std::move(current);
}

void TerrainVTBake::SetGraphQuads(TerrainVT& terrainVT, const std::vector<GraphQuad>& a_quads)
{
	QuadVersions current;
	for (const auto& quad : a_quads) {
		const auto x = static_cast<int32_t>(std::floor(quad.x / kQuadUnits));
		const auto y = static_cast<int32_t>(std::floor(quad.y / kQuadUnits));
		current[CellKey(x, y)] += quad.version;
	}
	MarkChanged(terrainVT, graphQuads, current);
	graphQuadKeys.clear();
	for (const auto& [key, version] : current)
		graphQuadKeys.insert(key);
	graphQuads = std::move(current);
}

bool TerrainVTBake::GraphQuadsUnder(const TerrainVT::Page& page) const
{
	const auto rect = page.RectWithBorder();
	for (auto y = static_cast<int32_t>(std::floor(rect.minY / kQuadUnits)); y * kQuadUnits < rect.maxY; ++y)
		for (auto x = static_cast<int32_t>(std::floor(rect.minX / kQuadUnits)); x * kQuadUnits < rect.maxX; ++x)
			if (graphQuadKeys.contains(CellKey(x, y)))
				return true;
	return false;
}

TerrainVTBake::GraphBake TerrainVTBake::GraphBakeOf(TerrainVT& terrainVT, const TerrainVT::Page& page, bool a_landDrawn) const
{
	static const std::unordered_set<uint32_t> kNone;
	if (PassesCoverPage(page, a_landDrawn ? graphQuadKeys : kNone))
		return GraphBake::Complete;
	return page.mip > kStrictMips && !terrainVT.Published(page) ? GraphBake::Incomplete : GraphBake::Wait;
}
