#pragma once

// What crosses from the coordinator to the frame with a publication: the immutable ScenePublication, and the
// publication log's per-publication deltas. Made on the scene lane, read by both halves once installed.

#include "Snapshot/Holders.h"

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "SceneRenderer/Api/FrameValues.h"
#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/Render/SceneCoverage.h"
#include "SceneRenderer/Scene/Model/HeldVersion.h"
#include "SceneRenderer/Scene/Model/Lookups.h"
#include "SceneRenderer/Scene/Model/SceneSet.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/LightingConstants.h"

namespace SceneRenderer
{
	struct PipelineCatalog;
	struct EntrySpace;

	/** @brief The counts a scene revision sizes by besides its publication's own tables, lookups and catalog. */
	struct RevisionRequest
	{
		std::uint32_t pipelines = 0;
		std::size_t shadowSlotKeys = 0, shadowKeys = 0;
	};

	/**
	 * @brief The newest tables and lookups, for a reader off the frame's path such as texture streaming. It is not the publication,
	 * so the retirement chain stays on the frame's path. The pieces' last releases are safe on any thread.
	 */
	struct PublishedScene
	{
		HeldTables<"the newest tables, for readers off the frame"> tables;
		std::shared_ptr<const Lookups> lookups;
	};
	PublishedScene LatestPublishedScene();

	/** @brief Why a bound object waits to join the set. The logs print the numbers too. */
	enum class WaitReason : std::uint8_t
	{
		Pipeline,
		Material,
		ShadowMask,
		SharedLookups,
		Geometry,
		DecalSlot,
		LayerPartner,
		ShadowPipelines,
		ReflectionPipeline,
		Constants,
		BufferGrowth,
		RefractionPipeline,
		PastShadowBuffers,
		ShadowDiffuse,
		Count
	};
	inline constexpr std::size_t kSetWaitReasons = static_cast<std::size_t>(WaitReason::Count);

	struct WaitReasonRow
	{
		WaitReason reason;
		const char* name;  // for the logs
		bool transient;    // a load's objects settle from it by themselves, so a load's hold waits for it
	};
	inline constexpr std::array<WaitReasonRow, kSetWaitReasons> kSetWaits{ {
		{ WaitReason::Pipeline, "pipeline", true },
		{ WaitReason::Material, "material", true },
		{ WaitReason::ShadowMask, "shadow mask", true },
		{ WaitReason::SharedLookups, "shared lookups", true },
		{ WaitReason::Geometry, "geometry", true },
		{ WaitReason::DecalSlot, "decal slot", false },
		{ WaitReason::LayerPartner, "layer partner", false },
		{ WaitReason::ShadowPipelines, "shadow pipelines", true },
		{ WaitReason::ReflectionPipeline, "reflection pipeline", false },
		{ WaitReason::Constants, "constants", true },
		{ WaitReason::BufferGrowth, "scene buffers' growth", true },
		{ WaitReason::RefractionPipeline, "refraction pipeline", false },
		{ WaitReason::PastShadowBuffers, "past the scene buffers (shadow)", true },
		{ WaitReason::ShadowDiffuse, "shadow diffuse", true },
	} };
	static_assert([] {
		for (std::size_t why = 0; why < kSetWaitReasons; ++why)
			if (kSetWaits[why].reason != static_cast<WaitReason>(why))
				return false;
		return true;
	}(),
		"kSetWaits has one row for each WaitReason, in its order");

