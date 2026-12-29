#pragma once

#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Render/Payload/MainPayload.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "Snapshot/Holders.h"
#include "Utils/SoleOwner.h"

// The main build's types, the scene list and the build cache. The builds run on DCLF's pool, one at a time.

namespace SceneRenderer::Draws
{
	/** @brief A material and pipeline pair's verdict for one build: its rows, or why it cannot draw. */
	struct ResolvedBindings
	{
		std::uint32_t recordIndex = kNoRecord;  // RowsOf(pipeline, material)
		std::uint32_t skipReason = kNoSkip;
		std::uint32_t missingTexture = 0;  // the register that failed, for the skip sample
	};

	// The PerGeometry group, packed once per pipeline. Objects on a pipeline differ in only five variables, so each copies this and rewrites
	// those.
	struct GeometryTemplate
	{
		std::vector<std::byte> vs;
		std::vector<std::byte> ps;
	};

	/** @brief Values the draws never read from the block pack as zero, so the bytes change only with the pipeline's own values. */
	inline void PackGeometryTemplate(const GeometryConstants& a_constants, std::span<const std::uint8_t> a_vsTable, std::span<const std::uint8_t> a_psTable,
		GeometryTemplate& a_out)
	{
		const auto vsSize = ConstantGroupSize(LightingVSLayout(), a_vsTable, kVSGroups[kPerGeometry], kVSFirstVariable[kPerGeometry]);
		const auto psSize = ConstantGroupSize(LightingPSLayout(), a_psTable, kPSGroups[kPerGeometry], kPSFirstVariable[kPerGeometry]);
		a_out.vs.assign(std::max<std::size_t>(vsSize, 16), std::byte{});
		a_out.ps.assign(std::max<std::size_t>(psSize, 16), std::byte{});
		PackConstantGroup(a_constants.vs, LightingVSLayout(), a_vsTable, kVSGroups[kPerGeometry] & ~kVSBindlessGeometryUnread, kVSFirstVariable[kPerGeometry], a_out.vs);
		PackConstantGroup(a_constants.ps, LightingPSLayout(), a_psTable, kPSGroups[kPerGeometry] & ~kPSBindlessGeometryUnread, kPSFirstVariable[kPerGeometry], a_out.ps);
		a_out.vs.resize(vsSize);
		a_out.ps.resize(psSize);
	}

	constexpr std::uint32_t kNoRegion = ~0u;
	// A drawable decal's sequence is its group's slot, not a draw.
	constexpr std::uint16_t kRegionDecal = 0x8000;
	static_assert(kRangeChainCount < kRegionDecal);
	constexpr std::uint16_t RegionDraws(std::uint16_t a_draws) { return a_draws & 0x7FFF; }
	constexpr std::uint64_t kNoPair = ~0ull;  // a region entry without bindings (a cull-only candidate)

