#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <ORGModuleServices/Async/JoiningSlot.h>
#include <ORGModuleServices/Async/PublishedValue.h>
#include <ankerl/unordered_dense.h>

#include "Features/DrawcallLimitFix/Features/Portals/PortalContext.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalGraph.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalProgramModel.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalShapes.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Observe/ReportSchedule.h"

namespace RE
{
	class NiAVObject;
	class NiNode;
}

namespace DCLF
{
	/** @brief The fade roots a depth commit asks the programs of. */
	struct RootPrograms
	{
		std::size_t Count() const { return asked.size(); }
		const void* Root(std::size_t a_index) const { return nodes[roots[asked[a_index]]]; }

		std::span<const void* const> nodes;    // by root slot
		std::span<const std::uint32_t> roots;  // in Core's order
		std::span<const std::uint32_t> asked;  // per question, its place in roots
		std::span<std::uint32_t> programs;     // per place in roots, the answers
	};

	/**
	 * @brief The engine's portal and occluder walk for the main camera (AE 13408, Traverse AE 106378), with DCLF's own copy of the shape scratch.
	 * One compound-frustum program per visible room, one for unbound space, and one per portal shared node after the rooms' (BuildShared).
	 * It writes no engine object and reads nothing the engine's culls wrote. Game thread, right after Main::Update's walk.
	 */
	class PortalViews
	{
	public:
		using PlaneSet = PortalModel::PlaneSet;
		using Op = PortalModel::Op;
		using Program = PortalModel::Program;

		struct Frame
		{
			std::uint32_t sceneFrame = ~0u;
			const void* graph = nullptr;  // the ShadowSceneNode's portal graph (+0x228); null: nothing built
			bool valid = false;
			bool visibleUnbound = false;           // a walk reached unbound space
			Program unbound;                       // the portal-graph entry's own (+0x68): unbound space
			std::vector<const void*> roomKeys;     // the visibility map's rooms, as inserted
			std::vector<Program> rooms;            // by roomKeys
			std::vector<const void*> accumulated;  // rooms the walk popped (multiBoundRoomAccumList), in order
			const void* cameraRoom = nullptr;      // first room holding the camera's near-plane centre
			// By sharedNodes' order: each frustum, and whether a popped room has the node's portal. Empty in a light's walk.
			std::vector<Program> shared;
			std::vector<std::uint8_t> sharedReached;
		};

		static PortalViews& Get();

		/** @brief Any thread, after its write: a portal graph's rooms or always-render children changed. */
		void NoteGraphLists() { graphListWrites.fetch_add(1, std::memory_order_release); }
		/** @brief Any thread, after it: a portal graph was destroyed, so a graph at the same address from now on is another one. */
		void NoteGraphEnded()
		{
			graphsEnded.fetch_add(1, std::memory_order_release);
			NoteGraphLists();
		}