	/** @brief Everything a frame reads of the scene, complete and immutable. The game half installs the newest one whole. */
	struct ScenePublication
	{
		std::uint64_t sequence = 0;
		std::uint32_t commitFrame = 0;  // the scene frame of the commit it applies (CommitSet's; stats and the install delay)
		// The scene frame of the frame inputs its pass took. A pass that committed nothing still has, so a load's hold reads this.
		std::uint32_t passFrame = 0;
		// The map value its pass judged the scene by (FrameGlobals::mapHidesWorld).
		bool mapHidesWorld = false;
		std::uint32_t togglesGeneration = 0;  // the toggles generation that commit was made under (FrameInputs)
		// The frames use this toggle set while the publication is installed.
		ToggleSet toggles{};
		std::uint32_t tablesGeneration = 0;  // the tables' generation (GetTablesGeneration while it is the frame's)
		HeldTables<"scene publication (tables)"> tables;
		// Slots and imports retired after this node are freed once no publication up to it lives. Only the frame's path holds it,
		// so its holders are bounded by the frames in flight.
		HeldRetirement<"scene publication (retirement)"> retirementHold;
		std::shared_ptr<const SetSnapshot> claims;
		std::array<std::uint32_t, 3> lackingCount{};
		// Waiting slots by the first reason of their wait, read by a load's hold.
		std::array<std::uint32_t, kSetWaitReasons> waiting{};
		bool built = false;
		// The pass built the scene and no slot waits on a transient reason. The game half adds what only it sees.
		bool settled = false;
		// What the pass tracked, made only while SceneCoverage wants it, else null.
		std::shared_ptr<const SceneCoverage::Tracked> tracked;

		std::uint32_t TransientWaiting() const
		{
			std::uint32_t count = 0;
			for (std::size_t why = 0; why < kSetWaitReasons; ++why)
				count += kSetWaits[why].transient ? waiting[why] : 0u;
			return count;
		}
		// The lookups the draws were built with and the catalog they were resolved from.
		std::shared_ptr<const Lookups> lookups;
		std::shared_ptr<const PipelineCatalog> catalog;
		std::shared_ptr<const EntrySpace> entryCandidates;
		RevisionRequest revision;
		// The oldest event this is the first publication of, for event-to-adoption latency. 0 for none.
		std::uint64_t eventNs = 0;
		std::uint32_t eventFrame = 0;
		::Snapshot::Holders::Live<ScenePublication> live;  // the holder table's DCLF.ScenePublication row
	};
	inline ::Snapshot::VersionHolds::Record* HoldsOf(const ScenePublication& a_publication) { return a_publication.tables ? a_publication.tables->holds : nullptr; }
	template <::Snapshot::VersionHolds::SiteName Site>
	using HeldPublication = ::Snapshot::VersionHolds::Held<ScenePublication, Site>;

