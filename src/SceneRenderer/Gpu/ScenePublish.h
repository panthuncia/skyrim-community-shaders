#pragma once

#include "SceneRenderer/Api/LightRecords.h"
#include "SceneRenderer/Gpu/PlacementRows/BillboardRow.h"
#include "SceneRenderer/Gpu/SceneSteps.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "Simulation/Publication.h"

#include <ankerl/unordered_dense.h>

namespace RE
{
	class BSGeometry;
	class BSLight;
	class NiAVObject;
	class NiNode;
}

namespace SceneRenderer::SceneCapture
{
	struct Update;
	struct Records;
}

/**
 * @brief The simulation publication's scene family. It publishes the half of a placement row that the actor and object families don't:
 * the sun entry, the LOD fade node and the forward sort key. It also publishes placements, shading inputs, bounds and lights.
 *
 * Hooks read a value on the writer's thread right after the write and log it for the lane (SceneValueLane.h). At each sampling job's cut
 * the lane makes an immutable table, so the job reads no engine memory while the engine edits the scene. See
 * docs/development/dclf-architecture.md.
 */
namespace SceneRenderer::ScenePublish
{
	/** @brief sunEntry, lodFadeNode and forwardSort. */
	inline constexpr std::size_t kHalfFloats = 12;
	static_assert(offsetof(BindlessPlacement, forwardSort) + 16 == sizeof(BindlessPlacement) && offsetof(BindlessPlacement, sunEntry) + kHalfFloats * 4 == sizeof(BindlessPlacement));

	struct OtherHalf
	{
		float half[kHalfFloats];
		float layerFade[4];  // for a geometry with a layer row (WriteLayer)
	};

	struct Entry
	{
		RE::NiPointer<RE::BSGeometry> geometry;
		RE::NiPointer<RE::NiAVObject> listedRoot;
		bool layer = false;
	};

	/** @brief The geometry and its listed root. A geometry can be kept twice, as a mover and as a root's dependent. */
	using EntryKey = std::pair<const void*, const void*>;
	struct EntryKeyHash
	{
		using is_avalanching = void;
		std::uint64_t operator()(const EntryKey& a_key) const noexcept
		{
			return ankerl::unordered_dense::hash<std::uint64_t>{}(reinterpret_cast<std::uintptr_t>(a_key.first) ^
																  (reinterpret_cast<std::uintptr_t>(a_key.second) * 0x9E3779B97F4A7C15ull));
		}
	};

	/** @brief FrameValues' kept geometries at one plan. */
	struct Kept
	{
		std::vector<Entry> entries;  // the first of two equal ones counts
		std::uint64_t version = 0;
		Kept() = default;
		Kept(const Kept&) = delete;
		Kept& operator=(const Kept&) = delete;
		/** @brief Hands the engine references to the retire lane. */
		~Kept();
	};

	/** @brief Whether the main thread writes a_reference's objects: the player's parts and the projectiles. */
	bool MainOwner(const void* a_reference, RE::FormType a_type);

	enum class ChainState : std::uint8_t
	{
		Known,
		OutOfWorld,  // left the world, or came into it after the asker's table
		Unknown,     // never seen: a hook coverage gap
		Pending      // its attach isn't in the tree yet, or the engine's world update has not placed it
	};

	/** @brief An in-world geometry's transform half, for one without an actor or object record. */
	struct Placement
	{
		float transform[28]{};
		PlacementRows::Turn turn;   // under billboards. transform then holds the unturned values
		bool moving = false;        // world differs from the previous world the draw uses
		bool drawnIsWorld = false;  // LOD: the draw's previous world is the current one
		// Palette rows of a skin that no actor record has (a book's pages, an NPC's written skins).
		std::shared_ptr<const std::vector<std::array<float, 4>>> palette;
		std::uint64_t write = 0;  // for SampledWrite
	};

	struct SceneValues;

	/** @brief The scene's values as of one cut. Immutable. */
	struct SceneTable
	{
		std::shared_ptr<const SceneValues> values;
		// Since the table before: the move keys of kept rows whose other half changed, and the geometries whose placement was written.
		std::shared_ptr<const std::vector<const void*>> changed, placed;
		std::uint64_t number = 0;
		std::uint64_t floor = 0;  // every attach numbered below it is in it