		/** @brief Builds this frame's programs. Game thread, after Main::Update's walk. */
		void Build();
		/**
		 * @brief The room of the last Build's camera, as the engine's walk picks it: a_previous while it still holds the near-plane centre, else
		 * the graph's first room holding it, else null. Game thread, after Build.
		 */
		const void* CameraRoom(const void* a_previous) const;
		/** @brief A walker for WalkCopy, with its own walk state. */
		static std::unique_ptr<PortalViews> Walker();
		/**
		 * @brief The main walk on a_context's graph copy, from an NiCamera's bytes, encoded in a_context's numbering. It starts from the copy's edge
		 * flags, so it depends only on the copy and the camera. False without a copy. A walker's, any thread.
		 */
		bool WalkCopy(const Portals::Context& a_context, const std::byte* a_camera, std::vector<std::uint32_t>& a_words);
		/**
		 * @brief The game half's scene step for the main walk and its context. Build runs before the step exists, and the light walks and the light
		 * context atlas compare against it.
		 */
		void StampMainStep(std::uint32_t a_step);
		const Frame& Current() const { return frame; }
		/** @brief Null when the walk did not reach a_room. */
		const Program* RoomProgram(const void* a_room) const;
		/**
		 * @brief This frame's programs as PortalPrograms.h lays them out. a_main adds the shared nodes' and the always-render program after the
		 * rooms'. a_header is the view planes the words carry.
		 */
		void Encode(std::vector<std::uint32_t>& a_words, bool a_main, const PlaneSet& a_header) const;
		/** @brief Game thread. Independent of the walk's scratch. */
		Portals::ContextHold MainContext() const
		{
			NoteWalkRead();
			return mainContext;
		}
		/** @brief PortalModel::Visible with its reason as text: 1 in view, 0 culled, -1 no program. */
		static int Visible(std::span<const std::uint32_t> a_words, std::uint32_t a_program, const float a_centre[3], float a_radius, std::uint32_t a_nodeFlags,
			std::string& a_why);
		/**
		 * @brief The main walk the caller's frame reads: on the render side its ticket's, since the game thread's next walk rewrites this object
		 * meanwhile, else the last walk's, for the game half on the walk's own thread. Null before the first.
		 */
		const Portals::Context* FrameContext() const;
		std::span<const std::uint32_t> FramePrograms() const;
		/**
		 * @brief The program each of a_nodes is culled through, from its nearest room or portal shared node: 1 + a room's index, a shared node's own,
		 * the always-render program for a parentless always-render child, else 0 for unbound space. kPortalNoProgram for a node with no record.
		 * FrameContext's. The chains come from one version of the scene family's records.
		 */
		void ProgramsOf(std::span<const void* const> a_nodes, std::span<std::uint32_t> a_out) const;
		/** @brief ProgramsOf for the asked roots, in one batch. Render thread. */
		void JudgeRoots(const RootPrograms& a_roots);
		/** @brief 1 + the room's index in FrameContext's graph, else kPortalNoProgram. */
		std::uint32_t ProgramOfRoom(const void* a_room) const;
		/** @brief Changes whenever ProgramsOf's or Portals::ChainOf's answers may have. Read it before them, so that they are never older than it. */
		std::uint64_t ProgramsVersion() const;
		/**
		 * @brief After a dump, the first full judge writes a sample of the roots: their chains, programs, and how the engine's culls would reach
		 * them (Diagnostics/PortalDump.cpp). The judge's thread.
		 */
		void DumpJudgedRoots(const RootPrograms& a_roots);

		/** @brief What Main::IsRoomVisible (AE 36618) answers from for the main view. Immutable once published. */
		struct VisibleSet
		{
			struct GraphKeys
			{
				const void* graph = nullptr;
				std::uint64_t version = 0;    // graphVersion when it was built: an address and counts can be another graph's
				std::uint64_t signature = 0;  // the room and portal counts it was built from
				ankerl::unordered_dense::set<const void*> rooms;
				ankerl::unordered_dense::map<const void*, std::array<const void*, 2>> shared;  // a null room: unbound space
			};
			struct Keys
			{
				ankerl::unordered_dense::set<const void*> rooms;
				ankerl::unordered_dense::set<const void*> shared;
			};
			std::shared_ptr<const GraphKeys> graph;  // null: no walk this frame
			Keys current;

			/** @brief True for a null key and for one that is no room or shared node, as the engine's. */
			bool Visible(const void* a_key) const;
		};

		/**
		 * @brief A hold on the newest VisibleSet, lock-free where MSVC's atomic shared_ptr takes a lock. Any thread, on the stack only. Null
		 * before the first publish.
		 */
		class VisibleSetHold
		{
		public:
			VisibleSetHold();
			VisibleSetHold(const VisibleSetHold&) = delete;
			VisibleSetHold& operator=(const VisibleSetHold&) = delete;
			const VisibleSet* get() const { return read.get(); }
			const VisibleSet* operator->() const { return read.get(); }
			explicit operator bool() const { return static_cast<bool>(read); }