	// The scene list has one entry per object: the main build writes its main part, the shadow build its shadow words. A main view bit
	// missing here is dropped when an entry's parts merge, and BuildDraws then skips that view's input entirely.
	constexpr std::uint32_t kMainCoreSideBits = kViewMainCull | kViewMain | kViewDecal | kViewForward | kViewRefraction | kViewWater;
	inline std::uint32_t MainSideBits() { return kMainCoreSideBits | Extensions::Views().viewBits; }
	constexpr std::uint8_t kSideMain = 1;
	constexpr std::uint8_t kSideShadow = 2;
	/** @brief Keeps the entry's shadow words. */
	inline void SetMainPart(DrawInput& a_entry, const DrawInput& a_main)
	{
		const DrawInput::ViewWords view = a_entry.view;
		const std::uint32_t shadowRow = a_entry.shadowRow, sunCasterExclusion = a_entry.sunCasterExclusion;
		const std::uint32_t mainSide = MainSideBits();
		a_entry = a_main;
		a_entry.view = view;
		a_entry.view.mask = (a_main.view.mask & mainSide) | (view.mask & ~mainSide);
		a_entry.shadowRow = shadowRow;
		a_entry.sunCasterExclusion = sunCasterExclusion;
	}
	/** @brief The object's fields stay. */
	inline void ClearMainPart(DrawInput& a_entry)
	{
		a_entry.pipelineIndex = a_entry.recordIndex = a_entry.decalOrdinal = 0;
		a_entry.fadeDistance = 0.0f;
		a_entry.flags &= ~kInputDrawable;
		a_entry.view.mask &= ~MainSideBits();
	}
	/** @brief Keeps the entry's main part. Without one, the object fields come from a_shadow too. */
	inline void SetShadowPart(DrawInput& a_entry, const DrawInput& a_shadow, bool a_mainHeld)
	{
		if (!a_mainHeld) {
			a_entry = a_shadow;
			ClearMainPart(a_entry);
			a_entry.view.mask = a_shadow.view.mask & ~MainSideBits();
			return;
		}
		const std::uint32_t mask = a_entry.view.mask;
		const std::uint32_t mainSide = MainSideBits();
		a_entry.view = a_shadow.view;
		a_entry.view.mask = (mask & mainSide) | (a_shadow.view.mask & ~mainSide);
		a_entry.shadowRow = a_shadow.shadowRow;
		a_entry.sunCasterExclusion = a_shadow.sunCasterExclusion;
	}
	inline void ClearShadowPart(DrawInput& a_entry)
	{
		a_entry.view.shadowKey = a_entry.view.occlusionKey[0] = a_entry.view.occlusionKey[1] = ~0u;
		a_entry.shadowRow = a_entry.sunCasterExclusion = 0;
		a_entry.view.mask &= MainSideBits();
	}
	/** @brief A shadow input without main part and row number, for comparing two builds, which number rows differently. */
	inline DrawInput ShadowPartOf(DrawInput a_input)
	{
		a_input.pipelineIndex = a_input.recordIndex = a_input.decalOrdinal = a_input.shadowRow = 0;
		a_input.fadeDistance = 0.0f;
		a_input.flags &= ~(kInputDrawable | (ObjectFocusOnly(a_input.flags) ? 0u : kObjectDecal) | kObjectForward);
		a_input.view.mask &= ~MainSideBits();
		return a_input;
	}

	/** @brief Draw inputs kept densely, by object slot. Removing an entry moves the last one into its place. */
	struct KeptRegion
	{
		KeptArray<DrawInput> inputs;
		std::vector<std::uint32_t> indexOf;  // per object slot: its entry, or kNoRegion

		std::uint32_t EntryOf(std::size_t a_object) const { return a_object < indexOf.size() ? indexOf[a_object] : kNoRegion; }
		bool Holds(std::size_t a_object) const { return EntryOf(a_object) != kNoRegion; }
		void Cover(std::size_t a_objects)
		{
			if (indexOf.size() < a_objects)
				indexOf.resize(a_objects, kNoRegion);
		}
		/** @brief Adds a marked entry for a_object at the end and returns its index. */
		std::uint32_t Add(std::uint32_t a_object, const DrawInput& a_input = {})
		{
			Cover(std::size_t(a_object) + 1);
			auto& list = inputs.Mutable();
			const auto i = static_cast<std::uint32_t>(list.size());
			list.push_back(a_input);
			indexOf[a_object] = i;
			inputs.Mark(i);
			return i;
		}
		/** @brief The removed entry's index and that of the last one, which moved there. kNoRegion when a_object had none. */
		struct Removal
		{
			std::uint32_t at = kNoRegion, from = kNoRegion;
		};
		Removal Remove(std::uint32_t a_object)
		{
			const std::uint32_t i = EntryOf(a_object);
			if (i == kNoRegion)
				return {};
			auto& list = inputs.Mutable();
			const auto tail = static_cast<std::uint32_t>(list.size() - 1);
			if (i != tail) {
				list[i] = list[tail];
				indexOf[list[i].objectIndex] = i;
				inputs.Mark(i);
			}
			list.pop_back();
			indexOf[a_object] = kNoRegion;
			return { i, tail };
		}
	};

