#pragma once

// The diagnostic capture's portals/ folder: while a capture's window records, the portal walk and the frame's
// programs upload each add a row per frame, for problems that depend on the view angle. kReadme in
// PortalHistory.cpp describes the files.
// Without a recording, a call site costs one relaxed load. Producers copy values on their own thread, and no engine pointer is
// dereferenced after the call. The packaging worker evaluates the roots against held contexts.

#include "Features/DrawcallLimitFix/Features/Portals/PortalContext.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"

namespace DCLF::Portals
{
	struct DrawnWalk;
}

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace DCLF::Features::Portals::History
{
	namespace Detail
	{
		inline std::atomic<bool> recording{ false };
		inline std::atomic<std::uint32_t> window{ 0 };
	}

	/** @brief True while a capture's window records. Any thread. */
	inline bool Active() { return Detail::recording.load(std::memory_order_relaxed); }

	/** @brief The capture id of the newest window, zero before the first. Any thread. */
	inline std::uint32_t Window() { return Detail::window.load(std::memory_order_relaxed); }

	/** @brief Clears the last recording and starts one. The capture's render thread. */
	void Begin(std::uint32_t a_capture);

	/** @brief Producers stop adding rows. The capture's render thread. */
	void End();

	struct Recording;

	/** @brief Takes the window's rows, or null when none were recorded. The capture's render thread. */
	std::shared_ptr<Recording> Take();

	/** @brief The capture's render thread. */
	void Cancel();

	/** @brief The folder's files (name, text). Evaluates the roots. The packaging worker. */
	std::vector<std::pair<std::string, std::string>> Files(Recording& a_recording);

	/** @brief One main walk. The walk's functions are called on Build's thread. */
	struct WalkRow
	{
		std::uint32_t sceneFrame = 0;
		std::uint64_t generation = 0;  // its context's
		std::uint64_t graphVersion = 0;
		const void* graph = nullptr;  // an address, never read
		std::uint32_t graphRooms = 0, graphPortals = 0, graphOccluders = 0;
		std::array<float, 3> eye{}, forward{};
		std::int32_t cameraRoom = -1;       // its index in the graph's list, -1 unbound
		std::vector<std::int32_t> reached;  // the reached rooms' indices, in the walk's order
		std::uint32_t popped = 0;
		bool unbound = false;
		std::uint32_t sharedReached = 0, sharedNodes = 0;
		bool engineWalk = false;
		std::uint32_t programWords = 0;
	};

	/** @brief Holds the walk's context for the roots' evaluation. */
	void NoteWalk(WalkRow a_row, ::DCLF::Portals::ContextHold a_context);

	/** @brief The graph's description, when the graph is new to the window or changed. */
	void NoteGraph(std::string a_text);

	void NoteBoundChange(std::string a_line);

	/** @brief Adds a line to the session's graph timeline, a ring kept whether or not a capture records. Any thread. */
	void NoteTimeline(std::uint32_t a_sceneFrame, std::string a_line);

	/** @brief A root as the dump's full judge assigned it. */
	struct RootRecord
	{
		std::uintptr_t node = 0;  // an address, never read
		std::string name;
		std::array<float, 4> bound{};  // the scene record's world bound
		std::uint32_t program = 0;
		std::uint32_t flags = 0;  // NiAVObject flags (PortalModel::Visible's node flags)
		std::int64_t room = -1;
		std::string under;  // ", shared node ...", ", always-render", ...
	};

	/** @brief The dump's roots with the judge's indexes: frames whose context numbers rooms otherwise are not evaluated. The judge's thread. */
	void NoteRoots(std::vector<RootRecord> a_roots, const void* a_rooms, const void* a_shared);

	/** @brief A frame's drawn camera and the context its programs came from. Render thread. */
	struct ViewRow
	{
		std::uint64_t renderFrame = 0;
		std::uint64_t generation = 0;  // the context's
		std::uint32_t contextFrame = 0;
		std::array<float, 3> eye{}, forward{};
		RE::NiFrustum frustum{};
		RE::NiMatrix3 rotation{};
		// The drawn camera's walk whose words the frame uploaded. Null: it uploaded its context's (no valid view).
		std::shared_ptr<const ::DCLF::Portals::DrawnWalk> drawn;
	};
	void NoteView(const ViewRow& a_row);
}