		private:
			org::async::PublishedValue<const VisibleSet>::Reader read;
		};
		void PublishVisibleSets() { publishVisible.store(true, std::memory_order_release); }

		/** @brief A shadow light's rooms as its portal-graph entry holds them (AE 106342, AE 106400). See dclf-architecture.md, "PortalViews::WalkLight". */
		struct LightRooms
		{
			bool visibleUnbound = true;      // +0x130
			std::vector<const void*> rooms;  // multiBoundRoomAccumList (+0x18)
			std::uint32_t walk = 0;          // how the last call left it: LightWalk
			// The largest radius the light has had. With the current one a flickering light would cross a portal again and again, and the room
			// behind it would leave its shadow map and come back.
			float reach = 0.0f;
			Portals::ContextHold context;
		};
		enum LightWalk : std::uint32_t
		{
			kLightUntouched,  // not walked this frame (hidden, faded, on an object node): the engine keeps its last entry
			kLightBounds,
			kLightWalked,
			kLightNoGraph,  // no portal graph with rooms: nothing for a strict light's walk to reach, nor to gate
		};
		/** @brief AE 106342 for one light. Game thread, after Build. */
		void WalkLight(const void* a_light, LightRooms& a_rooms);
		/** @brief The last walked light is kept, so its edge flags become the shapes'. The engine walks only kept lights. */
		void CommitLightWalk();
		/** @brief AE 76121: the light and the world camera both see unbound space, or share a room. */
		bool SharesRoom(const LightRooms& a_light) const;

	private:
		PortalViews() = default;

		using Vec3 = PortalShapes::V;
		using Quad = std::array<Vec3, 4>;
		using Flags = std::array<std::uint8_t, 4>;
		/** @brief The engine's scratch on an occlusion box while its state is 1. */
		struct BoxScratch
		{
			PlaneSet set[2];
			std::array<std::uint32_t, 8> hull{};
			std::uint32_t hullCount = 0;
			std::array<std::int32_t, 6> face{ -1, -1, -1, -1, -1, -1 };
		};
		struct Camera
		{
			const std::byte* camera = nullptr;  // the NiCamera
			Vec3 eye;
			PlaneSet view;      // NiCullingProcess::SetFrustum's planes
			PlaneSet relative;  // AE 76165's camera-relative copy (box refinement)
		};

		void Walk(const void* a_graph, const void* a_startRoom, bool a_isFirst);
		/** @brief Forgets the frame's rooms and crossed portals, before its walks. */
		void ClearWalk();
		/** @brief From an NiCamera's bytes. Returns the near plane's centre, where the walk starts. */
		RE::NiPoint3 SetCamera(const std::byte* a_camera);
		/** @brief AE 13408's body, into frame with camera: from every room holding a_nearPoint, else from unbound space. */
		void WalkFrom(const void* a_graph, const RE::NiPoint3& a_nearPoint);
		/**
		 * @brief Brings the shared node and always-render indexes up to the graph's lists. A change bumps graphVersion, since program numbers or
		 * ProgramsOf's answers move. a_roomsChanged: the room index was just rebuilt, which bumped it. Game thread, in Build.
		 */
		void IndexGraph(const void* a_graph, bool a_roomsChanged, bool a_listsWritten);
		/** @brief The shared nodes' frustums for the popped rooms' portals. After the walks. */
		void BuildShared();
		void BuildRoom(const void* a_room, std::uint32_t a_parent, bool a_parentUnbound, const void* a_portal);
		void BuildUnbound(std::uint32_t a_parent, bool a_parentUnbound, const void* a_portal, const void* a_graph);
		Program& ProgramAt(std::uint32_t a_index, bool a_unbound) { return a_unbound ? frame.unbound : frame.rooms[a_index]; }
		std::int32_t FindRoom(const void* a_room) const;
		std::uint32_t AddRoom(const void* a_room);

