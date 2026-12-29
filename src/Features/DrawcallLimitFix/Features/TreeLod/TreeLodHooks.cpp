// Tree LOD's engine side: the refill, AddGroup, RemoveGroup and block update hooks, on any thread, push events for the mirror.

#include "Features/DrawcallLimitFix/Features/TreeLod/TreeLod.h"
#include "Features/DrawcallLimitFix/Features/TreeLod/TreeLodMirror.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RenderGraph/Fatal.h"
#include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "Utils/VersionedRelocation.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <utility>

namespace DCLF::Features::TreeLod
{
	namespace
	{
		namespace Layout = ::DCLF::TreeInstances;

		// The refill AE 31665 and the shape's AddGroup and RemoveGroup (vfuncs 0x1E0, 0x1E8) are SceneWriterFramework's tree LOD calls.
		constexpr Engine::Offset kBlockUpdate{ { 31659 }, { 30838 } };                    // AE 31659(block): refills the groups not up to date
		constexpr Engine::Offset kBlockUpdateSite{ { 31838, 0x1cf }, { 31051, 0x1df } };  // its one call, in the node update (AE 31838)
		// The tree types: 0x28-byte entries (width +4, height +8, base shape +0x20) and their count. A type past the count takes the first entry.
		constexpr Engine::Offset kTreeTypes{ { 402201 }, { 516088 } }, kTreeTypeCount{ { 402203 }, { 516090 } };
		constexpr std::size_t kTreeTypeBytes = 0x28;

		// The group the refill on this thread is packing, for AddGroup.
		thread_local const RE::BGSDistantTreeBlock::TreeGroup* refilling = nullptr;

		/*
		 * What the last block update's event of a group was packed from, by the shape's hash: the game updates the player's block again and again
		 * with nothing changed. A slot holds one group's key, so two groups that share one only pack more often. 0 matches nothing.
		 */
		constexpr std::size_t kPackedSlots = 4096;
		std::array<std::atomic<std::uint64_t>, kPackedSlots> packedFrom{};

		constexpr std::uint64_t Mix(std::uint64_t a_hash, std::uint64_t a_value)
		{
			a_hash = (a_hash ^ a_value) * 0x9E3779B97F4A7C15ull;
			return a_hash ^ (a_hash >> 32);
		}

		std::atomic<std::uint64_t>& PackedFrom(const void* a_shape)
		{
			return packedFrom[Mix(0, reinterpret_cast<std::uintptr_t>(a_shape)) % kPackedSlots];
		}

		// Refills nest, so PRE saves the outer refill's group in scratch and POST restores it.
		void OnRefill(const SWF_EventHeader* a_event, std::uintptr_t* a_scratch, void*)
		{
			if (SceneWriter::IsPre(a_event)) {
				a_scratch[0] = reinterpret_cast<std::uintptr_t>(refilling);
				refilling = SceneWriter::Arg<const RE::BGSDistantTreeBlock::TreeGroup*>(a_event, 1);
				return;
			}
			refilling = reinterpret_cast<const RE::BGSDistantTreeBlock::TreeGroup*>(a_scratch[0]);
		}

		// After the call, while its data is the caller's and still alive.
		void OnAddGroup(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			auto* shape = SceneWriter::Arg<RE::BSMultiStreamInstanceTriShape*>(a_event, 0);
			const auto count = SceneWriter::Arg<std::uint32_t>(a_event, 1);
			const auto* data = SceneWriter::Arg<const std::uint16_t*>(a_event, 2);
			const auto shorts = SceneWriter::Arg<std::uint32_t>(a_event, 3);
			// The engine has set the shape's world bound to a radius of 1.
			ScenePublish::PublishBounds(shape);
			if (refilling && shorts == Layout::kInstanceShorts) {
				PackedFrom(shape).store(0, std::memory_order_relaxed);
				Event event{ shape, std::vector<Layout::Instance>(count), Event::Kind::Add };
				if (count)
					std::memcpy(event.instances.data(), data, count * sizeof(Layout::Instance));
				const auto& translate = shape->local.translate;
				event.translate = { translate.x, translate.y, translate.z };
				const auto* types = Engine::Global<const std::byte*>(kTreeTypes);
				const auto type = static_cast<std::uint8_t>(refilling->treeType);
				if (types) {
					const auto* entry = types + (type < Engine::Global<std::uint32_t>(kTreeTypeCount) ? type * kTreeTypeBytes : 0);
					event.extent = std::max(*reinterpret_cast<const float*>(entry + 4), *reinterpret_cast<const float*>(entry + 8));
				}
				// The mesh's buffers are held until the render thread leases them.
				if (const auto* renderer = shape->GetGeometryRuntimeData().rendererData) {
					event.mesh.key = renderer;
					event.mesh.vertexBuffer.copy_from(reinterpret_cast<ID3D11Buffer*>(renderer->vertexBuffer));
					event.mesh.indexBuffer.copy_from(reinterpret_cast<ID3D11Buffer*>(renderer->indexBuffer));
					event.mesh.vertexDesc = std::bit_cast<std::uint64_t>(renderer->vertexDesc);
					event.mesh.indexCount = static_cast<std::uint32_t>(static_cast<RE::BSTriShape*>(shape)->GetTrishapeRuntimeData().triangleCount) * 3;
				}
				Push(std::move(event));
			}
		}

