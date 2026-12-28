#include "FileJobs.h"

#include "RenderGraph/Async/Lanes.h"
#include "Utils/ComScope.h"

namespace SkinFiles
{
	namespace
	{
		std::atomic<std::uint64_t> finishedLoads{ 0 };
		std::atomic<std::uint32_t> unfinishedSaves{ 0 };
	}

	void Post(std::function<void()> a_job)
	{
		using Job = std::function<void()>;
		// Never destroyed: a job may still run while the process ends.
		static auto* lane = new RenderGraph::Frame::JobLane<Job>({ "Advanced Skin files", RenderGraph::Frame::Executor::Streaming }, [](Job& a_run) {
			const Util::ComScope com;  // for WIC
			a_run();
		});
		lane->Post(std::move(a_job));
	}

	void PostSave(std::function<void()> a_job)
	{
		unfinishedSaves.fetch_add(1, std::memory_order_acq_rel);
		Post([job = std::move(a_job)] {
			job();
			unfinishedSaves.fetch_sub(1, std::memory_order_acq_rel);
			unfinishedSaves.notify_all();
		});
	}

	void FinishSaves()
	{
		auto left = unfinishedSaves.load(std::memory_order_acquire);
		if (!left)
			return;
		logger::info("[Advanced Skin] Waiting for {} file(s) being saved.", left);
		for (; left; left = unfinishedSaves.load(std::memory_order_acquire))
			unfinishedSaves.wait(left, std::memory_order_acquire);
	}

	std::uint64_t FinishedLoads() { return finishedLoads.load(std::memory_order_acquire); }
	void NoteFinishedLoad() { finishedLoads.fetch_add(1, std::memory_order_acq_rel); }
}
