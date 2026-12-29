#pragma once

// Host sides of the event lists the depth epoch's GPU work appends to. The render thread arms and harvests, a task on DCLF's executor
// decodes, and the main thread writes to the engine at Main::Update's entry. Self-contained, since features include it.

#include "RenderGraph/Fatal.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Render/Payload/Versioned.h"
#include "SceneRenderer/Render/Readback/ArmedRegions.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Scene/Model/HeldVersion.h"
#include <Render/RunReadback.h>

#include <OpenRenderGraph/Host/GpuPoint.h>
#include <Render/LatchBlock.h>
#include <Render/Runtime/PushStack.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <rhi.h>

#include <ankerl/unordered_dense.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SceneRenderer
{
	struct EntrySpace;
	struct SceneTables;
}

namespace SceneRenderer::Draws
{
	struct SceneBuffers;

	/** @brief Enough regions for every published copy of the epochs that record a DCLF readback. */
	inline constexpr std::uint32_t kReadbackRanges = 16;

	/** @brief A RunReadback list with a 4-word header (the count, then the stamp) and a_itemBytes an event. */
	inline std::shared_ptr<org::RunReadback> MakeEventList(std::string_view a_name, std::uint32_t a_itemBytes, std::uint32_t a_events)
	{
		return org::RunReadback::CreateList(a_name, { .headerBytes = 16, .stampOffset = 4, .itemBytes = a_itemBytes, .regions = kReadbackRanges }, a_events,
			RenderGraph::FatalHandler("Drawcall Limit Fix"));
	}

	/** @brief Copies an event list, header and full capacity, into its readback's region for the run. */
	std::shared_ptr<org::RenderPass> MakeEventReadbackPass(std::shared_ptr<SceneBuffers> a_scene, Versioned a_events, std::shared_ptr<org::RunReadback> a_list);

	/** @brief The VisibilityEventsCS list, the decoder's state and the kAccumulated writes it prepares. See dclf-architecture.md, "The visibility events". */
	struct VisibilityReadback
	{
		// Its regions are the armed slots.
		std::shared_ptr<org::RunReadback> list;
		/** @brief A root slot's verdict, valid only for the listing of its generation. */
		struct RootVisibility
		{
			std::uint32_t generation = 0;
			bool known = false;  // FadeStateCS updated the listing this frame
			bool visible = false;
			std::uint32_t outFrame = 0;  // the scene frame it went out of view
		};
		/** @brief An object slot's verdict, for its occupant in the tables it was decoded with. */
		struct ObjectVisibility
		{
			bool visible = false;
			std::uint32_t outFrame = 0;
		};
		enum WriteKind : std::uint8_t
		{
			kWriteRoot,
			kWriteEntry,
			kWriteGeometry,
		};
		/** @brief The kAccumulated writes from one decode's newest batch, for the main thread. */
		struct Writes
		{
			struct Write
			{
				void* node = nullptr;
				const void* root = nullptr;  // where the walk over the nodes between ends
				bool set = false;
				std::uint8_t kind = kWriteGeometry;
				// A root the cut does not stand in for, a geometry under one, or a plain entry root.
				bool wide = false;
			};
			std::uint32_t frame = 0;        // the scene frame of the batch the writes follow
			std::uint64_t publication = 0;  // its nodes are alive while EngineReleases::Alive(publication)
			HeldTables<"visibility writes"> tables;
			std::shared_ptr<const EntrySpace> candidates;
			HeldRetirement<"visibility writes (retirement)"> retirement;  // keeps every named node alive until the write
			std::vector<Write> writes;
			Writes* next = nullptr;
		};
		/** @brief What the decoder last asked to be written for a slot. */
		enum Written : std::uint8_t
		{
			kWrittenNone,
			kWrittenClear,
			kWrittenSet,
		};
		/** @brief A frame's events, and what the decoder found for the render thread. */
		struct Batch
		{
			std::uint32_t frame = 0;
			// The reset epoch its frame ran with, 0 for a CPU diff's batch. The verdicts start again at another one.
			std::uint32_t resetEpoch = 0;
			bool reset = false;    // a CPU diff that reported every verdict again
			bool complete = true;  // every change fit, so no verdict arrives a frame late
			std::uint64_t publication = 0;
			HeldRetirement<"visibility batch (retirement)"> retirement;  // keeps the slots the events name theirs until decoded
			HeldTables<"visibility batch"> tables;
			std::shared_ptr<const EntrySpace> candidates;
			std::vector<VisibilityEvent> events;
			Batch* next = nullptr;
		};
		/** @brief What a region's last arm was for. */
		struct Armed
		{
			std::uint32_t frame = 0;
			std::uint32_t resetEpoch = 0;
			std::uint64_t publication = 0;
			HeldRetirement<"armed visibility region (retirement)"> retirement;
			HeldTables<"armed visibility region"> tables;
			std::shared_ptr<const EntrySpace> candidates;
		};

