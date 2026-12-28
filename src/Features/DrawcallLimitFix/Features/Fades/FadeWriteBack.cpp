// The fade write-back. A task on DCLF's executor turns harvested fade events into stores.
// The main thread writes those stores to the engine nodes at Main::Update's entry.

#include "Features/DrawcallLimitFix/Features/Fades/FadeNodeFields.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeScene.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeWriters.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadesInternal.h"
#include "Utils/Zones.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Async/Retirement.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneTracker.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Runtime/SceneScheduler.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/Tables.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <vector>

namespace DCLF::Features::Fades
{
	namespace
	{
		// The GPU never resends a milestone once listed. A lost store leaves the node stuck mid-fade until the root is listed again.
		std::atomic<int> lostLines{ 0 };
		template <class... A>
		void LogLost(std::format_string<A...> a_format, A&&... a_args)
		{
			if (lostLines.fetch_add(1, std::memory_order_relaxed) < 200)
				logger::info("{}", std::format(a_format, std::forward<A>(a_args)...));
		}
		// The last kicked write-back. Weak, so it goes with its scene.
		org::async::PublishedValue<const std::weak_ptr<const FadeWriteBack>> censusWriteBack;

		FadeScene* CurrentScene()
		{
			const auto* scene = IndirectDraws::Get().Scene();
			return scene ? SceneOf(*scene) : nullptr;
		}
	}

