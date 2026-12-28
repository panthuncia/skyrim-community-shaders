// The draws area's observers.

#include "Features/DrawcallLimitFix/Diagnostics/Install.h"

#include "CullCounters.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/LeaseEvents.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

namespace DCLF::Diagnostics
{
	void InstallDraws()
	{
		const auto& o = Observe();
		// The order after a main epoch is culling counters, set parity, then plain bucket parity. Features add theirs after.
		Subscribe<CullLatchWritten>(&NoteCullLatch);
		Subscribe<MainEpochDone>(&ReadCullCounters);
		Subscribe<MainGraphPasses>(&AppendCullCounterPass);
		Subscribe<FadeInputsVaried>(&LogFadeInputsVaried);
		Subscribe<MainCullingSetup>(&LogCullingSetup);
#if !defined(CS_RELEASE_PROFILE)
		Subscribe<GeometryPosted>(&CheckGeometryLeases);
		Subscribe<MeshRowSent>(&CheckMeshLease);
#endif
		if (!o.parity)
			return;
		Subscribe<MainVersionsSealed>(&GrowSetParityCopies);
		Subscribe<MainGraphPasses>(&AppendSetParityPass);
		Subscribe<CullLatchWritten>(&ReadSetParityCopies);
		Subscribe<MainEpochDone>(&CheckSetParity);
		Subscribe<MainVersionsSealed>(&GrowPlainBucketCopies);
		Subscribe<MainGraphPasses>(&AppendPlainBucketPass);
		Subscribe<CullLatchWritten>(&ReadPlainBucketCopies);
		Subscribe<MainEpochDone>(&CheckPlainBucketParity);
		// Read without waiting for the producer, so a lease the producer refused still shows as an unsampled row.
		Subscribe<MainEpochDone>([](const MainEpochDone& a_epoch) {
			static std::uint32_t epochs = 0;
			if (!a_epoch.depthOnly && ++epochs % 60 == 0)
				CheckShadingSampled(Scene::FrameView::Get().GetTables());
		});
		// The kept stores against a rebuild.
		Subscribe<ExtrasSending>(&MirrorExtras);
		Subscribe<ExtrasSent>(&CheckExtras);
		Subscribe(&CheckObjectRecords);
		Subscribe(&CheckGeometryDraws);
		Subscribe(&CheckDrawBound);
		Subscribe<ShadowBuilt>(&CheckKeptShadow);
	}
}
