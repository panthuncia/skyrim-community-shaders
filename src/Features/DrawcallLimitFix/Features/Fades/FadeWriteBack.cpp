#include "Features/DrawcallLimitFix/Features/Fades/FadeNodeFields.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeScene.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadeWriters.h"
#include "Features/DrawcallLimitFix/Features/Fades/FadesInternal.h"
#include "Utils/Zones.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Async/Retirement.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneTracker.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Render/IndirectDraws.h"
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
		// The GPU never sends a milestone twice, so a lost store leaves the node mid-fade until the root is listed again.
		std::atomic<int> lostLines{ 0 };
		template <class... A>
		void LogLost(std::format_string<A...> a_format, A&&... a_args)
		{
			if (lostLines.fetch_add(1, std::memory_order_relaxed) < 200)
				logger::info("{}", std::format(a_format, std::forward<A>(a_args)...));
		}
		// Weak, so it goes with its scene.
		org::async::PublishedValue<const std::weak_ptr<FadeWriteBack>> currentWriteBack;

		std::shared_ptr<FadeWriteBack> CurrentWriteBack()
		{
			const auto known = currentWriteBack.Load();
			return known ? known->lock() : nullptr;
		}

		void PrepareStores();
	}

	void WriteFadeStores()
	{
		const auto* scene = IndirectDraws::Get().Scene();
		const auto* fades = scene ? SceneOf(*scene) : nullptr;
		if (!fades || !fades->fadeWriteBack)
			return;
		auto& writeBack = *fades->fadeWriteBack;
		// The main pass's cull and animation run after this. The overlapped lane's tail (lists 5-7) may still run animation jobs that read these
		// fields, so every field is stored whole. The writer hooks keep the jobs from storing.
		std::unique_ptr<FadeWriteBack::Stores> stores{ writeBack.ready.exchange(nullptr, std::memory_order_acq_rel) };
		if (!stores)
			return;
		writeBack.readyStores.store(0, std::memory_order_relaxed);
		// The nodes may be gone once the publication is released. That is a defect, so it is logged.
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
			// The engine owns the other bits. One exchange, so no reader finds a shown node without them.
			auto* node = static_cast<std::byte*>(store.node);
			std::atomic_ref<std::uint32_t> flags(*reinterpret_cast<std::uint32_t*>(node + SceneRenderer::Engine::kObjectFlags));
			for (std::uint32_t seen = flags.load(std::memory_order_relaxed);
				!flags.compare_exchange_weak(seen, (seen & ~kFadeFlagMask) | store.flags, std::memory_order_relaxed);) {}
			std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kCurrentFade)).store(store.fade, std::memory_order_relaxed);
			// A seed read from the node later needs both: a stale 1 beside a currentFade of 0 and the faded-in flag never fades back in.
			std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kAmountFade)).store(store.amountFade, std::memory_order_relaxed);
			std::uint32_t fields = SceneCapture::NodeRecord::kFadeCurrent;
			if (store.lod) {
				std::atomic_ref<float>(*reinterpret_cast<float*>(node + FadeNodeField::kBlend)).store(store.blend, std::memory_order_relaxed);
				// Both level bytes in one store, so no reader sees one new and the other old. The LOD type between them is the engine's.
				std::atomic_ref<std::uint16_t> levels(*reinterpret_cast<std::uint16_t*>(node + FadeNodeField::kLodLevel));
				for (std::uint16_t seen = levels.load(std::memory_order_relaxed);
					!levels.compare_exchange_weak(seen, static_cast<std::uint16_t>((store.levels & ~0xF00u) | (seen & 0xF00u)), std::memory_order_relaxed);) {}
				fields |= SceneCapture::NodeRecord::kFadeLevel;
			}
			SceneTracker::Get().PushWritten(store.node, [&] { return SceneCapture::Update{ fields, SceneCapture::CaptureNodeFields(*static_cast<const RE::NiAVObject*>(store.node), fields) }; });
			// The simulation publication takes the fade and sort of the node's geometries again.
			ScenePublish::NoteFade(store.node);
			++applied;
		}
		writeBack.applied.fetch_add(applied, std::memory_order_relaxed);
		writeBack.notWritten.fetch_add(notWritten, std::memory_order_relaxed);
		writeBack.storeNs.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count()),
			std::memory_order_relaxed);
	}

	void AdoptWriteBack(const std::shared_ptr<FadeWriteBack>& a_writeBack)
	{
		currentWriteBack.Publish(std::make_shared<const std::weak_ptr<FadeWriteBack>>(a_writeBack));
	}

	void FadeWriteBack::Post(std::uint32_t a_frame, std::vector<FadeEvent> a_events, Source a_source)
	{
		static auto& lane = ::RenderGraph::Frame::MakeLane({ "fade write-back", ::RenderGraph::Frame::Executor::Preparation, org::async::TaskDispatch::Cpu },
			[] { PrepareStores(); });
		harvested.fetch_add(1, std::memory_order_relaxed);
		if (a_events.empty())
			return;
		events.fetch_add(a_events.size(), std::memory_order_relaxed);
		harvestedWithEvents.fetch_add(1, std::memory_order_relaxed);
		pendingBatches.fetch_add(1, std::memory_order_relaxed);
		batches.Push(new Batch{ .events = std::move(a_events), .frame = a_frame, .source = std::move(a_source) });
		(void)lane.Notify();
	}

	void FadeWriteBack::Harvest(std::uint32_t a_frame, const org::RunReadback::ListRead& a_read)
	{
		if (!a_read.words)
			return;
		const auto* first = reinterpret_cast<const FadeEvent*>(a_read.words + kFadeEventHeaderWords);
		const auto& view = Scene::FrameView::Get();
		Post(a_frame, std::vector<FadeEvent>(first, first + std::min(a_read.count, a_read.capacity)),
			{ view.AcceptedTables(), view.InstalledSequence(), view.InstalledRetirement() });
	}

	void KickFadeWriteBack()
	{
		const auto* scene = IndirectDraws::Get().Scene();
		const auto* fades = scene ? SceneOf(*scene) : nullptr;
		if (!fades || !fades->fadeWriteBack)
			return;
		auto& writeBack = *fades->fadeWriteBack;
		// Also the runs that never commit again, after a pipeline switch or a graph rebuild.
		writeBack.armed.Submitted([] { return ::RenderGraph::Frame::Retirement::SubmittedPoint(); });
		writeBack.armed.TakeCompleted(::RenderGraph::Frame::Retirement::Clock()->Completed(), [&](std::uint32_t a_region, std::uint32_t a_frame) {
			writeBack.list->ReadList(a_region, [&](const org::RunReadback::ListRead& a_read) { writeBack.Harvest(a_frame, a_read); });
		});
	}

	namespace
	{
		/** @brief The applied frames with room for a_rows root slots. Write-back lane. */
		std::shared_ptr<FadeWriteBack::AppliedFrames> AppliedFramesFor(FadeWriteBack& a_writeBack, std::size_t a_rows)
		{
			auto frames = a_writeBack.appliedFrame.Load();
			const std::size_t held = frames ? frames->size() : 0;
			if (held >= a_rows)
				return frames;
			auto larger = std::make_shared<FadeWriteBack::AppliedFrames>(std::max(a_rows, held * 2));
			for (std::size_t root = 0; root < held; ++root)
				(*larger)[root].store((*frames)[root].load(std::memory_order_relaxed), std::memory_order_relaxed);
			a_writeBack.appliedFrame.Publish(larger);
			return larger;
		}

		/** @brief Adds the stores of a_batch's events, looked up in the batch's own root list. */
		void TakeEvents(FadeWriteBack& a_writeBack, const FadeWriteBack::Batch& a_batch, std::vector<FadeWriteBack::Stores::Store>& a_stores)
		{
			if (!a_batch.source.tables)
				return;
			const auto list = Extensions::RootListOf(*a_batch.source.tables);
			const auto appliedFrame = AppliedFramesFor(a_writeBack, list.rows.size());
			for (const auto& event : a_batch.events) {
				const std::uint32_t appliedBefore = event.root < list.rows.size() ? (*appliedFrame)[event.root].load(std::memory_order_relaxed) : 0u;
				// The root was listed again, or a later event was applied.
				if (event.root >= list.rows.size() || list.rows[event.root].generation != event.generation ||
					!list.nodes[event.root] || a_batch.frame < appliedBefore) {
					LogLost("[DCLF] fade write-back: event stale: root {} gen {} (list {} rows, row gen {}, node {}), frame {} applied {}, fade {:.3f}", event.root,
						event.generation, list.rows.size(), event.root < list.rows.size() ? list.rows[event.root].generation : 0u,
						event.root < list.rows.size() ? list.nodes[event.root] : nullptr,
						a_batch.frame, appliedBefore, event.currentFade);
					a_writeBack.stale.fetch_add(1, std::memory_order_relaxed);
					continue;
				}
				(*appliedFrame)[event.root].store(a_batch.frame, std::memory_order_relaxed);
				const std::uint32_t plan = list.rows[event.root].bits & kFadeRootPlanMask;
				a_stores.push_back({ const_cast<void*>(list.nodes[event.root]), event.generation, event.flags & kFadeFlagMask, event.currentFade, event.amountFade,
					plan == kFadeRootLeaf || plan == kFadeRootTree, event.levels, event.blend });
			}
		}

		/** @brief The write-back lane's pass. */
		void PrepareStores()
		{
			const auto writeBack = CurrentWriteBack();
			if (!writeBack)
				return;
			auto& state = *writeBack;
			// Recordings may finish out of order.
			std::vector<std::unique_ptr<FadeWriteBack::Batch>> batches;
			state.batches.Drain([&](FadeWriteBack::Batch* a_batch) { batches.emplace_back(a_batch); });
			if (batches.empty())
				return;
			DCLF_ZONE("CS.DCLF.FadeWriteBack");
			state.pendingBatches.fetch_sub(batches.size(), std::memory_order_relaxed);
			std::ranges::stable_sort(batches, {}, [](const auto& a_batch) { return a_batch->frame; });
			auto stores = std::make_unique<FadeWriteBack::Stores>();
			// The oldest retirement node also holds every newer one.
			const auto& oldest = (*std::ranges::min_element(batches, {}, [](const auto& a_batch) { return a_batch->source.publication; }))->source;
			stores->publication = oldest.publication;
			stores->retirement = oldest.retirement;
			for (const auto& batch : batches)
				TakeEvents(state, *batch, stores->stores);
			// Stores of an earlier pass that were not written yet go first.
			if (std::unique_ptr<FadeWriteBack::Stores> earlier{ state.ready.exchange(nullptr, std::memory_order_acq_rel) }) {
				earlier->stores.insert(earlier->stores.end(), stores->stores.begin(), stores->stores.end());
				if (stores->publication < earlier->publication) {
					earlier->publication = stores->publication;
					earlier->retirement = stores->retirement;
				}
				stores = std::move(earlier);
			}
			if (!stores->stores.empty()) {
				state.readyStores.store(stores->stores.size(), std::memory_order_relaxed);
				state.ready.store(stores.release(), std::memory_order_release);
			}
		}
	}

	WriteBackCensus PeekWriteBackCensus(bool a_frames)
	{
		WriteBackCensus census;
		const auto writeBack = CurrentWriteBack();
		if (!writeBack)
			return census;
		const auto& w = *writeBack;
		census.present = true;
		census.applied = w.applied.load(std::memory_order_relaxed);
		census.stale = w.stale.load(std::memory_order_relaxed);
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