	/** @brief The scene's resident draws for both segments, written from the tables' change feed. Payloads share the inputs copy-on-write. */
	struct ResidentRegion : KeptRegion
	{
		LogCursor cursor;                   // the change log, and the tables generation it was read from
		std::uint8_t segments = 0;          // the segments its pairs' verdicts are of
		std::vector<std::uint64_t> pairOf;  // per entry
		// Per entry, its sequences: 0 when it cannot draw this frame, kRegionDecal for a drawable decal.
		std::vector<std::uint16_t> drawsOf;
		struct Pair
		{
			std::uint32_t slot = 0;  // its rows (RowsOf), once it can draw
			// The objects using this pair, and its places in its material's and pipeline's lists so removal needs no search.
			std::vector<std::uint32_t> objects;
			std::uint32_t materialAt = 0, pipelineAt = 0;
			bool ok = true;  // its rows can draw
			// What the last resolution read, 0 before the first. It is resolved again only when this changes.
			std::uint64_t witness = 0;
			std::uint32_t skip = 0;                         // its skip reason when it cannot draw
			std::array<std::uint64_t, 2> frameRegisters{};  // the frame textures it asked for
			// The owners it adds to ownerCounts.
			const void* bindingSeen = nullptr;
			const void* maskSeen = nullptr;
		};
		ankerl::unordered_dense::map<std::uint64_t, Pair> pairs;
		// The frame inputs the resolutions read, plus every pair's frame textures and binding owners, counted. The owner bundle is
		// rebuilt only when an owner joins or leaves.
		std::uint64_t frameWitness = 0;
		std::uint64_t rowsClears = 0;  // MainRows::clears when its pairs last wrote their rows
		std::array<std::uint64_t, 2> frameRegisters{};
		std::array<std::uint32_t, 128> frameRegisterCounts{};
		ankerl::unordered_dense::map<const void*, std::pair<std::shared_ptr<const void>, std::uint32_t>> ownerCounts;
		std::shared_ptr<const void> owners;
		bool ownersChanged = true;
		// A build checks the pairs of materials the logs name, new pairs, and pairs of pipelines whose witness moved. After a log it cannot
		// continue, or a moved frame witness, it checks every pair.
		LogCursor materialCursor, lookupCursor;
		ankerl::unordered_dense::map<std::uint32_t, std::vector<std::uint64_t>> materialPairs;
		ankerl::unordered_dense::map<std::uint32_t, std::vector<std::uint64_t>> pipelinePairs;
		std::vector<std::uint32_t> pairObjectAt;  // per object slot: its place in Pair::objects
		std::vector<std::uint64_t> freshPairs;
		ankerl::unordered_dense::map<std::uint32_t, std::uint64_t> pipelineWitness;  // the last build's
		std::vector<std::uint64_t> pipelineWitnessNow;                               // this build's, per pipeline slot
		// Pairs that cannot draw, by skip reason.
		std::array<std::uint32_t, static_cast<std::size_t>(IndirectDraws::Skip::Count)> skipCounts{};
		ankerl::unordered_dense::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> pipelines;  // pipeline -> (set index, entries)
		std::size_t draws = 0;
		std::size_t decals = 0;      // drawable decal entries
		std::size_t undrawable = 0;  // entries with no draw this frame
		// Stream indices are relative to the geometry slot count. When it or the stream buffer changes, every stream object is redone.
		std::size_t streamBase = ~std::size_t(0);
		SceneFit fit;                                          // what the scene's buffers held at its last build. Growth reads every slot again
		std::array<std::uint32_t, kDecalGroups> decalCount{};  // what it was built for
		std::vector<std::uint32_t> touched;                    // this build: the slots whose entry it wrote or removed, or whose log entry it read
		// The few drawable objects the list cannot take go to the per-frame loop.
		std::vector<std::uint32_t> loopList;
		std::vector<std::uint32_t> loopIndex;  // per slot
		std::vector<std::uint8_t> candidate;   // per slot: a culling candidate only (no bindings, or shadow-only)
		std::size_t candidates = 0;