		// Render thread. Each region's arm.
		ArmedRegions<Armed> armed;
		// Batches to decode, the GPU's and the CPU culls'. Any thread pushes and wakes the decode lane (PostVisibility), which takes all.
		org::runtime::IntrusiveStack<Batch, &Batch::next> inbox;
		// Raising it starts both sides again: the pass takes older reported words as never reported, and the decoder drops its verdicts at
		// the first batch of a new epoch. The depth commit writes it into the list's header.
		std::uint32_t resetEpoch = 1;
		// A CPU frame's batch was posted since the last GPU arm, so the GPU's reported words are not what the decoder knows. Any thread sets it,
		// before the push. The GPU arm clears it.
		std::atomic<bool> cpuReported{ false };
		// The render step at the last world's end. The lane drops batches up to it, whose slots belong to the old world.
		std::atomic<std::uint32_t> endedFrame{ 0 };
		// The decode lane's state from here.
		std::vector<RootVisibility> roots;
		std::vector<ObjectVisibility> objects;
		std::vector<std::uint32_t> rootApplied, objectApplied;  // scene frame of the event last taken
		// The last two decoded frames are the conservative rule's window.
		std::uint32_t decodedFrame = 0, previousDecodedFrame = 0, cutAnswered = 0;
		std::vector<std::uint32_t> rootWrittenGeneration;
		std::vector<std::uint8_t> rootWritten, objectWritten;
		std::vector<const void*> objectWrittenGeometry;
		// Each slot's last ask class (1 is wide), the plain entry roots' last asks, each object's cached plain entry.
		std::vector<std::uint8_t> rootWrittenWide, objectWrittenWide, entryWritten;
		std::vector<std::uint32_t> entryWrittenVersion;
		const EntrySpace* entryCandidates = nullptr;
		std::vector<std::uint32_t> objectEntry;
		std::vector<const void*> objectEntryGeometry;
		// PrepareWrites' incremental state.
		std::shared_ptr<void> decodeState;
		// Any thread. A full write is wanted at first and after writes were dropped. Until a batch of cutFrame, the last camera cut, or later
		// is decoded, owned roots stay visible.
		std::atomic<bool> refreshWanted{ true };
		std::atomic<std::uint32_t> cutFrame{ 0 };
		// Prepared writes. The lane pushes and Main::Update's entry takes all.
		org::runtime::IntrusiveStack<Writes, &Writes::next> writes;
		// Main thread. The tables at the last write pass, and the cut it wrote.
		HeldTables<"the last visibility write pass"> writtenTables;
		Api::RootListView writtenRoots;  // valid while writtenTables is held
		std::shared_ptr<const EntrySpace> writtenCandidates;
		std::uint32_t cutWritten = 0;
		std::uint32_t verdictPrunes = 0;     // passes since rootVerdicts was last pruned
		std::vector<RE::NiAVObject*> chain;  // scratch for a geometry's nodes up to its root
		// Main thread. Each listed root's verdict as last written, until the newest tables no longer list it.
		ankerl::unordered_dense::map<const void*, bool> rootVerdicts;
		// Counters since the last report.
		std::atomic<std::uint64_t> writesSet{ 0 }, writesCleared{ 0 }, writesUnchanged{ 0 }, writesHeldByCut{ 0 };
		std::atomic<std::uint64_t> writesExpired{ 0 };  // should stay 0, since each list holds its node
		std::atomic<std::uint32_t> writeAgeMax{ 0 };    // the oldest list written, in frames since the newest frame it judged by
		std::atomic<std::uint64_t> cutWrites{ 0 }, fullWrites{ 0 }, cuts{ 0 }, writeNs{ 0 }, writeBatches{ 0 };
		std::atomic<std::uint64_t> wideSet{ 0 }, wideCleared{ 0 }, wideUnchanged{ 0 }, wideNodesSet{ 0 }, wideNoChain{ 0 };
		std::atomic<std::uint64_t> cellRootsSeen{ 0 }, cellRootsSet{ 0 };
		// Owned roots with controllers (water wheels, windmills).
		std::atomic<std::uint64_t> animatedSet{ 0 }, animatedCleared{ 0 };
		std::atomic<std::uint64_t> batches{ 0 }, events{ 0 }, stale{ 0 }, decodeNs{ 0 };
	};

