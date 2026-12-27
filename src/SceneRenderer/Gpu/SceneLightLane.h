#pragma once

#include "SceneRenderer/Gpu/ScenePublish.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace RE
{
	class NiLight;
}

/**
* The scene's lights, for ScenePublish. Hooks read them on the writer's thread and log what they read (SceneLights.h). The main thread takes the logs, keeps the newest
* values and makes the table that a step carries.
*/
namespace SceneRenderer::ScenePublish::LightLane
{
	/** @brief What Check found, and the seals' own reads. */
	struct Counters
	{
		std::atomic<std::uint64_t> checked{ 0 }, unreported{ 0 };
		std::atomic<std::uint64_t> doubted{ 0 };  // reads at the seal of lights that a capture found with other values
	};
	extern Counters g_counts;

	/** @brief a_light's values now, without whose it is. */
	LightRecord RecordOf(const RE::NiLight& a_light);

	// ---- The hooks: any thread, after the engine's write ----

	/** @brief a_light was queued for the main scene's lists. */
	void Track(RE::BSLight* a_light);
	/** @brief a_light was queued for removal. */
	void Forget(const void* a_light);
	/** @brief A writer moved what it names by a_key. */
	void Refresh(const void* a_key);
	/** @brief a_node was attached: the lights under it may have other keys, and another reference. */
	void Rekey(const void* a_node);
	/** @brief a_light was written. It may be any object. */
	void Written(const void* a_light);
	/** @brief Main thread, for the hidden sweep: a_object's hidden bit was read. If it is a light and its values have the other one, it is read again. */
	void Recheck(const RE::NiAVObject& a_object, bool a_hidden);
	/** @brief The colours that follow the weather were written in a_cell's lights. */
	void CellColours(const void* a_cell);
	/** @brief The engine applied its light queues, once a drawn frame: the makers of the lights queued before this have written them. */
	void QueuesApplied();

	// ---- The main thread ----

	/** @brief The lights of every hook that returned before this call. */
	std::shared_ptr<const SceneStep::Lights> Seal();
	/** @brief After each Seal, for the value check: counts the lights that had changed at the last a_read with no hook that said so. a_read: reads them all. */
	void Check(bool a_read);
	/** @brief The last Seal's, null before the first. */
	const std::shared_ptr<const SceneStep::Lights>& Sealed();
	/**
	* @brief Main thread, where a capture visits the drawn lights: a_held is what it takes for a_light. A plugin that animates a light (Light Placer's keyframes and pulses,
	* region colours) stores into the NiLight, and no hook sees that. If the light has other values now, the seals read it from the next one on, until its values stay. They are
	* not used here: the step's writers may be at them.
	*/
	void Compare(const RE::BSLight& a_light, const LightRecord& a_held);
	/** @brief a_light's newest values, or null. Until the next call to anything here. */
	const LightRecord* Newest(const void* a_light);
}
