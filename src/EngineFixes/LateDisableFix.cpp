#include "LateDisableFix.h"

#include "EnginePorts/CodeCheck.h"

namespace
{
	struct DisableTask
	{
		static void thunk(RE::Actor* a_actor)
		{
			// Without a process Disable makes no controller, and runs through.
			if (a_actor->GetFormID() == 0 && a_actor->GetActorRuntimeData().currentProcess)
				return;
			func(a_actor);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void LateDisableFix::Install()
{
	if (REL::Module::IsVR()) {
		logger::info("[Engine Fixes] {} not applied: no verified VR addresses", GetName());
		return;
	}
	const auto site = REL::RelocationID(36016, 36991).address() + REL::Relocate(0xF81, 0x1128);
	RenderGraph::Engine::CodeCheck::RequireChainedCall("late disable fix", "the task queue's Disable", site, REL::RelocationID(36279, 37268).address());
	stl::write_thunk_call<DisableTask>(site);
}
