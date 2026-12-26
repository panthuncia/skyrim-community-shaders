#include "LateDisableFix.h"

#include "EnginePorts/CodeCheck.h"
#include "Utils/VersionedRelocation.h"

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
	const auto site = REL::RelocationID(36016, 36991).address() + REL::Relocate(0xF81, 0x1128);
	const auto target = Util::VersionedRelocation::GetCallTarget(site);
	if (target != REL::RelocationID(36279, 37268).address() && !(target && RenderGraph::Engine::CodeCheck::IsHook(target))) {
		logger::warn("[Engine Fixes] {} not applied: unexpected code at the task queue's Disable (another mod or an unverified runtime)", GetName());
		return;
	}
	stl::write_thunk_call<DisableTask>(site);
}