		// Which builds' parts each entry holds. An entry stays while either holds it.
		std::vector<std::uint8_t> sideOf;
		std::uint64_t resets = 0;  // the shadow build writes its parts again after a Reset
		bool begun = false;        // Begin ran for this publication. The builds ahead clear it
		bool MainHolds(std::size_t a_object) const
		{
			const std::uint32_t i = EntryOf(a_object);
			return i != kNoRegion && (sideOf[i] & kSideMain);
		}
		/** @brief Begins this publication's journal build, from whichever build writes first. */
		void Begin(std::uint64_t a_oldestContentEpoch)
		{
			if (!begun)
				inputs.BeginBuild(a_oldestContentEpoch);
			begun = true;
		}
		std::uint32_t AddEntry(std::uint32_t a_object, const DrawInput& a_input, std::uint8_t a_side)
		{
			const std::uint32_t i = Add(a_object, a_input);
			pairOf.push_back(kNoPair);
			drawsOf.push_back(0);
			sideOf.push_back(a_side);
			return i;
		}
		void RemoveEntry(std::uint32_t a_object)
		{
			const auto removal = Remove(a_object);
			if (removal.at == kNoRegion)
				return;
			pairOf[removal.at] = pairOf[removal.from];
			drawsOf[removal.at] = drawsOf[removal.from];
			sideOf[removal.at] = sideOf[removal.from];
			pairOf.pop_back();
			drawsOf.pop_back();
			sideOf.pop_back();
		}
		/** @brief Empties the region so every slot is read again. The inputs' journal keeps counting. */
		void Reset()
		{
			auto kept = std::move(inputs);
			const std::uint64_t resetsBefore = resets;
			const bool begunBefore = begun;
			*this = ResidentRegion{};
			inputs = std::move(kept);
			inputs.Clear();
			resets = resetsBefore + 1;
			begun = begunBefore;
		}
	};

	/** @brief What the main build keeps across publications. */
	struct BuildCache
	{
		ResidentRegion region;
		// Held by their payloads. A body no payload holds is reused by the next build.
		std::vector<std::shared_ptr<MainBody>> bodies;

		void ResetIdleBodies()
		{
			for (auto& body : bodies)
				if (Util::SoleOwner(body))
					body->Reset();
		}
	};

	/**
	 * @brief Builds both main segments' draws from one list, so a member draws in both or neither. An entry not resolved yet defers its
	 * draw. The commit patches the frame's own textures. Call Run, then Finish, which alone reads the stream views, so they can be made
	 * while Run runs.
	 */
	class MainBuildStages
	{
	public:
		MainBuildStages(const std::array<const MainInputs*, 2>& a_in, const SceneTables& a_tables, const Lookups& a_lookups,
			const std::array<MainPayload*, 2>& a_out, MainRows& a_rows, BuildCache& a_cache);
		~MainBuildStages();
		MainBuildStages(const MainBuildStages&) = delete;
		MainBuildStages& operator=(const MainBuildStages&) = delete;
		void Run();
		void Finish(std::shared_ptr<const StreamViews> a_streams);

	private:
		struct State;
		std::unique_ptr<State> state;
	};

	// The spot lights' mode 0xD clips casters in front of the near plane. The sun's and the focus shadows' 0xE clamps them.
	constexpr std::uint32_t kPlainShadowMode = 0xD - kFirstShadowMode;
	constexpr std::uint32_t kSunShadowMode = 0xE - kFirstShadowMode;
	constexpr std::uint32_t kParabolicShadowMode = 0xF - kFirstShadowMode;
}