		void Reset(Program& a_program) const;
		void CopyMasked(Program& a_out, const Program& a_parent, const void* a_portal);
		void AddPortal(Program& a_program, const void* a_portal);
		void AddOccluderTop(Program& a_program, const void* a_occluder, bool& a_needOpen);
		void AddOccluderRoom(Program& a_program, const void* a_occluder, const Program* a_parent);
		/** @brief AddOccluderRoom for each occluder of a room, or of the graph for unbound space. */
		void AddOccluders(Program& a_program, const void* a_owner, std::size_t a_head, const Program* a_parent);
		/** @brief Another path to a space already reached: its whole parent (no operator limit, no masking), portal and occluders ORed in. */
		void OrPath(Program& a_program, const Program& a_parent, const void* a_owner, std::size_t a_occluders, const void* a_portal);
		bool AddBox(Program& a_program, const void* a_box);
		void AddPlane(Program& a_program, const void* a_plane);
		Quad Corners(const void* a_quad) const;

		// The graph's reads go to the engine's objects, or to the copy a walker walks (WalkCopy).
		const Portals::GraphCopy* copy = nullptr;
		const std::byte* Obj(const void* a_object) const { return copy ? copy->Bytes(a_object) : static_cast<const std::byte*>(a_object); }
		template <class F>
		void Each(const void* a_owner, std::size_t a_head, F&& a_each) const
		{
			if (!copy) {
				PortalShapes::ForList(a_owner, a_head, a_each);
				return;
			}
			for (const void* item : copy->List(a_owner, a_head))
				a_each(item);
		}
		std::uint32_t Count(const void* a_owner, std::size_t a_head) const { return PortalShapes::ListCount(Obj(a_owner), a_head); }
		bool Plane(const void* a_occluder) const { return copy ? copy->IsPlane(a_occluder) : PortalShapes::IsPlane(a_occluder); }
		bool IsPortal(const void* a_plane) const;
		/** @brief BSMultiBoundRoom::QPointWithin (vfunc 0x3F). */
		bool RoomHolds(const void* a_room, const RE::NiPoint3& a_point) const;
		/** @brief A multibound shape's WithinFrustum (vfunc 0x29), or with a_completely its CompletelyWithinFrustum (0x2A). */
		bool ShapeWithin(const void* a_shape, const PlaneSet& a_set, bool a_completely) const;
		/** @brief A multibound shape's contains-point test (vfunc 0x2C). */
		bool ShapeContains(const void* a_shape, const RE::NiPoint3& a_point) const;
		PlaneSet PortalPlanes(const void* a_quad, const Vec3& a_eye);
		bool TestQuadProgram(const Program& a_program, const void* a_quad);
		bool TestShapeProgram(const Program& a_program, const void* a_shape) const;
		static bool QuadVsSet(const PlaneSet& a_set, const Quad& a_quad, Flags& a_flags);
		static bool AllCornersInside(const Quad& a_quad, const PlaneSet& a_set);
		bool PortalVsSetEdges(const void* a_portal, const PlaneSet& a_set);
		bool WithinFrustumDistFirst(const void* a_quad, const PlaneSet& a_planes, const Vec3& a_eye);
		bool PlaneJudged(const void* a_plane);
		bool BoxInView(const void* a_box) const;
		bool BoxSilhouette(const void* a_box, BoxScratch& a_scratch);
		bool BoxRefine(const void* a_box, BoxScratch& a_scratch) const;

		/** @brief Encodes the words, and publishes the VisibleSet once enabled. */
		void AfterBuild();
		void PublishVisible();

