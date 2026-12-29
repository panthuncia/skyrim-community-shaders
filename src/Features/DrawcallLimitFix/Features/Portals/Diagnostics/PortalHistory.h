#pragma once

// The diagnostic capture's portals/ folder: while a capture's window records, the portal walk, the shadow light selection, the shadow
// maps and the frame's programs upload each add a row per frame, for problems that depend on the view angle. kReadme in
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

	/** @brief A frame's drawn camera and the context its programs came from. Render thread, as the picks and the local shadows. */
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

	/** @brief One render-side shadow light. The render side reports every candidate and why it was picked or not, a set the game half picked only its lights. */
	struct ShadowPick
	{
		const void* light = nullptr;  // a key
		const char* kind = "";        // "spot", "point", "directional"
		bool picked = false;
		bool drawn = false;
		std::uint32_t maskIndex = 0xFF;
		std::string reason;  // why picked or not
		std::array<float, 3> position{};
		float radius = 0.0f, fade = 0.0f;
		std::string slices;  // the maps' "target:slice" list
	};
	/** @brief a_source says who picked: "game half" or "render pick". */
	void NoteShadowPicks(std::uint64_t a_renderFrame, std::uint32_t a_sceneFrame, std::string_view a_source, std::span<const ShadowPick> a_picks);

	/** @brief One light Light Limit Fix's local shadow cache looked at in a frame. */
	struct LocalShadowRow
	{
		const void* light = nullptr;  // a key
		const char* type = "";        // "spot", "hemisphere", "omni", empty when not read
		const char* outcome = "";     // "copied", or why not
		std::uint32_t claims = 0;     // casters claiming its engine slice this frame
		std::int32_t target = -1;
		std::uint32_t engineSlice = ~0u;
		std::int32_t cacheSlice = -1;
		float mapRadius = 0.0f;      // the draw's, by which a paraboloid map's distances are divided
		float lookupRadius = 0.0f;   // what the cache's data holds for the lookup (Params.y), 0 when it holds none
		float trackedRadius = 0.0f;  // what the caster tracking read with its other inputs
		float depthBias = 0.0f;      // the lookup's bias (Params.z), in the map's depth units
	};
	/** @brief a_inputs is the snapshot id of the caster tracking's inputs, 0 when read live. */
	void NoteLocalShadows(std::uint64_t a_renderFrame, std::uint32_t a_cacheFrame, std::uint64_t a_inputs, std::span<const LocalShadowRow> a_rows);

	/** @brief One candidate of one selection. Room lists are graph room indices; -1 a room not in the graph's list. */
	struct LightRow
	{
		std::uint32_t sceneFrame = 0, selection = 0;
		const void* light = nullptr;  // a key
		std::string name;
		const char* kind = "";
		bool strict = false, thisGraph = false;
		std::array<float, 3> position{};
		float radius = 0.0f, fade = 0.0f;
		const char* verdict = "";  // "kept", "not visible", "no room shared", "past the limit", "kept as a candidate (seen)" and the like
		std::uint32_t walk = 0;    // PortalViews::LightWalk
		bool walkUnbound = false;
		std::vector<std::int32_t> walked, engine, placed, holding;
		std::uint32_t portals = 0;  // the engine's portal list (+0xF0)
		bool placedSet = false;     // CS placed it again after the selection
		std::uint32_t slot = 0, maskIndex = 0xFF;
	};
	/** @brief The candidates of one selection. Game half, as the functions below. */
	void NoteSelection(std::vector<LightRow> a_rows);
	/** @brief CS placed a kept light again: its engine rooms after that, for the newest selection's row. */
	void NotePlaced(const void* a_light, std::vector<std::int32_t> a_rooms);

	/** @brief Whether a_engine differs from the light's last noted rooms, or the light is new to the window. */
	bool StrictLightChanged(const void* a_light, const std::vector<std::int32_t>& a_engine);
	/** @brief Adds a_line when the light's engine rooms changed or it is new to the window. */
	void NoteStrictLight(const void* a_light, std::uint32_t a_sceneFrame, std::vector<std::int32_t> a_engine, std::string a_line);

	/** @brief The engine rooms of a_light, a BSLight, as indexes in the scene node's graph's room list. Reads the engine. */
	std::vector<std::int32_t> EngineRooms(const void* a_light);
	/** @brief The scene node's graph's rooms that hold a_point (BSMultiBoundRoom::QPointWithin). Reads the engine. */
	std::vector<std::int32_t> HoldingRooms(const RE::NiPoint3& a_point);
}
