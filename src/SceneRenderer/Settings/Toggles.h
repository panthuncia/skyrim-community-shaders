#pragma once

#include "SceneRenderer/Api/Settings.h"
#include "SceneRenderer/Settings/Switches.h"
#include "Utils/Setting.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace SceneRenderer
{
	/** @brief Which pipeline draws a cell (Draws::CpuPipelineForCell). A device without counted indirect draws always takes Cpu. */
	enum class Pipeline : std::uint8_t
	{
		Auto,  // interiors CPU-driven, exteriors GPU-driven unless the GPU runs that pipeline badly
		Gpu,
		Cpu,
	};

	/** @brief How BuildDrawsCS filters the frame's draws. The numbers are saved in the settings, and the shader's cull flags hold them. */
	enum class CullMode : std::uint8_t
	{
		Off,
		Frustum,
		Occlusion,  // the frustum, then the HZB
	};

	/**
	 * @brief The settings that can change while the game runs: the cull mode, the pipeline and plain snow's sparkle. Each is seeded from its CS_DCLF_* switch and then edited from the menu. The members' defaults are the set with no switch, no saved settings and no edits.
	 * What DCLF draws is not a toggle: every object class a feature takes is DCLF's.
	 */
	struct ToggleSet
	{
		CullMode cullMode = CullMode::Occlusion;

		// The pipeline. CPU-driven means draws culled on the CPU and recorded as direct draws into the epochs' command lists.
		// Changing it changes the graph's conditions at the Begin that adopts it. dclf:pipeline=auto|gpu|cpu.
		Pipeline pipeline = Pipeline::Auto;

		// A multi-index snow layer with the plain material class, as on vanilla glaciers, where SetupMaterial reads SparkleParams past the material's end.
		// On, it sparkles with the Snow class's default. Off, it draws without sparkle.
		bool plainSnowSparkle = true;

		bool operator==(const ToggleSet&) const = default;
	};

	/** @brief A pipeline's name in settings, test commands and reports: "auto", "gpu" or "cpu". */
	std::string_view PipelineName(Pipeline a_pipeline);

	/** @brief The pipeline a_name names, or nothing. */
	std::optional<Pipeline> PipelineOf(std::string_view a_name);

	/** @brief A Direct::ViewType's name in toggles and reports, or empty past the last. */
	std::string_view CpuViewName(std::size_t a_view);

	/** @brief ToggleSet::plainSnowSparkle's name in the saved settings, test commands and reports. */
	inline constexpr std::string_view kPlainSnowSparkleName = "plain snow sparkle";

	/**
	 * @brief The requested, active and frame toggle sets.
	 * The requested set is a CS::Setting, the packed word. Writers edit a copy and Commit it, which writes the setting. The frame
	 * revision that carries the new value adopts it, and the setting's adoption listener makes it the active set. The scene side commits
	 * its next publication under the active set, and the graph conditions follow it. The frame set is the installed publication's, set
	 * with the scene DCLF adopted, so a toggle never changes under a running frame and takes effect with the scene, the builds and the
	 * conditions made for it. The active and frame sets are packed 64-bit words behind relaxed atomics, because hooks on engine and DCLF
	 * threads read them with a single load. The active one is the adopted setting.
	 */
	class Toggles
	{
	public:
		static Toggles& Get();

		/** @brief Any thread. The defaults with the set CS_DCLF_* switches applied, which the session starts from. */
		const ToggleSet& Seeded() const { return seeded; }

		/** @brief Any thread. A copy of the requested set. A writer edits it and Commits it. */
		ToggleSet Requested() const { return Unpack(requested.Get()); }

		/**
		 * @brief Render or main thread, once the frame driver is installed (before is fatal). Makes a_set the requested set. Writing
		 * the same set is no event. The set applies only at the adoption of the revision that carries it.
		 */
		void Commit(const ToggleSet& a_set, std::string_view a_writer);

		/** @brief Any thread. The adopted set, which the next publication commits under. */
		ToggleSet Active() const { return Unpack(active.load(std::memory_order_relaxed)); }

		/**
		 * @brief Any thread. The installed publication's set, or the active one before the first. Inside the game half, the set
		 * its frame start installed; anywhere else, the render side's (its adopted ticket's).
		 */
		ToggleSet Frame() const;

		/**
		 * @brief When DCLF installs the publication of the scene it adopted: the game half at its frame start, the render side when
		 * it adopts the ticket's installed frame. a_set becomes that side's frame set.
		 */
		void InstallFrame(const ToggleSet& a_set);

		/** @brief How many times the active set has changed. A cheap witness for caches. */
		std::uint32_t Generation() const { return generation.load(std::memory_order_relaxed); }

	private:
		Toggles();

		/** @brief Inside the adoption point of a revision that changed the requested setting. a_word becomes the active set. */
		void ApplyAdopted(std::uint64_t a_word);

		static std::uint64_t Pack(const ToggleSet& a_set);
		static ToggleSet Unpack(std::uint64_t a_word);

		const ToggleSet seeded;
		CS::Setting<std::uint64_t> requested;  // the packed requested set
		std::atomic<std::uint64_t> active{ 0 };
		std::atomic<std::uint64_t> frame{ 0 };
		std::atomic<std::uint64_t> gameFrame{ 0 };  // the game half's
		std::atomic<std::uint32_t> generation{ 0 };
	};

	/**
	 * @brief A thread's toggle snapshot that ActiveToggles reads while installed.
	 * A scene pass reads the set its frame inputs carried on every thread it runs on, even if the render thread changes the active set meanwhile.
	 */
	inline thread_local const ToggleSet* activeToggleSnapshot = nullptr;

	/** @brief Any thread. The frame's toggles, the installed publication's. */
	inline ToggleSet FrameToggles() { return Toggles::Get().Frame(); }

	/** @brief Any thread. The toggles in force here: this thread's snapshot inside a scene pass, otherwise the frame's. */
	inline ToggleSet ActiveToggles() { return activeToggleSnapshot ? *activeToggleSnapshot : FrameToggles(); }

	/** @brief Makes a_set this thread's ActiveToggles while the scope lives. Null means the frame's set. */
	class ToggleSnapshotScope
	{
	public:
		explicit ToggleSnapshotScope(const ToggleSet* a_set) :
			previous(std::exchange(activeToggleSnapshot, a_set)) {}
		~ToggleSnapshotScope() { activeToggleSnapshot = previous; }
		ToggleSnapshotScope(const ToggleSnapshotScope&) = delete;
		ToggleSnapshotScope& operator=(const ToggleSnapshotScope&) = delete;

	private:
		const ToggleSet* previous;
	};
}
