#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/Extensions/CullInputs.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "Utils/Zones.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written on the main thread before InstallFeatures reads it.
		bool updateEntryInstalled = false;
		// Per need slot, its channel's index, or ~0u when unbound. Written at the end of InstallFeatures.
		std::array<std::uint32_t, kEngineChannelNeedSlots> boundChannelNeeds = [] {
			std::array<std::uint32_t, kEngineChannelNeedSlots> bound;
			bound.fill(~0u);
			return bound;
		}();
	}

	static_assert(Api::kNodeFieldFadeAmount == SceneCapture::NodeRecord::kFadeAmount, "the Api's node fields are the capture's");

	void BindEngineChannelNeeds(std::span<const std::string> a_needs)
	{
		const auto channels = RegisteredEngineChannels();
		for (std::size_t n = 0; n < a_needs.size() && n < kEngineChannelNeedSlots; ++n)
			for (std::uint32_t c = 0; c < channels.size(); ++c)
				if (channels[c].name == a_needs[n])
					boundChannelNeeds[n] = c;
	}

	void PushChannelKey(Api::EngineChannelId a_channel, const void* a_key)
	{
		std::uint32_t index = a_channel.index;
		if (index != ~0u && (index & kEngineChannelNeedBit)) {
			const std::uint32_t need = index & ~kEngineChannelNeedBit;
			index = need < kEngineChannelNeedSlots ? boundChannelNeeds[need] : ~0u;
		}
		const auto channels = RegisteredEngineChannels();
		if (index < channels.size() && channels[index].push)
			channels[index].push(a_key);
	}

	void InstallUpdateEntry()
	{
		// They build the programs and fades the writes need. PostPostLoad fails at its end.
		if (!MainWalkInstalled() || !RootStatesInstalled()) {
			HookSites::NoteFailed("the update entry", !MainWalkInstalled() ? "the main walk's hook (Features/Portals) is not installed" :
																			 "the root states' hooks (Features/Fades) are not installed");
			return;
		}
		updateEntryInstalled = true;
	}

	bool UpdateEntryInstalled() { return updateEntryInstalled; }

	void AtUpdateEntry()
	{
		if (!updateEntryInstalled)
			return;
		DCLF_ZONE("CS.DCLF.AccumulatedWrites");
		IndirectDraws::Get().WriteAccumulated();
		// The tree manager's loop later in this Main::Update reads these. Features/Fades' writers run last.
		for (const auto& observer : RegisteredOwnedRootsObservers())
			if (observer.updateEntry)
				observer.updateEntry();
		for (const auto& observer : RegisteredOwnedRootsObservers())
			if (observer.afterWrites)
				observer.afterWrites();
	}

	bool OwnedRootVerdict(const void* a_root) { return IndirectDraws::Get().AccumulatedVerdict(a_root); }
	bool ListedVerdictOf(const void* a_root, bool& a_visible) { return IndirectDraws::Get().AccumulatedVerdictOf(a_root, a_visible); }
}