		/** @brief a_out is unusable unless Known. a_layer: the geometry has a layer row. */
		ChainState Compose(const void* a_geometry, const void* a_listedRoot, bool a_layer, OtherHalf& a_out) const;
		/** @brief What Compose found missing, for a log. */
		std::string ExplainCompose(const void* a_geometry, const void* a_listedRoot) const;
		std::string ExplainBound(const void* a_node) const;
		ChainState Missing(const void* a_object) const;
		/** @brief Null in a_out unless Known. Pending until the engine's world update has placed a new geometry. */
		ChainState PlacementOf(const void* a_geometry, const Placement*& a_out) const;
		/** @brief a_geometry is the property's: if it left the world, so did the property. */
		ChainState ShadingOf(const void* a_property, const void* a_geometry, LightingShadingInputs& a_out) const;
		/** @brief Centre and radius of a watched node. */
		ChainState BoundOf(const void* a_node, float (&a_out)[4]) const;
	};

	struct SceneStep
	{
		static constexpr auto kFamily = Simulation::Publication::Family::Scene;
		// By BSLight, as of the seal: those queued for the shadow scene node's lists and not for removal.
		using Lights = ankerl::unordered_dense::map<const void*, LightRecord>;
		std::shared_ptr<const Lights> lights;  // null before the first seal
	};

	/** @brief At plugin load, after Simulation::Publication::Install. */
	void InstallScene();

	/** @brief Main thread, after adopting a sampling job's plans. The lane makes the job's table. Never waits. */
	std::shared_ptr<const Promised<SceneTable>> SendCut();

	/** @brief Called on the main thread with each cut's table. Its WhenMade reader runs on the lane ahead of frame work, so it only copies. */
	using CutFollower = void (*)(const Promised<SceneTable>& a_table);
	/** @brief At install, before the first cut. */
	void FollowCuts(CutFollower a_follower);

	/** @brief The sampling job, when FrameValues' kept set changed. */
	void Keep(std::shared_ptr<const Kept> a_kept);

	/** @brief An object's chain as its last in-world attach or edit left it. */
	struct ChainFacts
	{
		const void* owner = nullptr;  // the nearest reference on the chain, itself included (a key)
		RE::FormType ownerType = RE::FormType::None;
		RE::FormID ownerID = 0;
		std::vector<const void*> keys;  // the move keys its writers publish under
	};

	/** @brief Any thread. An object out of the world answers with itself and the owner it left with. */
	ChainState ChainFactsOf(const void* a_object, ChainFacts& a_out);

	/** @brief Any thread, for a log: the names of a_object and up to a_most nodes above it. */
	std::string NamesOf(const void* a_object, std::size_t a_most);

	/** @brief Any thread. Whether a_node is a_geometry or above it. */
	ChainState OnChainOf(const void* a_geometry, const void* a_node, bool& a_under);

	/**
	 * @brief Any thread. Moves with every edit of a gate and every link with a gate at an end, but not when a subtree moves between
	 * plain nodes under different gates. Read it before GateFactsOf, so an answer kept under it is never older than it.
	 */
	std::uint64_t GatesVersion();

	/** @brief A node the portal culls act on. */
	struct GateNode
	{
		enum class Kind : std::uint8_t
		{
			Room,       // BSMultiBoundRoom
			Shared,     // BSPortalSharedNode
			MultiBound  // BSMultiBoundNode (the exact class)
		};
		const void* node = nullptr;  // a key, never followed
		Kind kind = Kind::Room;
		std::uint8_t cullingMode = 0;  // a room's or multibound node's BSCPCullingType
		bool shape = false;            // a multibound node with a multibound shape and without kAlwaysDraw
	};

	/** @brief Any thread. Compares the vtable, so only the exact classes count. */
	std::optional<GateNode::Kind> GateKindOf(const RE::NiAVObject& a_node);

	/** @brief An object's chain as the portal culls see it. */
	struct GateFacts
	{
		std::vector<const void*> chain;  // the object, then its parents, nearest first (at most Engine::kMaxParentDepth)
		std::vector<GateNode> gates;     // nearest first
	};

	/** @brief Any thread. OutOfWorld: the chain is a_object alone. Pending: ask again. */
	ChainState GateFactsOf(const void* a_object, GateFacts& a_out);

	struct NearestGate
	{
		ChainState state = ChainState::Unknown;
		std::uint32_t hit = 0;      // the nearest gate's a_test answer that isn't kNoGateHit
		const void* top = nullptr;  // the chain's last node, a_object itself when out of the world
	};
	inline constexpr std::uint32_t kNoGateHit = ~std::uint32_t{ 0 };

	/** @brief Any thread. The nearest gate a_test accepts, for each object. One tree version answers all, and shared ancestors are walked once. */
	void NearestGatesOf(std::span<const void* const> a_objects, std::uint32_t (*a_test)(const void* a_context, const void* a_node), const void* a_context,
		std::span<NearestGate> a_out);

