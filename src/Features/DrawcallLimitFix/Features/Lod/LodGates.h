#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/EngineEvents.h"
#include "SceneRenderer/Api/Settings.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace RE
{
	class NiAVObject;
}

namespace DCLF::Features::Lod::LodGates
{
	// LOD gates hold the engine's LOD swaps until DCLF has the new blocks ready, so no frame shows a hole.
	// A swap hides the incoming blocks and steals the outgoing ones so the engine does not release them. Once claims cover the incoming
	// blocks, Flip shows them and hides the outgoing, which the next LOD drain releases through the engine's own functions.
	// Flip and forced releases race by compare-exchange on the gate's state. DCLF adds no lock.

	/** @brief Must run before any gate opens. */
	void NoteRegistered(Api::EngineChannelId a_channel, std::uint32_t a_hiddenSite);

	void Install();
	/** @brief Checks every hook site before anything is written. */
	void Preflight();

	/** @brief The show veto of the engine's LOD show stores. Any thread, lock-free. True for a pending incoming node of an open gate. */
	const std::atomic<std::uint32_t>& OpenGates();
	bool Vetoes(const void* a_object);

	/** @brief Game thread, in the game half. False for a gate that was already force-released. */
	bool Flip(std::uint64_t a_token);

	/**
	 * @brief What became of a gate. A non-null kept names a held block the engine made current again, so the scene must stop holding
	 * its geometries out.
	 */
	struct Outcome
	{
		std::uint64_t token = 0;
		bool forced = false;                // released without a flip, so the coordinator drops the gate's state
		std::array<const void*, 2> kept{};  // the block's root keys: the object NiNode, or the terrain land and water nodes
	};
	/** @brief Appends every outcome posted since the last call, oldest first. */
	void DrainOutcomes(std::vector<Outcome>& a_out);

	/** @brief The report line of the counters since the last call, which are then reset. */
	std::string ReportLine(std::uint32_t a_frames);
}
