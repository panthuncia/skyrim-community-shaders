
#include "RenderGraph/ExternalWork.h"

#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchorsHost.h"
#include "RenderGraph/HostHooks.h"
#include "RenderGraph/RenderGraphRuntime.h"

#include <ORGModuleServices/Host/InOrderSubmit.h>
#include <OpenRenderGraph/Runtime.h>
#include <Render/RenderGraph/PersistentGraph.h>
#include <Render/Runtime/IUploadService.h>
#include <Render/Runtime/StagedUploadBatch.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace RenderGraph::ExternalWork
{
	namespace
	{
		struct State
		{
			std::mutex lock;
			std::unique_ptr<org::ExternalClient> client;
			std::shared_ptr<org::Runtime> runtime;
			bool shutDown = false;
			std::atomic<std::uint64_t> submissions{ 0 };
		};

		State& Get()
		{
			static State state;
			return state;
		}

		using UploadBatches = std::vector<std::shared_ptr<org::runtime::StagedUploadBatch>>;

		/** @brief The staged uploads queued so far. Render thread, with the state's lock. */
		UploadBatches TakeQueuedUploads(State& a_state)
		{
			const auto& uploads = a_state.runtime ? a_state.runtime->Uploads() : nullptr;
			UploadBatches batches;
			if (!uploads || !uploads->TakeStagedUploadsForSubmission(batches))
				batches.clear();
			return batches;
		}

		/** @brief With the state's lock. */
		void SubmitUploads(State& a_state, UploadBatches a_batches)
		{
			if (a_batches.empty())
				return;
			auto& batches = a_batches;
			// Held until the copies are submitted, so no graph's admission comes between the textures' states and their copies.
			std::unique_lock hold(a_state.runtime->Sequencer()->mutex);
			a_state.runtime->SeedFreshTextureUploads(batches, 0);
			auto keep = std::make_shared<const std::vector<std::shared_ptr<org::runtime::StagedUploadBatch>>>(std::move(batches));
			a_state.client->Submit(
				0, {},
				[keep](rhi::CommandList& a_list) {
					org::runtime::StagedUploadBatch::RecordCopies(a_list, *keep, "CS external work uploads");
					const auto full = rhi::FullMemoryBarrier();
					a_list.Barriers({ .globals = { &full, 1u } });
				},
				{}, keep, {});
		}

		/** @brief Copies queued contents (engine geometry, a texture's first ones) ahead of work outside the graphs that may use them. As
		*  TakeQueuedUploads. */
		void SubmitQueuedUploads(State& a_state)
		{
			SubmitUploads(a_state, TakeQueuedUploads(a_state));
		}
	}

	void Start(std::shared_ptr<org::Runtime> a_runtime, rhi::Device a_device)
	{
		auto& state = Get();
		std::lock_guard guard(state.lock);
		if (state.client || state.shutDown)
			RenderGraph::Fatal("external work", "ORG's external client was made twice, or after its shutdown");
		try {
			org::ExternalClient::Desc desc{};
			state.runtime = a_runtime;
			desc.runtime = std::move(a_runtime);
			desc.queues = { { a_device.GetQueue(rhi::QueueKind::Graphics), rhi::QueueKind::Graphics },  // in the graphs' order, since a handoff matches queues by slot
				{ a_device.GetQueue(rhi::QueueKind::Compute), rhi::QueueKind::Compute }, { a_device.GetQueue(rhi::QueueKind::Copy), rhi::QueueKind::Copy } };
			desc.name = "CS external work";
			desc.entryFullBarrier = true;
			desc.capacity = 256;  // so that a submission never waits for a slot
			state.client = std::make_unique<org::ExternalClient>(std::move(desc));
		} catch (const std::exception& e) {
			RenderGraph::Fatal("external work", fmt::format("ORG's external client could not be made: {}", e.what()));
		}
		logger::info(
			"[ORG] external work: ORG's external client is ready with the native device (open submissions: each leaves what it used "
			"in the state it declared, for the ledgers to carry on)");
	}

	bool Submit(std::string_view a_label, std::span<const Access> a_accesses, const std::function<void(rhi::CommandList&)>& a_record,
		std::shared_ptr<const void> a_keepAlive, std::span<const rhi::TimelinePoint> a_signals, std::span<const rhi::TimelinePoint> a_waits)
	{
		// Stages whose commit point this is come first on the GPU.
		::FrameAnchors::BeforeGpuWork("external work");
		// So do the epochs still on the submission thread.
		RenderGraphRuntime::Get().DrainSubmissions("external work");
		auto& state = Get();
		for (;;) {
			{
				std::lock_guard guard(state.lock);
				if (state.shutDown)  // the window closed
					return false;
				if (!state.client)
					RenderGraph::Fatal("external work", fmt::format("'{}' has no ORG external client to submit through (it is made with the native device)", a_label));
				try {
					SubmitQueuedUploads(state);
					state.client->Submit(0, a_accesses, a_record, a_signals, a_keepAlive, a_waits);
					state.submissions.fetch_add(1, std::memory_order_relaxed);
					return true;
				} catch (const org::ExternalClient::ResourceMoving&) {
					// The render thread is switching a resource to new memory, and nothing was recorded. It never throws this on that thread itself.
				} catch (const std::exception& e) {
					RenderGraph::Fatal("external work", fmt::format("ORG's external client could not submit '{}': {}", a_label, e.what()));
				}
			}
			std::this_thread::yield();  // the switch takes no lock of CS's and lasts a few calls
		}
	}

	bool SubmitInOrder(std::string_view a_label, std::span<const Access> a_accesses, const std::function<void(rhi::CommandList&)>& a_record,
		std::shared_ptr<const void> a_keepAlive, std::span<const rhi::TimelinePoint> a_signals, std::span<const rhi::TimelinePoint> a_waits)
	{
		static const org::services::host::InOrderHooks s_hooks = [] {
			org::services::host::InOrderHooks hooks;
			hooks.hooks = RenderGraph::MakeHostHooks();
			hooks.queues = [] { return RenderGraphRuntime::Get().QueuesSubmissions(); };
			hooks.enqueue = [](std::function<void()> a_closure) { RenderGraphRuntime::Get().QueueOnSubmitThread(std::move(a_closure)); };
			hooks.submitNow = Submit;
			hooks.beforeGpuWork = [] { ::FrameAnchors::BeforeGpuWork("external work"); };
			hooks.lock = &Get().lock;
			hooks.client = [] { return Get().client.get(); };
			hooks.shutDown = [] { return Get().shutDown; };
			hooks.takeAhead = []() -> std::function<void(org::ExternalClient&)> {
				return [uploads = TakeQueuedUploads(Get())](org::ExternalClient&) mutable { SubmitUploads(Get(), std::move(uploads)); };
			};
			hooks.submitted = [] { Get().submissions.fetch_add(1, std::memory_order_relaxed); };
			return hooks;
		}();
		return org::services::host::SubmitInOrder(a_label, a_accesses, a_record, std::move(a_keepAlive), a_signals, a_waits, s_hooks);
	}

	bool Available()
	{
		auto& state = Get();
		std::lock_guard guard(state.lock);
		return state.client && !state.shutDown;
	}

	void Shutdown()
	{
		auto& state = Get();
		std::lock_guard guard(state.lock);
		state.shutDown = true;
		if (!state.client)
			return;
		try {
			state.client->ShutdownTaskWorkers();
			state.client.reset();  // waits for every submission
		} catch (const std::exception& e) {
			logger::error("[ORG] external work: shutdown failed: {}", e.what());
			(void)state.client.release();
		}
		state.runtime.reset();
		logger::info("[ORG] external work: {} submissions in the session", state.submissions.load(std::memory_order_relaxed));
	}
}
