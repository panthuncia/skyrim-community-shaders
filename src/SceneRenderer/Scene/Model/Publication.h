#pragma once

// What a publication carries from the coordinator to the frame, and the publication log's deltas. Made on the scene lane, read by both
// halves once installed.

#include "Snapshot/Holders.h"

#include <array>
#include <cstdint>
#include <memory>
#include <tuple>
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

	/** @brief What a scene revision sizes by besides its publication's own parts. */
	struct RevisionRequest
	{
		std::uint32_t pipelines = 0;
		std::size_t shadowSlotKeys = 0, shadowKeys = 0;
	};

	/**
	 * @brief The newest tables and lookups for a reader off the frame's path, such as texture streaming, which so holds no retirement node.
	 * Their last releases are safe on any thread.
	 */
	struct PublishedScene
	{
		HeldTables<"the newest tables, for readers off the frame"> tables;
		std::shared_ptr<const Lookups> lookups;
	};
	PublishedScene LatestPublishedScene();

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
		const char* name;
		bool transient;  // it passes by itself, so a load's hold waits for it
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

	/** @brief What a frame reads of the scene, complete and immutable. */
	struct ScenePublication
	{
		std::uint64_t sequence = 0;
		std::uint32_t commitFrame = 0;  // of the commit it applies, for stats
		// Of its pass's frame inputs, set even when the pass committed nothing. A load's hold reads it.
		std::uint32_t passFrame = 0;
		bool mapHidesWorld = false;
		std::uint32_t togglesGeneration = 0;  // of the commit
		ToggleSet toggles{};
		std::uint32_t tablesGeneration = 0;
		HeldTables<"scene publication (tables)"> tables;
		// Slots and imports retired after this node are freed once no older publication lives. Only the frame's path holds it, so its
		// holders are bounded by the frames in flight.
		HeldRetirement<"scene publication (retirement)"> retirementHold;
		std::shared_ptr<const SetSnapshot> claims;
		std::array<std::uint32_t, 3> lackingCount{};
		// By the first reason of the wait, for a load's hold.
		std::array<std::uint32_t, kSetWaitReasons> waiting{};
		bool built = false;
		// The pass built the scene and no slot waits on a transient reason.
		bool settled = false;
		// Null outside a load's hold, since the copy costs the scene lane time.
		std::shared_ptr<const SceneCoverage::Tracked> tracked;

		std::uint32_t TransientWaiting() const
		{
			std::uint32_t count = 0;
			for (std::size_t why = 0; why < kSetWaitReasons; ++why)
				count += kSetWaits[why].transient ? waiting[why] : 0u;
			return count;
		}
		std::shared_ptr<const Lookups> lookups;
		std::shared_ptr<const PipelineCatalog> catalog;
		std::shared_ptr<const EntrySpace> entryCandidates;
		RevisionRequest revision;
		// For the event-to-adoption latency: the oldest event this is the first publication of, 0 for none.
		std::uint64_t eventNs = 0;
		std::uint32_t eventFrame = 0;
		::Snapshot::Holders::Live<ScenePublication> live;
	};
	inline ::Snapshot::VersionHolds::Record* HoldsOf(const ScenePublication& a_publication) { return a_publication.tables ? a_publication.tables->holds : nullptr; }
	template <::Snapshot::VersionHolds::SiteName Site>
	using HeldPublication = ::Snapshot::VersionHolds::Held<ScenePublication, Site>;

	/**
	 * @brief What FrameValues samples, which is all the frames draw placement and palettes with: per-frame movers, the sun entries of roots
	 * the walk took, and the slots it wrote in full. Its references are released on the main thread.
	 *
	 * Each plan is a delta, applied in order, so none may be skipped.
	 */
	struct PlacementPlan
	{
		struct Item
		{
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::NiAVObject> listedRoot;  // its sun entry. None leaves the entry unbounded
			std::uint32_t slot = kNoObjectSlot;
			std::uint32_t layerSlot = kNoObjectSlot;  // the same placement with its layer property's fade node
			std::uint32_t boneOffset = 0, boneRows = 0;
			// Never dereferenced. RaceMenu's body morphs store a new partition into the skin instance with no hook, so the producer compares
			// with this and captures the geometry again.
			const void* skinPartition = nullptr;
			// The engine moves the first-person skeleton into its root's space later in the game half (AE 107123), so the game half takes the
			// row at its start and the producer never samples it.
			bool firstPerson = false;
			// The class's registration fills its block every frame, as for a particle system's quads.
			Api::FrameValueItemClass itemClass = Api::FrameValueItemClass::None;
			// Owner generations (SceneTables::slotGeneration, boneGeneration). FrameValues continues a row or block only for the same owner.
			std::uint64_t slotGeneration = 0, layerGeneration = 0, blockGeneration = 0;
		};
		/** @brief Never dereferenced. */
		struct Key
		{
			const void* object = nullptr;
			std::uint32_t slot = kNoObjectSlot, layerSlot = kNoObjectSlot, boneOffset = 0, boneRows = 0;
			const void* sunEntry = nullptr;
			bool firstPerson = false;
			Api::FrameValueItemClass itemClass = Api::FrameValueItemClass::None;
			const void* skinPartition = nullptr;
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
			std::vector<Item> dependents;  // by geometry. Their sun entry is the root's bound, not listedRoot
		};
		// In the order they are applied: the owners released, what left, then what joined or changed. An item naming a released owner is stale.
		std::vector<SceneTables::ReleasedOwner> slotsReleased, blocksReleased;
		std::vector<const void*> moversLeft;
		std::vector<const void*> rootsLeft;                               // with every dependent
		std::vector<std::pair<const void*, const void*>> dependentsLeft;  // (root node, geometry) of a root that stays
		std::vector<Item> movers;
		std::vector<Root> roots;    // listed, or with a dependent that joined or changed
		bool reset = false;         // the plan carries the whole set
		std::vector<Item> written;  // once, by the frame that takes the plan
		std::uint32_t slots = 0;
		std::uint32_t boneCapacity = 0;  // the palette rows their blocks span
		std::uint64_t walk = 0;
	};

	// What a shading derive reads of a fade node: BSTreeNode's wind fields end at +0x16C.
	inline constexpr std::size_t kDeriveNodeBytes = 0x170;

	/**
	 * @brief A slot whose shading FrameValues samples at the next frame start. The geometry tells whether the property's fade node is alive
	 * (Lifetime::FadeNodeOf).
	 */
	struct ShadingItem
	{
		RE::NiPointer<RE::BSShaderProperty> property;  // the layer's for a layer's slot
		RE::NiPointer<RE::BSGeometry> geometry;
		std::uint32_t slot = kNoObjectSlot;
		std::uint32_t pass = 0;  // its pipeline's
		bool member = false;     // a resident record's
		// As of the pass that named the slot. A pass that sees other units names every slot again.
		EmissiveUnits emissive;
		// A main-thread copy of the property's fade node for a shading contribution's derive (FrameValues::CaptureDeriveNodes), else null.
		std::shared_ptr<const std::array<std::byte, kDeriveNodeBytes>> fadeNodeCopy;
	};

	/** @brief A fade root or component node whose seed FrameValues samples in the frame that first draws its generation. */
	struct FadeSeedItem
	{
		RE::NiPointer<RE::NiAVObject> node;
		std::uint32_t root = kNoFadeRoot;
		std::uint32_t generation = 0;
		std::uint32_t row = 0;
	};

	using ShadingFieldValue = Api::ShadingFieldValue;

	/** @brief What a publication's passes made for the frame, which takes the log in order up to the one it installs. */
	struct PublicationDeltas
	{
		std::uint64_t publication = 0;
		std::uint64_t eventNs = 0;
		std::uint32_t eventFrame = 0;
		std::uint64_t stamp = 0;  // at its pass's start, so the frame side can let go of an ended world's
		std::vector<const RE::BSGeometry*> joined;
		std::vector<std::shared_ptr<const PlacementPlan>> plans;
		std::vector<ShadingItem> shading;
		std::vector<std::vector<FadeSeedItem>> componentSeeds;  // by Api::CoordinatorComponentId
		std::vector<const RE::NiAVObject*> switches;
		bool switchResync = false;
		std::vector<std::shared_ptr<const void>> retiredImports;
		std::array<std::vector<Api::ClassMemberChange>, Extensions::kPublishedEntryClasses> classMembers;
		std::vector<std::vector<std::shared_ptr<const void>>> componentDeltas;
	};

	/** @brief An initializer that leaves it out doesn't compile. */
	template <class T>
	struct Needed
	{
		T value;
		constexpr Needed(T a_value) : value(a_value) {}
		bool operator==(const Needed&) const = default;
	};

	/** @brief A pass publishes only when one of these moved, so what a publication carries needs a member here or in DeltasPending. */
	struct PublishKey
	{
		Needed<std::uint64_t> tablesGeneration;
		Needed<std::uint64_t> changeLog;
		Needed<std::uint64_t> geometryLog;
		Needed<std::uint64_t> materialLog;
		Needed<std::uint64_t> extrasLog;
		Needed<std::uint64_t> versionCounter;
		Needed<std::uint64_t> constantsStamp;
		Needed<std::uint64_t> familyStamps;
		Needed<std::uint64_t> objects;
		Needed<std::uint64_t> geometries;
		Needed<std::uint64_t> pipelines;
		Needed<std::uint64_t> materials;
		Needed<std::uint64_t> entryCandidates;
		Needed<std::uint64_t> commitToggles;
		Needed<std::uint64_t> streamRows;
		Needed<Lookups::Key> lookups;
		Needed<const void*> catalog;
		bool operator==(const PublishKey&) const = default;

		static constexpr std::array kNames{ "tables generation", "change log", "geometry log", "material log", "extras log", "version counter", "constants stamp",
			"family stamps", "objects", "geometries", "pipelines", "materials", "entry candidates", "commit toggles", "stream rows", "lookups", "catalog" };
		/** @brief In kNames' order. */
		std::array<bool, kNames.size()> Moved(const PublishKey& a_before) const
		{
			// Names every member, so a new one doesn't compile until it is here and in kNames.
			const auto members = [](const PublishKey& a_key) {
				const auto& [m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15, m16] = a_key;
				return std::tie(m0, m1, m2, m3, m4, m5, m6, m7, m8, m9, m10, m11, m12, m13, m14, m15, m16);
			};
			const auto now = members(*this), before = members(a_before);
			static_assert(std::tuple_size_v<decltype(members(a_before))> == kNames.size());
			return [&]<std::size_t... I>(std::index_sequence<I...>) {
				return std::array<bool, sizeof...(I)>{ !(std::get<I>(now) == std::get<I>(before))... };
			}(std::make_index_sequence<kNames.size()>{});
		}
	};
	namespace Scene
	{
		inline std::uint8_t PhasesIn(const SceneTables& a_tables, std::uint32_t a_slot) { return a_slot < a_tables.setPhases.size() ? a_tables.setPhases[a_slot] : std::uint8_t{ 0 }; }
		/** @brief Whether the pipeline is compiled into the set for the slot's current key. */
		inline bool PipelineDrawableIn(const SceneTables& a_tables, const Lookups& a_lookups, std::uint32_t a_pipeline)
		{
			return a_pipeline < a_tables.pipelines.size() && a_pipeline < a_lookups.pipelines.size() && a_lookups.pipelines[a_pipeline].setIndex != Lookups::kNone &&
			       a_lookups.pipelines[a_pipeline].key == a_tables.pipelines[a_pipeline];
		}
	}
}