	/** @brief Main thread, for diagnostics. May be null. */
	std::shared_ptr<const SceneTable> NewestTable();

	enum class ReadKind : std::uint8_t
	{
		Mover,
		Written,  // a written or settling item
		Root      // a root's dependent
	};

	/** @brief Any thread. A row's other half could not be composed. */
	void NoteMissing(ReadKind a_kind) noexcept;

	// The Note and Publish calls below read the values on the writer's thread, right after the write.
	/** @brief A fade node's current fade, LOD type or kIgnoreFade may have changed with no update pushed: NoteUpdate publishes an update's. */
	void NoteFade(const void* a_fadeNode);

	/** @brief At SceneTracker::PushUpdate. Reads what the update's fields name. */
	void NoteUpdate(const SceneCapture::Update& a_update);

	/** @brief After a particle system's update. Inside the Particles job its keys are published at the job's end, when all bounds are written. */
	void NoteParticleSystem(const RE::NiAVObject* a_system);

	/** @brief When SceneWriterFramework is elected. */
	void SubscribeWriters();

	/** @brief The property's material alpha may have changed. */
	void NoteMaterialAlpha(const RE::BSShaderProperty& a_property);

	/** @brief The placements that one publish read, for a caller that keeps values of its own. */
	struct PlacesRead
	{
		struct Place
		{
			float transform[28]{};
			PlacementRows::Turn turn;
			bool moving = false, drawnIsWorld = false;
			std::uint32_t paletteAt = 0, paletteRows = 0;  // in palettes. No rows: no skin, or its bones can't be read
		};
		ankerl::unordered_dense::map<const void*, Place> places;
		std::vector<std::array<float, 4>> palettes;

		void Clear()
		{
			places.clear();
			palettes.clear();
		}
	};

	/** @brief A writer moved a_key: publishes the watched bounds and placements that answer to it. a_read: takes the placements too. */
	void PublishBounds(const void* a_key, PlacesRead* a_read = nullptr);

	/** @brief After NiAVObject::Update: everything under a_node, whatever its keys. */
	void PublishPlacementsUnder(const void* a_node);

	/** @brief Main thread, at the capture, with HDT-SMP: reads the skins no actor owns. */
	void PublishPhysicsSkins();

	/** @brief Set once, by FrameValues. */
	using PlacementSampler = PlacementRows::Turn (*)(const RE::BSGeometry&, BindlessPlacement& a_row, bool& a_moving, bool& a_drawnIsWorld);
	void SetPlacementSampler(PlacementSampler a_sample);

	/** @brief The property's shading inputs changed. Call before queuing the change, so the sample it starts finds them. */
	void PublishShading(const RE::BSShaderProperty* a_property);

	/** @brief a_colour, which emissive colours may point at, changed. */
	void PublishEmittance(const RE::NiColor* a_colour);

	/**
	 * @brief Right after the engine attached a_child.
	 * @param a_ticket SceneCapture::NextSequence, taken under an open SequenceHold before a_inWorld was read.
	 * @param a_captured a_child's capture under a_ticket, or null to walk the subtree again.
	 * @param a_slot a_child's slot in its parent then.
	 */
	void NoteAttached(const RE::NiAVObject* a_child, const RE::NiAVObject* a_parent, bool a_inWorld, std::uint64_t a_ticket,
		const std::shared_ptr<SceneCapture::Records>& a_captured, std::uint32_t a_slot);

	/** @brief Once, with the world root's capture, which an open SequenceHold spans. Brings what hangs there without an attach of its own. */
	void NoteWorldRoot(const RE::NiAVObject& a_root, const std::shared_ptr<SceneCapture::Records>& a_captured);

	/** @brief Right before the engine detaches a_child. The cost does not depend on the subtree's size. */
	void NoteDetaching(const RE::NiAVObject* a_child, const RE::NiAVObject* a_parent, bool a_inWorld);

	/** @brief Right after, on the same thread. The caller holds a_child. */
	void NoteDetached(const RE::NiAVObject& a_child, const RE::NiAVObject& a_parent);

	/** @brief The engine gave a_node another world bound. */
	void NoteBound(const RE::NiAVObject& a_node);

	/** @brief The engine moved children of a_node to other slots. */
	void NoteSlots(const RE::NiNode& a_node);

	/**
	 * @brief a_root entered a portal graph's always-render lists or left the last of them. That is an attach or detach for a root without
	 * a parent. One with a parent follows its child edits.
	 */
	void NoteAlwaysRender(const RE::NiAVObject& a_root, bool a_listed);

	/** @brief The [SimPub] scene part. */
	std::string Stats();
}
