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

	/** @brief The numbers are saved in the settings, and the shader's cull flags hold them. */
	enum class CullMode : std::uint8_t
	{
		Off,
		Frustum,
		Occlusion,  // the frustum, then the HZB
	};

	/** @brief The settings that can change while the game runs, seeded from their CS_DCLF_* switches and then edited from the menu. */
	struct ToggleSet
	{
		CullMode cullMode = CullMode::Occlusion;

		// CPU-driven means draws culled on the CPU and recorded as direct draws into the epochs' command lists. A change changes the graph's
		// conditions at the Begin that adopts it. dclf:pipeline=auto|gpu|cpu.
		Pipeline pipeline = Pipeline::Auto;

		// A multi-index snow layer with the plain material class, as on vanilla glaciers, where SetupMaterial reads SparkleParams past the
		// material's end. On, it sparkles with the Snow class's default. Off, it draws without sparkle.
		bool plainSnowSparkle = true;

		bool operator==(const ToggleSet&) const = default;
	};

	/** @brief In settings, test commands and reports: "auto", "gpu" or "cpu". */
	std::string_view PipelineName(Pipeline a_pipeline);

	std::optional<Pipeline> PipelineOf(std::string_view a_name);

	/** @brief A Direct::ViewType's name in toggles and reports, or empty past the last. */
	std::string_view CpuViewName(std::size_t a_view);

	/** @brief In the saved settings, test commands and reports. */
	inline constexpr std::string_view kPlainSnowSparkleName = "plain snow sparkle";

	/**
	 * @brief The requested set is a CS::Setting, which a frame revision adopts and so makes the active set. The scene side commits its next
	 * publication under the active set, and the frame set comes with the publication DCLF installs, so a toggle never changes under a running
	 * frame. The sets are packed 64-bit words behind relaxed atomics, because hooks on engine and DCLF threads read them with a single load.
	 */
	class Toggles
	{
	public:
		static Toggles& Get();

		/** @brief Any thread. The defaults with the set CS_DCLF_* switches applied. */
		const ToggleSet& Seeded() const { return seeded; }

		/** @brief Any thread. A copy for a writer to edit and Commit. */
		ToggleSet Requested() const { return Unpack(requested.Get()); }

		/** @brief Render or main thread, once the frame driver is installed (before is fatal). Applies when a revision that carries it is adopted. */
		void Commit(const ToggleSet& a_set, std::string_view a_writer);

		/** @brief Any thread. */
		ToggleSet Active() const { return Unpack(active.load(std::memory_order_relaxed)); }

		/**
		 * @brief Any thread. The installed publication's set, or the active one before the first. Inside the game half, the set its frame start
		 * installed. Anywhere else, the render side's (its adopted ticket's).
		 */
		ToggleSet Frame() const;

		/** @brief The game half at its frame start, and the render side when it adopts the ticket's installed frame. a_set becomes that side's. */
		void InstallFrame(const ToggleSet& a_set);

		/** @brief Moves with the active set. A cheap witness for caches. */
		std::uint32_t Generation() const { return generation.load(std::memory_order_relaxed); }

	private:
		Toggles();

		/** @brief Inside the adoption point of a revision that changed the requested setting. */
		void ApplyAdopted(std::uint64_t a_word);

		static std::uint64_t Pack(const ToggleSet& a_set);
		static ToggleSet Unpack(std::uint64_t a_word);

		const ToggleSet seeded;
		CS::Setting<std::uint64_t> requested;
		std::atomic<std::uint64_t> active{ 0 };
		std::atomic<std::uint64_t> frame{ 0 };
		std::atomic<std::uint64_t> gameFrame{ 0 };
		std::atomic<std::uint32_t> generation{ 0 };
	};

	/** @brief A scene pass reads the set its frame inputs carried on every thread it runs on, whatever the active set does meanwhile. */
	inline thread_local const ToggleSet* activeToggleSnapshot = nullptr;

	/** @brief Any thread. */
	inline ToggleSet FrameToggles() { return Toggles::Get().Frame(); }

	/** @brief Any thread. This thread's snapshot inside a scene pass, otherwise the frame's. */
	inline ToggleSet ActiveToggles() { return activeToggleSnapshot ? *activeToggleSnapshot : FrameToggles(); }

	/** @brief Null means the frame's set. */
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
