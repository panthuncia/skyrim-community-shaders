#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <string>

namespace SceneRenderer
{
	struct SceneTables;
}

namespace DCLF::Diagnostics
{
	/**
	 * @brief Render thread, diagnostics. Checks the installed tables and the frame's placement rows against the engine now, for every
	 * object: its geometry's buffers and its world transform. Returns one line of counts and the first mismatches. cs-test's shots log it.
	 * It reads the engine outside the write hooks, so it runs only with CS_MIRROR_OBSERVE_LIVE=1; otherwise the line says it is off.
	 */
	std::string AuditFrameRows();

	/**
	 * @brief Render thread, diagnostics (a capture's shadows section). Every skinned object of the installed tables: the palette block the
	 * frame draws it with against its skin's own matrices now and against where its bones are now, as distances between mean
	 * translations. A block another object's rows landed in, or a skin whose bones are elsewhere (or released), stands far out of the
	 * rest. It also lists the members with a bone block and no skin that may cast, and the face shapes' position rows whose values
	 * no head has or that share a region. Returns counts, the median distances and the farthest few by name. Like AuditFrameRows, only
	 * with CS_MIRROR_OBSERVE_LIVE=1.
	 */
	std::string AuditFramePalettes();

	/**
	 * @brief Render thread, diagnostics (every capture's start/ and end/drawn-audit.txt). Checks what the frame draws with, from CS's own copies only (no
	 * engine reads, so it runs in users' captures): each placement row and palette bone for values no engine transform has (not finite,
	 * absurd translation or scale, non-uniform scale or shear, a collapsed matrix), each skin's bones for spread far from its bound
	 * (an exploded mesh), palette blocks that share rows or run past the palettes, and each drawn material's texture bindings against
	 * their imports (index differs, import replaced, stale streaming window, the null texture or nothing bound). Names the first few of
	 * each by slot, owner form, and for streamed textures their file.
	 */
	std::string AuditDrawnValues();

	/**
	 * @brief Main thread, diagnostics: it reads the objects' names, parents and places from the engine. a_tables keeps the objects alive.
	 * The tables' object slots, a line each: the slot, its flags, its
	 * geometry and parent, its bound and world place, its bone block, its name with its ancestors', its vertex layout (the tables'
	 * and the engine's), its shadow technique, geometry type and position stream row. A capture's shadow shots name objects by slot.
	 */
	std::string SlotTableText(const SceneTables& a_tables);
}