	/**
	 * @brief The fade track (`dclf:fade-track`), a diagnostic of what DCLF draws per root and object. VisibilityEventsCS also reports each
	 * listed root's drawn fade and a frame mark. The decoder flags roots whose state is lost or whose fade jumps or turns back within a few
	 * frames, and objects that leave or join the drawn set for at most three frames.
	 */
	namespace FadeTrack
	{
		/** @brief Starting begins the counts again. These may be called from any thread. */
		void Enable(bool a_on);
		bool Enabled();
		/** @brief Logs the counts since the track began. */
		void Report();
	}

	/** @brief The readback CPU culls post to from now on. */
	void AdoptVisibilityReadback(const std::shared_ptr<VisibilityReadback>& a_readback);
	/** @brief Any thread. Takes a frame's CPU-made events and wakes the decode lane. */
	void PostCpuVisibility(VisibilityReadback::Batch* a_batch);

	/**
	 * @brief The culling counters. Each execution copies each source's count words and its latch's stamp, which says whose they are, into
	 * its run's region. The render thread arms one source and reads it once that copy is done.
	 */
	struct CounterReadback
	{
		static constexpr std::uint32_t kSourceWords = kCountWords + 1;  // the count words, then the latch's stamp
		explicit CounterReadback(std::uint32_t a_sources) :
			sources(a_sources),
			readback(org::RunReadback::CreateRegions("cs.dclf.cull-counter-readback",
				std::max(a_sources, 1u) * kSourceWords * static_cast<std::uint32_t>(sizeof(std::uint32_t)), kReadbackRanges,
				RenderGraph::FatalHandler("Drawcall Limit Fix")))
		{}
		static constexpr std::uint32_t StampOf(std::uint32_t a_frame) { return a_frame & kFrustumStampMask; }  // as the commits write it
		std::uint32_t sources = 0;
		std::shared_ptr<org::RunReadback> readback;  // one per stable run, sources x kSourceWords words
		/** @brief Any thread. The run's region, or org::RunReadback::kNoRegion. */
		std::uint32_t RangeOf(const org::RunRef& a_run) const { return readback->RegionOf(a_run); }
		/** @brief Render thread. The armed sample. */
		struct Armed
		{
			bool armed = false;
			std::uint32_t range = 0, source = 0, stamp = 0;
			std::uint32_t view = 0, mode = 0;  // a shadow view's labels, for the report
			org::GpuPoint done;                // the execution's end, for when the range is not read in its next commit
		} armed;
		std::uint64_t harvested = 0, missed = 0;  // render thread

		/** @brief Calls a_take with the source's count words if the range holds a_stamp's. The copy must be done and no later execution write it. */
		template <class Take>
		bool Read(std::uint32_t a_range, std::uint32_t a_source, std::uint32_t a_stamp, Take&& a_take) const
		{
			if (a_range >= readback->Regions() || a_source >= sources)
				return false;
			bool held = false;
			readback->ReadRegion(a_range, [&](const std::byte* a_bytes) {
				const auto* words = reinterpret_cast<const std::uint32_t*>(a_bytes) + std::size_t(a_source) * kSourceWords;
				held = words[kCountWords] == a_stamp;
				if (held)
					a_take(words);
			});
			return held;
		}
	};

	/** @brief Each drawn source's index and its culling latch's offset in the run's region. */
	struct CounterSource
	{
		std::shared_ptr<const org::LatchBlock> latch;
		struct Copy
		{
			std::uint32_t source = 0, latchOffset = 0;
		};
		std::vector<Copy> copies;
	};

	enum class CullCounterView : std::uint8_t
	{
		kColour,
		kShadow,
		kCount,
	};
	/** @brief The readback the view's graph pass last declared, or null. */
	std::shared_ptr<CounterReadback> CullCounterReadback(CullCounterView a_view);
	/** @brief Copies a_counts' words and their latches' stamps into a new CounterReadback, published for a_view. */
	std::shared_ptr<org::RenderPass> MakeCounterReadbackPass(CullCounterView a_view, std::vector<std::shared_ptr<org::Buffer>> a_counts,
		std::function<CounterSource(const org::PassPrepareContext&)> a_source);
	struct ShadowResources;
	/** @brief For every drawn view, by view slot. */
	std::shared_ptr<org::RenderPass> MakeShadowCullCounterPass(std::shared_ptr<ShadowResources> a_resources);
}
