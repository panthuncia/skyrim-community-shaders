#include "MeshReleaseWatch.h"

#include "EnginePorts/Buffers/EngineBuffers.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/FrameAnchors.h"
#include "SceneRenderer/EngineAccess/Capture/LoadedCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneTracker.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/LiveReads.h"
#include "Snapshot/Holders.h"

#include <ankerl/unordered_dense.h>

#include <atomic>
#include <cstdint>
#include <utility>

namespace SceneRenderer::MeshReleaseWatch
{
	namespace
	{
		struct Holder
		{
			RE::NiPointer<RE::BSGeometry> geometry;  // holder: DCLF.MeshReleaseWatch.Holders
			const void* mesh = nullptr;              // the record's, only compared
		};
		// The scene lane pushes, the main thread drains.
		RenderGraph::Frame::EventQueue<Holder, 256> holders;

		// The last reference to a geometry goes back through the engine lane, as every other DCLF reference does.
		void Release(Holder&& a_holder)
		{
			EngineReleases::Push(RE::NiPointer<RE::NiRefObject>(std::move(a_holder.geometry)));
		}

		void ReleaseHolders()
		{
			holders.Drain([](Holder&& a_holder) { Release(std::move(a_holder)); });
		}

		namespace H = ::Snapshot::Holders;
		[[maybe_unused]] const bool g_holders = H::Register({ .name = "DCLF.MeshReleaseWatch.Holders",
			.bound = H::Bound::World,
			.side = H::Side::Any,
			.count = [] { return H::Count{ .items = holders.Count() }; },
			.holds = "a geometry whose mesh the main thread's next check compares",
			.end = &ReleaseHolders,
			.endSide = H::Side::Game });
		// A scene pass still under way at the world's end can name one more, and no frame checks it then.
		[[maybe_unused]] const bool g_outOfWorldDrain = H::AddOutOfWorldDrain(H::Side::Game, &ReleaseHolders);

		/** @brief On the plugin's thread, before the engine's release. a_mesh is a key from here on. */
		void OnPluginRelease(const void* a_mesh, const void* a_caller)
		{
			static std::atomic_flag logged;
			if (!logged.test_and_set(std::memory_order_relaxed))
				logger::info("[DCLF] {} releases meshes itself: the shapes that drew them are compared", ::RenderGraph::Engine::Tripwire::ModuleNameAt(a_caller));
			// A capture from a load that has the old mesh is not used.
			LoadedCapture::NoteWrite(a_mesh);
			SceneTracker::Get().PushWritten([&] {
				SceneCapture::Update update;
				update.releasedMesh = a_mesh;
				return update;
			});
		}
	}

	void Install()
	{
		::RenderGraph::Engine::Buffers::SetPluginReleaseHandler(&OnPluginRelease);
	}

	void NoteHolder(RE::NiPointer<RE::BSGeometry> a_geometry, const void* a_mesh)
	{
		if (a_geometry && a_mesh)
			holders.Push({ std::move(a_geometry), a_mesh });
	}

	void CheckHolders()
	{
		if (holders.Empty() || !::FrameAnchors::IsMainThread())
			return;
		// Several meshes of one geometry may have been released since the last check. The newest entry has the newest record's mesh.
		ankerl::unordered_dense::map<const void*, Holder> named;
		holders.Drain([&](Holder&& a_holder) {
			auto& entry = named[a_holder.geometry.get()];
			Release(std::exchange(entry, std::move(a_holder)));
		});
		const Engine::LiveReads::HookScope hook;
		for (auto& [key, holder] : named) {
			const auto* geometry = holder.geometry.get();
			const void* now = geometry->GetGeometryRuntimeData().rendererData;
			// One that left the world is captured whole at its next attach.
			if (now != holder.mesh && SceneCapture::InWorld(geometry)) {
				static std::uint64_t s_captured = 0;
				if (s_captured++ < 8)
					logger::info("[DCLF] mesh of {} replaced outside the engine's writers ({:p} -> {:p}): captured again", geometry->name.c_str(), holder.mesh, now);
				Scene::PushGeometryUpdate(geometry, SceneCapture::GeometryRecord::kRenderer);
				// XPMF changes the shape's alpha property with its mesh, and that is not reported either.
				Scene::PushLeafUpdate(*geometry);
			}
			Release(std::move(holder));
		}
	}
}