		/**
		 * @brief The main walk written out, every 300 walks under CS_DCLF_PORTAL_DUMP and for a diagnostic capture (Diagnostics/PortalCapture.h).
		 * Lines are kept while Build walks and written at AfterBuild (Diagnostics/PortalDump.cpp).
		 */
		struct Dump
		{
			bool active = false;
			bool log = false;      // the switch's dump: its lines go to the log
			bool capture = false;  // the capture's dump: its lines go to portals.txt
			std::uint32_t captureId = 0;
			std::uint32_t walks = 0;   // walks so far in this Build
			std::uint64_t builds = 0;  // Builds, for the period
			std::vector<std::string> lines;
			std::vector<const void*> startRooms;                                   // rooms holding the near point, in graph order
			ankerl::unordered_dense::map<const void*, std::uint32_t> startStates;  // the states once the graph planes were judged
			const char* viewHow = "";                                              // how the last WithinFrustumDistFirst decided
		};
		Dump dump;
		/** @brief Whether this Build takes a dump. Call once a Build. */
		bool DumpWanted();
		void DumpHeader(const RE::NiPoint3& a_nearPoint, float a_near);
		void DumpFinish();
		/** @brief What a dump hands the next full judge. */
		struct RootDumpInput
		{
			std::uint32_t frame = ~0u;
			bool log = false;
			bool capture = false;
			std::uint32_t captureId = 0;
			bool listsRead = false;
			ankerl::unordered_dense::set<const void*> listEntries;
		};
		/** @brief A dump whose roots no judge has written yet hands its destinations to the next one's. */
		static void JoinRootDumps(const RootDumpInput& a_older, RootDumpInput& a_newer);
		// Posted by DumpFinish, taken by DumpJudgedRoots. Every full judge looks, dump or not, so it must not be a lock.
		org::async::JoiningSlot<RootDumpInput, &JoinRootDumps> rootDumpInput;
		std::atomic<std::uint64_t> dumps{ 0 };  // ProgramsVersion counts them: each has every root judged again
		/** @brief Writes the engine's scene list entries by room, and fills a_input's entry set. */
		void DumpSceneLists(RootDumpInput& a_input);
		/** @brief "room i" (its index in the graph's list), or "unbound". */
		std::string RoomLabel(const void* a_room) const;
		template <class... A>
		void Note(std::format_string<A...> a_format, A&&... a_args)
		{
			if (dump.active)
				dump.lines.push_back(std::format(a_format, std::forward<A>(a_args)...));
		}

		/**
		 * @brief The capture's portal history: the walk's row, and the graph's description when it is new to the window or changed
		 * (Diagnostics/PortalHistoryWalk.cpp). At AfterBuild.
		 */
		void NoteHistory();
		/** @brief The graph timeline's events: a new graph, or changed rooms, portals or occluders. Every Build. */
		void NoteTimeline(const void* a_graph, bool a_newGraph, bool a_roomsChanged);
		std::string DescribeGraph(const void* a_graph, std::string_view a_why) const;
		struct HistoryState
		{
			std::uint32_t window = 0;                                                // the capture whose window the graph was last described in
			std::uint64_t signature = 0;                                             // the described graph's version and counts
			ankerl::unordered_dense::map<const void*, std::array<float, 4>> bounds;  // each room's world bound as last noted
			const void* timelineGraph = nullptr;
			std::uint32_t timelineRooms = 0, timelinePortals = 0, timelineOccluders = 0;
		};
		HistoryState history;

