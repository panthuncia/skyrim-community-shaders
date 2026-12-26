// Frame anchors: which thread is the main thread, and which thread owns rendering.

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "RenderGraph/FrameAnchorsInternal.h"

#include "Diagnostics/History/MenuTimes.h"

#include <Render/LatchBlock.h>

namespace FrameAnchors
{
	using namespace detail;

	namespace
	{
		std::atomic<DWORD> mainThread{ 0 };
		// The thread that owns rendering. 0 means the main thread, before the first claim.
		std::atomic<DWORD> renderOwner{ 0 };
		std::atomic<std::uint64_t> ownerChanges{ 0 };

		/** @brief The thread that owns rendering now: the last claim's, or the main thread before any. */
		DWORD Owner()
		{
			const DWORD stored = renderOwner.load(std::memory_order_acquire);
			return stored ? stored : mainThread.load(std::memory_order_acquire);
		}
	}

	void LatchMainThread()
	{
		mainThread.store(::GetCurrentThreadId(), std::memory_order_release);
	}

	bool IsMainThread()
	{
		return ::GetCurrentThreadId() == mainThread.load(std::memory_order_acquire);
	}

	bool IsRenderOwner()
	{
		const DWORD main = mainThread.load(std::memory_order_acquire);
		const DWORD self = ::GetCurrentThreadId();
		if (main == 0)
			return true;
		return Owner() == self;
	}

	void ClaimRenderOwnership()
	{
		if (mainThread.load(std::memory_order_acquire) == 0)
			return;
		const DWORD self = ::GetCurrentThreadId();
		// Every engine frame begins here: most claims are by the thread that already owns rendering.
		if (Owner() == self)
			return;
		// Drain the last owner's epochs to the queue first. Do it before taking the anchors' lock, since a pass recorded there may take it.
		RenderGraphRuntime::Get().DrainSubmissions("render ownership moved", true);
		// Under the mutex so no claim lands inside another thread's run or a main-thread Register.
		auto lock = Guard();
		const DWORD previous = Owner();
		if (previous == self)
			return;
		renderOwner.store(self, std::memory_order_release);
		const auto changes = ownerChanges.fetch_add(1, std::memory_order_acq_rel) + 1;
		RenderGraphRuntime::Get().MoveOwnerThread();
		Diagnostics::History::MenuTimes::NoteRenderingMoved();
		// A stage the last owner opened and did not commit keeps its staging run's write window; it moves with ownership.
		auto& state = Anchors();
		for (std::uint32_t d = 0; d < kDeclared; ++d)
			if (state.stagingWindow[d])
				org::LatchBlock::TransferWrites(state.stagingRun[d].lease);
		if (changes <= 32 || changes % 1000 == 0)
			logger::info("[ORG] render ownership: thread {} begins a frame and takes it from thread {} (change {})", self, previous, changes);
	}
}
