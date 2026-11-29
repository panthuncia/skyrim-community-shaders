#include "Scheduling/EngineThreads.h"

namespace Scheduling::EngineThreads
{
	void RaiseServingThread()
	{
		if (REL::Module::IsVR())
			return;
		// BSThread::Create keeps the thread's handle at +0x30 (SE 0x140c07de0, AE 0x140cc9f10).
		auto* serving = RE::JobListManager::ServingThread::GetSingleton();
		if (!serving || !serving->thread) {
			logger::warn("[Scheduling] JobListManager's serving thread is not made yet; its priority stays below normal");
			return;
		}
		if (!::SetThreadPriority(serving->thread, THREAD_PRIORITY_ABOVE_NORMAL)) {
			logger::warn("[Scheduling] raising JobListManager's serving thread failed ({})", ::GetLastError());
			return;
		}
		logger::info("[Scheduling] JobListManager's serving thread (thread {}): above normal", serving->threadID);
	}
}