		Frame frame;  // the engine walk's: the game camera's view, what the engine's own questions read
		Camera camera;
		std::array<std::byte, 0x188> walkCamera{};            // a copy walk's camera bytes
		RE::NiPoint3 nearPoint{};                             // the last Build's near-plane centre
		std::shared_ptr<const Portals::GraphCopy> graphCopy;  // Build's copy of the graph, for its context
		// The engine's shape scratch. States are 0 untested, 1 accepted, 2 rejected, reset before each walk (AE 13409). Edge flags persist
		// across frames.
		ankerl::unordered_dense::map<const void*, Flags> edgeFlags;
		ankerl::unordered_dense::map<const void*, std::uint32_t> states;
		ankerl::unordered_dense::map<const void*, BoxScratch> boxes;
		ankerl::unordered_dense::set<const void*> crossed;  // portals keyed this frame
		Program temp;                                       // the engine's temp frustum (AE 414665)
		const void* edgeGraph = nullptr;                    // the graph edgeFlags are for
		/** @brief Logs, once, a read of the walk's own state from another thread than the walk's, whose next walk rewrites it. */
		void NoteWalkRead() const;
		std::atomic<std::thread::id> walkThread{};            // Build's thread
		std::shared_ptr<const Portals::RoomIndex> roomIndex;  // room -> index, for the walk's contexts
		std::vector<const void*> roomList;                    // the graph's rooms roomIndex was built from, in order
		// A portal shared node, with the rooms of the first portal found with it (null: unbound space).
		using SharedNode = Portals::GraphCopy::Shared;
		std::vector<SharedNode> sharedNodes;                       // the graph's portals' shared nodes: graph portals, then each room's
		std::shared_ptr<const Portals::RoomIndex> sharedPrograms;  // shared node -> program, for the walk's contexts
		std::vector<const void*> alwaysRenderList;                 // the graph's always-render children alwaysRender was built from
		std::shared_ptr<const ankerl::unordered_dense::set<const void*>> alwaysRender;
		std::uint64_t graphVersion = 0;                   // bumped with every new graph or room list
		std::atomic<std::uint64_t> graphListWrites{ 1 };  // NoteGraphLists
		std::uint64_t graphListsRead = 0;                 // graphListWrites when Build last read the lists
		std::atomic<std::uint64_t> graphsEnded{ 0 };      // NoteGraphEnded
		std::uint64_t edgeGraphEnded = 0;                 // graphsEnded when Build took edgeGraph
		Portals::ContextHold mainContext;
		std::uint64_t contextGeneration = 0;

		// A replaced VisibleSet is freed at a later publish once no VisibleSetHold can have it.
		std::atomic<bool> publishVisible{ false };
		org::async::PublishedValue<const VisibleSet> visibleSet;
		std::shared_ptr<const VisibleSet> visibleOwned;          // Build's thread: the set it published last
		std::shared_ptr<const VisibleSet::GraphKeys> graphKeys;  // reused while graphVersion and the graph's counts hold
		Reports::Window visibleReports;                          // RoomVisibility's line every 300 sets

		/** @brief The main walk's cost, logged every report window. Build's thread. */
		struct WalkReport
		{
			std::uint32_t walks = 0;
			double sumMs = 0.0, maxMs = 0.0, sumCopyMs = 0.0, maxCopyMs = 0.0;
			std::uint64_t sumRooms = 0, sumWords = 0;
			std::uint32_t maxRooms = 0, graphRooms = 0;
			std::size_t copyObjects = 0, copyBytes = 0;
			Reports::Window window;
			void Add(double a_ms, double a_copyMs, std::uint32_t a_rooms, std::uint32_t a_graphRooms, std::size_t a_words, const Portals::GraphCopy* a_copy);
		};
		WalkReport walkReport;

		/** @brief BSParabolicCullingProcess's view test (TestBaseVisibility3, AE 108606). */
		struct Parabolic
		{
			Vec3 centre;
			float radius = 0.0f;
			std::array<float, 4> plane{};  // through the light, along its camera's forward (AE 108602)
			bool bothSides = false;        // +0x30200 set
		};
		static bool ParabolicVisible(const Parabolic& a_parabolic, const void* a_portal);
		const Parabolic* parabolic = nullptr;  // set during a light's walk
		Frame lightFrame;
		ankerl::unordered_dense::set<const void*> lightCrossed;
		ankerl::unordered_dense::map<const void*, Flags> lightEdgeFlags;  // the last light walk's copy of edgeFlags
		bool lightFlagsPending = false;
		std::array<std::byte, 0x188> lightCamera{};
	};
}
