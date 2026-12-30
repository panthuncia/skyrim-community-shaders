#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/Extensions/Registry.h"
#include "SceneRenderer/Render/IndirectDraws.h"

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written on the main thread by the early hooks, before InstallFeatures reads them.
		bool entryOwnershipInstalled = false;
	}

	static_assert(Api::kNodeFieldFadeAmount == SceneCapture::NodeRecord::kFadeAmount, "the Api's node fields are the capture's");

	void NoteEntryOwnershipInstalled() { entryOwnershipInstalled = true; }
	bool EntryOwnershipInstalled() { return entryOwnershipInstalled; }

	void OwnedRootsChanged(const Api::OwnedRootsChange& a_change)
	{
		for (const auto& observer : RegisteredOwnedRootsObservers())
			if (observer.changed)
				observer.changed(a_change);
	}

	void OwnedRootsUpdateEntry()
	{
		for (const auto& observer : RegisteredOwnedRootsObservers())
			if (observer.updateEntry)
				observer.updateEntry();
	}

	void OwnedRootsAfterWrites()
	{
		for (const auto& observer : RegisteredOwnedRootsObservers())
			if (observer.afterWrites)
				observer.afterWrites();
	}

	bool OwnedRootVerdict(const void* a_root) { return IndirectDraws::Get().AccumulatedVerdict(a_root); }
	bool ListedVerdictOf(const void* a_root, bool& a_visible) { return IndirectDraws::Get().AccumulatedVerdictOf(a_root, a_visible); }
}