		void OnRemoveGroup(const SWF_EventHeader* a_event, std::uintptr_t*, void*)
		{
			auto* shape = SceneWriter::Arg<RE::BSMultiStreamInstanceTriShape*>(a_event, 0);
			if (Layout::IsEngineShape(shape)) {
				PackedFrom(shape).store(0, std::memory_order_relaxed);
				Push(Event{ shape, {}, Event::Kind::Remove });
			}
		}

		/*
		 * The block update's one call.
		 * The engine refills only groups whose shaderPropertyUpToDate is clear, so hidden instances stay at scale 0 after allVisible.
		 * DCLF repacks each changed group with the block's allVisible on this thread, and the drain applies only what differs.
		 */
		struct BlockUpdate
		{
			static void thunk(RE::BGSDistantTreeBlock* a_block)
			{
				func(a_block);
				// Only a group with a hidden instance packs differently with allVisible set and clear.
				for (auto* group : a_block->treeGroups) {
					if (!group || !group->geometry)
						continue;
					const auto count = std::min<std::uint32_t>(group->instances.size(), Layout::kMaxGroupInstances);
					bool hidden = false;
					auto from = Mix(reinterpret_cast<std::uintptr_t>(group->geometry.get()), count << 1 | (a_block->allVisible ? 1u : 0u));
					for (std::uint32_t i = 0; i < count; ++i) {
						const auto& data = group->instances[i];
						const auto bit = reinterpret_cast<const std::uint8_t&>(data.hidden) & 1u;
						hidden |= bit != 0;
						from = Mix(from, std::uint64_t{ data.x } | std::uint64_t{ data.y } << 16 | std::uint64_t{ data.z } << 32 | std::uint64_t{ data.rotZ } << 48);
						from = Mix(from, std::uint64_t{ data.scale } | std::uint64_t{ data.alpha } << 16 | std::uint64_t{ bit } << 32);
					}
					if (!hidden || PackedFrom(group->geometry.get()).exchange(from, std::memory_order_relaxed) == from)
						continue;
					Event event{ group->geometry.get(), {}, Event::Kind::Add, true };
					PackGroup(a_block->allVisible, *group, event.instances);
					Push(std::move(event));
				}
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void InstallHooks()
	{
		auto at = [](std::uintptr_t a_offset) { return REL::Offset(a_offset).address(); };
		// Chained onto whatever the call holds. PreflightHooks required a CALL.
		if (!Util::VersionedRelocation::IsCallTo(at(kBlockUpdateSite), at(kBlockUpdate)))
			logger::info("[DCLF] tree LOD: the block update's call is hooked by {}; DCLF's thunk chains onto it", HookSites::BranchTargetModule(at(kBlockUpdateSite)));
		SceneWriter::FollowCall(SWF_HOOK_TREE_LOD_REFILL, &OnRefill);
		SceneWriter::FollowCall(SWF_HOOK_INSTANCE_ADD_GROUP, &OnAddGroup, SWF_PHASE_POST);
		SceneWriter::FollowCall(SWF_HOOK_INSTANCE_REMOVE_GROUP, &OnRemoveGroup, SWF_PHASE_POST);
		stl::write_thunk_call<BlockUpdate>(at(kBlockUpdateSite));
	}

	void PreflightHooks()
	{
		HookSites::RequireCall("tree LOD's block update call", REL::Offset(kBlockUpdateSite).address());
	}
}