	void WriteFadeStores()
	{
		const auto* fades = CurrentScene();
		if (!fades || !fades->fadeWriteBack)
			return;
		auto& writeBack = *fades->fadeWriteBack;
		// The main pass's cull and animation run after this, so they see these stores this frame. The overlapped lane's tail
		// (lists 5-7) may still run its animation jobs beside it: they read these fields but skip their stores on these roots
		// (the writer hooks), so every field is stored whole and a tail reader sees the old value or the new one.
		std::unique_ptr<FadeWriteBack::Stores> stores{ writeBack.ready.exchange(nullptr, std::memory_order_acq_rel) };
		if (!stores)
			return;
		writeBack.readyStores.store(0, std::memory_order_relaxed);
		// A released publication means the nodes may be gone. That would be a defect, so the stores are dropped and logged.
		if (!EngineReleases::Alive(stores->publication)) {
			for (const auto& store : stores->stores)
				LogLost("[DCLF] fade write-back: store dropped (publication released): node {} fade {:.3f}", store.node, store.fade);
			writeBack.dropped.fetch_add(stores->stores.size(), std::memory_order_relaxed);
			return;
		}
		DCLF_ZONE("CS.DCLF.FadeWriteBack.Stores");
		const auto start = std::chrono::steady_clock::now();
		std::uint64_t applied = 0, notWritten = 0;
		for (const auto& store : stores->stores) {
			if (!FadeWrittenByDclf(store.node)) {
				LogLost("[DCLF] fade write-back: store dropped (not listed): node {} fade {:.3f}", store.node, store.fade);
				++notWritten;
				continue;
			}
			if (FadeStoredSince(store.node, store.generation))
				continue;
			// The engine owns the other bits. One exchange, so no reader finds a shown node without any of these.
			auto* node = static_cast<std::byte*>(store.node);
			std::atomic_ref<std::uint32_t> flags(*reinterpret_cast<std::uint32_t*>(node + SceneRenderer::Engine::kObjectFlags));
			for (std::uint32_t seen = flags.load(std::memory_order_relaxed);
				!flags.compare_exchange_weak(seen, (seen & ~kFadeFlagMask) | store.flags, std::memory_order_relaxed);) {}
			std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kCurrentFade)).store(store.fade, std::memory_order_relaxed);
			// amountFade with it: nothing else writes it on a DCLF-written root, and a seed taken from the node later (a placement
			// snap, a new listing) reads both. A stale 1 beside a currentFade of 0 and the faded-in flag never fades back in.
			std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kAmountFade)).store(store.amountFade, std::memory_order_relaxed);
			// Only the LOD step and OnVisible otherwise write these, and both skip DCLF-written roots.
			std::uint32_t fields = SceneCapture::NodeRecord::kFadeCurrent;
			if (store.lod) {
				std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kBlend)).store(store.blend, std::memory_order_relaxed);
				// The two level bytes (+0x152, +0x153) in one store, so no reader sees one level new and the other old. The LOD type
				// between them is the engine's, and may be newer than this state.
				std::atomic_ref<std::uint16_t> levels(*reinterpret_cast<std::uint16_t*>(node + FadeNodeField::kLodLevel));
				for (std::uint16_t seen = levels.load(std::memory_order_relaxed);
					!levels.compare_exchange_weak(seen, static_cast<std::uint16_t>((store.levels & ~0xF00u) | (seen & 0xF00u)), std::memory_order_relaxed);) {}
				fields |= SceneCapture::NodeRecord::kFadeLevel;
			}
			// Keeps the mirror current. This is a plain update, not a fade event.
			SceneTracker::Get().PushWritten([&] { return SceneCapture::Update{ fields, SceneCapture::CaptureNodeFields(*static_cast<const RE::NiAVObject*>(store.node), fields) }; });
			// The simulation publication's scene family takes the node's geometries' fade and sort again at the next take.
			ScenePublish::NoteFade(store.node);
			++applied;
		}
		writeBack.applied.fetch_add(applied, std::memory_order_relaxed);
		writeBack.notWritten.fetch_add(notWritten, std::memory_order_relaxed);
		writeBack.storeNs.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
			std::memory_order_relaxed);
	}

	void PostCpuFadeEvents(FadeWriteBack& a_writeBack, std::uint32_t a_frame, std::vector<FadeEvent> a_events)
	{
		a_writeBack.harvested.fetch_add(1, std::memory_order_relaxed);
		if (a_events.empty())
			return;
		auto* batch = new FadeWriteBack::Batch();
		batch->frame = a_frame;
		a_writeBack.events.fetch_add(a_events.size(), std::memory_order_relaxed);
		a_writeBack.harvestedWithEvents.fetch_add(1, std::memory_order_relaxed);
		batch->events = std::move(a_events);
		a_writeBack.Push(batch);
	}

	void FadeWriteBack::Harvest(std::uint32_t a_frame, const org::RunReadback::ListRead& a_read)
	{
		if (!a_read.words)
			return;
		if (const std::uint32_t count = std::min(a_read.count, a_read.capacity)) {
			auto* batch = new Batch();
			batch->frame = a_frame;
			const auto* first = reinterpret_cast<const FadeEvent*>(a_read.words + kFadeEventHeaderWords);
			batch->events.assign(first, first + count);
			Push(batch);
			harvestedWithEvents.fetch_add(1, std::memory_order_relaxed);
			events.fetch_add(count, std::memory_order_relaxed);
		}
		harvested.fetch_add(1, std::memory_order_relaxed);
	}

	void KickFadeWriteBack()
	{
		const auto* scene = IndirectDraws::Get().Scene();
		auto fades = scene ? SharedSceneOf(*scene) : nullptr;
		if (!fades || !fades->fadeWriteBack)
			return;
		auto& writeBack = *fades->fadeWriteBack;
		if (const auto known = censusWriteBack.Load(); !known || known->lock() != fades->fadeWriteBack)
			censusWriteBack.Publish(std::make_shared<const std::weak_ptr<const FadeWriteBack>>(fades->fadeWriteBack));
		// The runs that are done, also those that never commit again: after a pipeline switch or a graph rebuild.
		writeBack.armed.Submitted([] { return ::RenderGraph::Frame::Retirement::SubmittedPoint(); });
		writeBack.armed.TakeCompleted(::RenderGraph::Frame::Retirement::Clock()->Completed(), [&](std::uint32_t a_region, std::uint32_t a_frame) {
			writeBack.list->ReadList(a_region, [&](const org::RunReadback::ListRead& a_read) { writeBack.Harvest(a_frame, a_read); });
		});
		// A batch pushed after this waits for the next kick.
		if (writeBack.batches.Empty())
			return;
		// One task at a time. A running task or the next one picks up the new batches.
		if (bool idle = false; !writeBack.running.compare_exchange_strong(idle, true, std::memory_order_acq_rel)) {
			writeBack.busy.fetch_add(1, std::memory_order_relaxed);
			return;
		}
		HeldTables<"fade write-back task"> tables = Scene::FrameView::Get().AcceptedTables();
		const std::uint64_t publication = Scene::FrameView::Get().InstalledSequence();
		HeldRetirement<"fade write-back task (retirement)"> retirement = Scene::FrameView::Get().InstalledRetirement();
		auto find = [fades = std::move(fades), tables, publication, retirement = std::move(retirement)] {
			DCLF_ZONE("CS.DCLF.FadeWriteBack");
			auto& state = *fades->fadeWriteBack;
			const auto list = tables ? Extensions::RootListOf(*tables) : Api::RootListView{};
			// Sort by frame, because recordings may finish out of order.
			std::vector<FadeWriteBack::Batch*> batches;
			state.batches.Drain([&](FadeWriteBack::Batch* a_batch) { batches.push_back(a_batch); });
			state.pendingBatches.fetch_sub(batches.size(), std::memory_order_relaxed);
			std::stable_sort(batches.begin(), batches.end(), [](const auto* a_a, const auto* a_b) { return a_a->frame < a_b->frame; });
			auto stores = std::make_unique<FadeWriteBack::Stores>();
			stores->publication = publication;
			stores->retirement = retirement;
			auto appliedFrame = state.appliedFrame.Load();
			if (const std::size_t rows = list.rows.size(), held = appliedFrame ? appliedFrame->size() : 0; held < rows) {
				auto larger = std::make_shared<FadeWriteBack::AppliedFrames>(std::max(rows, held * 2));
				for (std::size_t root = 0; root < held; ++root)
					(*larger)[root].store((*appliedFrame)[root].load(std::memory_order_relaxed), std::memory_order_relaxed);
				state.appliedFrame.Publish(larger);
				appliedFrame = std::move(larger);
			}
			for (auto* batch : batches) {
				for (const auto& event : batch->events) {
					if (!tables)
						break;
					const std::uint32_t appliedBefore = event.root < list.rows.size() ? (*appliedFrame)[event.root].load(std::memory_order_relaxed) : 0u;
					// Skip roots listed again since, and events older than the last one applied.
					if (event.root >= list.rows.size() || list.rows[event.root].generation != event.generation ||
						!list.nodes[event.root] || batch->frame < appliedBefore) {
						LogLost("[DCLF] fade write-back: event stale: root {} gen {} (list {} rows, row gen {}, node {}), frame {} applied {}, fade {:.3f}", event.root,
							event.generation, list.rows.size(), event.root < list.rows.size() ? list.rows[event.root].generation : 0u,
							event.root < list.rows.size() ? list.nodes[event.root] : nullptr,
							batch->frame, appliedBefore, event.currentFade);
						state.stale.fetch_add(1, std::memory_order_relaxed);
						continue;
					}
					(*appliedFrame)[event.root].store(batch->frame, std::memory_order_relaxed);
					const std::uint32_t plan = list.rows[event.root].bits & kFadeRootPlanMask;
					stores->stores.push_back({ const_cast<void*>(list.nodes[event.root]), event.generation, event.flags & kFadeFlagMask, event.currentFade, event.amountFade,
						plan == kFadeRootLeaf || plan == kFadeRootTree, event.levels, event.blend });
				}
				delete batch;
			}
			// Stores from an earlier task that were not written yet go first.
			if (std::unique_ptr<FadeWriteBack::Stores> earlier{ state.ready.exchange(nullptr, std::memory_order_acq_rel) }) {
				earlier->stores.insert(earlier->stores.end(), stores->stores.begin(), stores->stores.end());
				// Keep the earlier retirement node, because an older node holds every newer one.
				earlier->publication = std::min(earlier->publication, stores->publication);
				stores = std::move(earlier);
			}
			if (!stores->stores.empty()) {
				state.readyStores.store(stores->stores.size(), std::memory_order_relaxed);
				state.ready.store(stores.release(), std::memory_order_release);
			}
			state.running.store(false, std::memory_order_release);
		};
		if (!::RenderGraph::Frame::SharedExecutor().Dispatch(SceneScheduler::Scope(), ::RenderGraph::Frame::Executor::Preparation, org::async::TaskDispatch::Cpu, "fade write-back",
				[find = std::move(find)](const auto&) { find(); }))
			::RenderGraph::Fatal("Drawcall Limit Fix", "the fade write-back was refused by DCLF's executor");
	}

	WriteBackCensus PeekWriteBackCensus(bool a_frames)
	{
		WriteBackCensus census;
		const auto known = censusWriteBack.Load();
		const auto writeBack = known ? known->lock() : nullptr;
		if (!writeBack)
			return census;
		const auto& w = *writeBack;
		census.present = true;
		census.applied = w.applied.load(std::memory_order_relaxed);
		census.stale = w.stale.load(std::memory_order_relaxed);
		census.busy = w.busy.load(std::memory_order_relaxed);
		census.notWritten = w.notWritten.load(std::memory_order_relaxed);
		census.dropped = w.dropped.load(std::memory_order_relaxed);
		census.harvested = w.harvested.load(std::memory_order_relaxed);
		census.harvestedWithEvents = w.harvestedWithEvents.load(std::memory_order_relaxed);
		census.events = w.events.load(std::memory_order_relaxed);
		const auto list = w.list->Stats(false);
		census.overflowed = list.overflowed;
		census.missed = list.missed;
		census.setsAdded = list.setsAdded;
		census.pendingBatches = w.pendingBatches.load(std::memory_order_relaxed);
		census.readyStores = w.readyStores.load(std::memory_order_relaxed);
		if (const auto frames = w.appliedFrame.Load()) {
			census.appliedFrameSize = frames->size();
			if (a_frames) {
				census.appliedFrame.reserve(frames->size());
				for (const auto& frame : *frames)
					census.appliedFrame.push_back(frame.load(std::memory_order_relaxed));
			}
		}
		return census;
	}
}