	/**
	 * @brief What FrameValues samples: per-frame movers, the sun entries of roots the walk took, and the slots it wrote in full.
	 * The tables hold no placement or palette, so these are the only rows the frames draw with. Its references are released on the main thread.
	 *
	 * A plan is a delta of the placement set. FrameValues applies every plan in order, so none may be skipped.
	 */
	struct PlacementPlan
	{
		struct Item
		{
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::NiAVObject> listedRoot;  // its listed root, the sun entry; none: the entry is unbounded
			std::uint32_t slot = kNoObjectSlot;
			std::uint32_t layerSlot = kNoObjectSlot;  // its layer's row (WriteLayer): the same placement, its layer property's fade node
			// A skin's palette block, 0 rows without one.
			std::uint32_t boneOffset = 0, boneRows = 0;
			// The skin partition the mirror holds, never dereferenced. RaceMenu's body morphs store a new partition straight into the skin
			// instance with no hook, so the producer compares against this and captures the geometry again when they differ.
			const void* skinPartition = nullptr;
			// The engine moves the first-person skeleton's translations into its root's space later in the game half (FUN_1414cb020), so the
			// producer never samples it. The game half takes its row at its start, before the shift.
			bool firstPerson = false;
			// A palette rows class's block is filled by the class's registration every frame, as for a particle system's quads.
			Api::FrameValueItemClass itemClass = Api::FrameValueItemClass::None;
			// The owner generations of its slot, its layer's slot and its palette block (SceneTables::slotGeneration, boneGeneration).
			// FrameValues continues a row or block only for the same owner, and drops an item whose owner a plan released.
			std::uint64_t slotGeneration = 0, layerGeneration = 0, blockGeneration = 0;
		};
		/** @brief An item as compared. Raw pointers, never dereferenced. */
		struct Key
		{
			const void* object = nullptr;
			std::uint32_t slot = kNoObjectSlot, layerSlot = kNoObjectSlot, boneOffset = 0, boneRows = 0;
			const void* sunEntry = nullptr;
			bool firstPerson = false;
			Api::FrameValueItemClass itemClass = Api::FrameValueItemClass::None;
			const void* skinPartition = nullptr;  // a new one plans the item again, so the producer compares against it
			// A new owner of the same slot or block plans the item again.
			std::uint64_t slotGeneration = 0, layerGeneration = 0, blockGeneration = 0;
			bool operator==(const Key&) const = default;
			static Key Of(const Item& a_item)
			{
				return { a_item.geometry.get(), a_item.slot, a_item.layerSlot, a_item.boneOffset, a_item.boneRows, a_item.listedRoot.get(), a_item.firstPerson,
					a_item.itemClass, a_item.skinPartition, a_item.slotGeneration, a_item.layerGeneration, a_item.blockGeneration };
			}
		};
		struct Root
		{
			RE::NiPointer<RE::NiAVObject> root;
			std::vector<Item> dependents;  // joined or changed (by geometry); their sun entry is the root's bound (listedRoot unused)
		};
		// Applied in this order: the owners released, what left, then what joined or changed.
		// The slots (ResetObject) and palette blocks (FreeBones) released since the last plan, with their owners' generations. No row or
		// block continues across them, and an item naming one is stale.
		std::vector<SceneTables::ReleasedOwner> slotsReleased, blocksReleased;
		std::vector<const void*> moversLeft;                              // by geometry
		std::vector<const void*> rootsLeft;                               // by node, with every dependent
		std::vector<std::pair<const void*, const void*>> dependentsLeft;  // (root node, geometry) of a root that stays
		std::vector<Item> movers;                                         // joined or changed (by geometry)
		std::vector<Root> roots;                                          // listed, or whose dependents joined or changed (by node)
		bool reset = false;                                               // the kept set is cleared first (the plan carries it whole)
		std::vector<Item> written;                                        // once, by the frame that takes the plan
		std::uint32_t slots = 0;                                          // the object slots the tables held
		std::uint32_t boneCapacity = 0;                                   // the palette rows their blocks span (SceneTables::BoneCapacity)
		std::uint64_t walk = 0;                                           // the walk that made it
	};

	// The bytes of a fade node a shading derive reads (BSTreeNode's wind fields end at +0x16C).
	inline constexpr std::size_t kDeriveNodeBytes = 0x170;

	/**
	 * @brief A slot whose shading FrameValues samples at the next frame start. Holds its property so the sample never reads a freed one,
	 * and its geometry so the sample can tell whether the property's fade node is alive (Lifetime::FadeNodeOf).
	 */
	struct ShadingItem
	{
		RE::NiPointer<RE::BSShaderProperty> property;  // a BSLightingShaderProperty (the layer's for a layer's slot), or an effect property
		RE::NiPointer<RE::BSGeometry> geometry;        // the slot's geometry
		std::uint32_t slot = kNoObjectSlot;
		std::uint32_t pass = 0;  // its pipeline's pass descriptor
		bool member = false;     // a resident record's (SampleShading's a_member)
		// As of the pass that named the slot, and not read again by the sample: a pass that sees other units names every slot again.
		EmissiveUnits emissive;
		// A shading contribution's derive input: a copy of the property's fade node, taken on the main thread (FrameValues::
		// CaptureDeriveNodes). Null when its flags have no contribution or it has no fade node.
		std::shared_ptr<const std::array<std::byte, kDeriveNodeBytes>> fadeNodeCopy;
	};

	/** @brief A fade root or component node whose seed FrameValues samples in the frame that first draws its generation. Holds the node. */
	struct FadeSeedItem
	{
		RE::NiPointer<RE::NiAVObject> node;
		std::uint32_t root = kNoFadeRoot;
		std::uint32_t generation = 0;
		std::uint32_t row = 0;
	};

	using ShadingFieldValue = Api::ShadingFieldValue;

