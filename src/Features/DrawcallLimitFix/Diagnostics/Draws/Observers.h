#pragma once

// The draws area's observers, subscribed by InstallDraws to the hook points of Events.h.

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Render/Payload/KeptStores.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"

namespace SceneRenderer::Draws
{
	struct CounterReadback;
}

namespace DCLF::Diagnostics
{
	struct MainEpochDone;
	struct CullLatchWritten;
	struct FadeInputsVaried;
	struct MainCullingSetup;
	struct ExtrasSending;
	struct ExtrasSent;
	template <class Store>
	struct StoreUpdated;
	struct ShadowBuilt;
	struct GeometryPosted;
	struct MeshRowSent;
	struct MainGraphPasses;
	struct MainVersionsSealed;

	void InstallDraws();

	// Culling counters, every run.
	void NoteCullLatch(const CullLatchWritten& a_written);
	void ReadCullCounters(const MainEpochDone& a_epoch);
	// Commit warnings and setup log, every run.
	void LogFadeInputsVaried(const FadeInputsVaried& a_varied);
	void LogCullingSetup(const MainCullingSetup& a_setup);
	// Every build but a release profile (LeaseCheck.cpp).
	void CheckGeometryLeases(const GeometryPosted& a_posted);
	void CheckMeshLease(const MeshRowSent& a_sent);
	// CS_DCLF_PARITY: set parity (SetParity.cpp).
	void GrowSetParityCopies(const MainVersionsSealed& a_sealed);
	void AppendSetParityPass(const MainGraphPasses& a_passes);
	void ReadSetParityCopies(const CullLatchWritten& a_written);
	void CheckSetParity(const MainEpochDone& a_epoch);
	// CS_DCLF_PARITY: the colour segment's plain buckets against the shape's plan (PlainBucketParity.cpp).
	void GrowPlainBucketCopies(const MainVersionsSealed& a_sealed);
	void AppendPlainBucketPass(const MainGraphPasses& a_passes);
	void ReadPlainBucketCopies(const CullLatchWritten& a_written);
	void CheckPlainBucketParity(const MainEpochDone& a_epoch);
	// CS_DCLF_PARITY: kept stores against rebuilds (KeptChecks.cpp).
	void MirrorExtras(const ExtrasSending& a_sending);
	void CheckExtras(const ExtrasSent& a_sent);
	void CheckObjectRecords(const StoreUpdated<Draws::ObjectRecordStore>& a_updated);
	void CheckGeometryDraws(const StoreUpdated<Draws::GeometryStore>& a_updated);
	void CheckDrawBound(const StoreUpdated<Draws::DrawBoundStore>& a_updated);
	void CheckKeptShadow(const ShadowBuilt& a_built);
	// CS_DCLF_PARITY: whether every resident slot's shading row was sampled.
	void CheckShadingSampled(const SceneTables& a_tables);
}