	/**
	 * @brief What one publication's passes made for the frame, carried by the publication log in order. The frame takes them up to the
	 * publication it installs.
	 */
	struct PublicationDeltas
	{
		std::uint64_t publication = 0;  // its publication's sequence
		std::uint64_t eventNs = 0;
		std::uint32_t eventFrame = 0;
		std::uint64_t stamp = 0;  // Holders::WorldStamp at its pass's start: the frame side lets go of an ended world's unread
		std::vector<const RE::BSGeometry*> joined;
		std::vector<std::shared_ptr<const PlacementPlan>> plans;
		std::vector<ShadingItem> shading;
		std::vector<std::vector<FadeSeedItem>> componentSeeds;  // by coordinator component (Api::CoordinatorComponentId)
		std::vector<const RE::NiAVObject*> switches;
		bool switchResync = false;
		std::vector<std::shared_ptr<const void>> retiredImports;
		std::array<std::vector<Api::ClassMemberChange>, Extensions::kPublishedEntryClasses> classMembers;
		std::vector<std::vector<std::shared_ptr<const void>>> componentDeltas;
	};

	/**
	 * @brief A pass that changed none of these publishes nothing.
	 * A table or log that a publication carries needs a member here, or DeltasPending. Otherwise a pass that changed only that publishes nothing.
	 */
	struct PublishKey
	{
		std::uint64_t tablesGeneration = 0;
		std::uint64_t changeLog = 0;
		std::uint64_t geometryLog = 0;
		std::uint64_t materialLog = 0;
		std::uint64_t extrasLog = 0;
		std::uint64_t versionCounter = 0;
		std::uint64_t constantsStamp = 0;
		std::uint64_t familyStamps = 0;
		std::uint64_t objects = 0;
		std::uint64_t geometries = 0;
		std::uint64_t pipelines = 0;
		std::uint64_t materials = 0;
		std::uint64_t entryCandidates = 0;
		std::uint64_t commitToggles = 0;
		std::uint64_t streamRows = 0;
		std::array<std::uint64_t, 6> lookups{};
		const void* catalog = nullptr;
		bool operator==(const PublishKey&) const = default;

		/** @brief The report's name of each member. */
		static constexpr std::array<const char*, 17> kNames{ "tables generation", "change log", "geometry log", "material log", "extras log",
			"version counter", "constants stamp", "family stamps", "objects", "geometries", "pipelines", "materials", "entry candidates", "commit toggles",
			"stream rows", "lookups", "catalog" };
		/** @brief Whether each member differs, in kNames' order. */
		std::array<bool, kNames.size()> Moved(const PublishKey& a_before) const
		{
			return { tablesGeneration != a_before.tablesGeneration, changeLog != a_before.changeLog, geometryLog != a_before.geometryLog,
				materialLog != a_before.materialLog, extrasLog != a_before.extrasLog, versionCounter != a_before.versionCounter,
				constantsStamp != a_before.constantsStamp, familyStamps != a_before.familyStamps, objects != a_before.objects,
				geometries != a_before.geometries, pipelines != a_before.pipelines, materials != a_before.materials,
				entryCandidates != a_before.entryCandidates, commitToggles != a_before.commitToggles, streamRows != a_before.streamRows,
				lookups != a_before.lookups, catalog != a_before.catalog };
		}
	};
	namespace Scene
	{
		/** @brief 0 past the column. */
		inline std::uint8_t PhasesIn(const SceneTables& a_tables, std::uint32_t a_slot) { return a_slot < a_tables.setPhases.size() ? a_tables.setPhases[a_slot] : std::uint8_t{ 0 }; }
		/** @brief Whether the pipeline is compiled into the set for the slot's current key. */
		inline bool PipelineDrawableIn(const SceneTables& a_tables, const Lookups& a_lookups, std::uint32_t a_pipeline)
		{
			return a_pipeline < a_tables.pipelines.size() && a_pipeline < a_lookups.pipelines.size() && a_lookups.pipelines[a_pipeline].setIndex != Lookups::kNone &&
			       a_lookups.pipelines[a_pipeline].key == a_tables.pipelines[a_pipeline];
		}
	}
}
