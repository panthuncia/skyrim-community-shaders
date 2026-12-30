#include "Features/DrawcallLimitFix/Features/TreeLod/TreeLodMirror.h"
#include "Snapshot/Holders.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Gpu/GpuResources.h"
#include "SceneRenderer/Render/Dropped.h"
#include "SceneRenderer/Runtime/KeptState.h"
#include "SceneRenderer/Settings/Switches.h"

#include <cstring>

namespace DCLF::Features::TreeLod
{
	namespace
	{
		// SE's two are jmp thunks to the conversions, as its refill calls them.
		constexpr Engine::Offset kHalfToFloat{ { 76218 }, { 74492 } }, kFloatToHalf{ { 76217 }, { 74491 } };
		constexpr Engine::Offset kCos{ { 109720 }, { 102264 } }, kSin{ { 109721 }, { 102265 } };  // the CRT's, as the refill calls them

		// The render thread's id, from its first drain, so pushes from other threads can be counted.
		std::atomic<std::uint32_t> drainThread{ 0 };
		std::atomic<std::uint64_t> offThread{ 0 };
	}

	void PackGroup(bool a_allVisible, const RE::BGSDistantTreeBlock::TreeGroup& a_group, std::vector<TreeInstances::Instance>& a_out)
	{
		static const auto toFloat = reinterpret_cast<float (*)(std::uint16_t)>(REL::Offset(kHalfToFloat).address());
		static const auto toHalf = reinterpret_cast<std::uint16_t (*)(float)>(REL::Offset(kFloatToHalf).address());
		static const auto cosine = reinterpret_cast<float (*)(float)>(REL::Offset(kCos).address());
		static const auto sine = reinterpret_cast<float (*)(float)>(REL::Offset(kSin).address());
		const std::uint32_t count = std::min<std::uint32_t>(a_group.instances.size(), TreeInstances::kMaxGroupInstances);
		const std::uint16_t one = toHalf(Engine::Global<float>(Engine::Address::kFadeSpecialB));
		a_out.assign(count, {});
		for (std::uint32_t i = 0; i < count; ++i) {
			const auto& data = a_group.instances[i];
			// The hidden byte's bit 0 (dclf-architecture.md, "Tree instance hiding"); the block's allVisible ignores it.
			const bool hidden = !a_allVisible && (reinterpret_cast<const std::uint8_t&>(data.hidden) & 1);
			auto& s = a_out[i].shorts;
			s[0] = data.x;
			s[1] = data.y;
			s[2] = data.z;
			s[3] = hidden ? 0 : data.scale;
			s[4] = toHalf(cosine(toFloat(data.rotZ)));
			s[5] = toHalf(sine(toFloat(data.rotZ)));
			// The alpha is what the full tree's fade-in left. With allVisible there is no full tree, and nothing has set it back.
			s[6] = a_allVisible ? one : data.alpha;
			s[7] = one;
		}
	}

	void Push(Event&& a_event)
	{
		if (const auto drain = drainThread.load(std::memory_order_relaxed); drain && drain != GetCurrentThreadId())
			offThread.fetch_add(1, std::memory_order_relaxed);
		events.Push(std::move(a_event));
	}

	std::uint64_t TakeOffThread()
	{
		return offThread.exchange(0, std::memory_order_relaxed);
	}

	Mirror& RenderMirror()
	{
		static Mirror mirror;
		return mirror;
	}

	void Mirror::Drain()
	{
		drainThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
		events.Drain([&](Event&& a_event) {
			if (a_event.kind == Event::Kind::Remove) {
				++stats.removes;
				if (const auto it = groups.find(a_event.shape); it != groups.end()) {
					slotGroups[it->second.slot] = nullptr;
					slots.Release(it->second.slot);  // its row's count 0: the cull skips it
					RemoveMeshUser(it->second.mesh);
					groups.erase(it);
				}
				return;
			}
			if (a_event.intended) {
				const auto it = groups.find(a_event.shape);
				if (it == groups.end() || it->second.instances == a_event.instances)
					return;
				++stats.intended;
				it->second.instances = std::move(a_event.instances);
				it->second.row.count = static_cast<std::uint32_t>(it->second.instances.size());
				slots.Mark(it->second.slot);
				return;
			}
			++stats.adds;
			auto [it, inserted] = groups.try_emplace(a_event.shape);
			auto& group = it->second;
			if (inserted) {
				group.slot = slots.Acquire();
				slotGroups.resize(slots.Size());
				slotGroups[group.slot] = a_event.shape;
			}
			group.instances = std::move(a_event.instances);
			if (a_event.mesh.key != group.mesh) {
				const void* previous = group.mesh;
				group.mesh = meshes.Add(std::move(a_event.mesh));
				RemoveMeshUser(previous);
			}
			auto& row = group.row;
			std::copy_n(a_event.translate.data(), 3, row.translate);
			row.extent = a_event.extent;
			row.count = static_cast<std::uint32_t>(group.instances.size());
			const auto* mesh = meshes.Find(group.mesh);
			row.mesh = mesh ? mesh->slot : ~0u;
			slots.Mark(group.slot);
		});
		hasGroups.store(!groups.empty(), std::memory_order_release);
	}

	void Mirror::RemoveMeshUser(const void* a_key)
	{
		const auto removed = meshes.Remove(a_key);
		if (!removed || removed->row.indexCount != maxIndices)
			return;
		// Every instance draws as many vertices as the largest mesh has.
		maxIndices = 0;
		for (const auto& [key, mesh] : meshes.All())
			maxIndices = std::max(maxIndices, mesh.row.indexCount);
	}

	void Mirror::MarkAllChanged()
	{
		slots.MarkAll();
		meshes.MarkAll();
	}

	void Mirror::FollowMoves()
	{
		auto& gpu = GpuResources::Frame();
		gpu.BeginFrame();
		if (gpu.Enabled())
			meshes.FollowMoves(gpu);
	}

	void Mirror::TakeChanges(std::vector<std::uint32_t>& a_slots, std::vector<std::uint32_t>& a_meshes)
	{
		const auto fill = [&](Mesh& a_mesh) {
			const auto& source = a_mesh.source;
			a_mesh.row.vertexStride = static_cast<std::uint32_t>(source.vertexDesc & 0xF) * 4;
			a_mesh.row.texcoordOffset = static_cast<std::uint32_t>((source.vertexDesc >> 8) & 0xF) * 4;
			a_mesh.row.indexCount = source.indexCount;
			maxIndices = std::max(maxIndices, source.indexCount);
			return true;
		};
		const auto refused = [](const Mesh& a_mesh, const char* a_why) {
			logger::warn("[DCLF] tree LOD: mesh slot {} ({} indices, vertex desc {:#x}) is not drawn: {}", a_mesh.slot, a_mesh.source.indexCount, a_mesh.source.vertexDesc, a_why);
			NoteDropped("tree LOD", a_why, fmt::format("mesh of {} indices", a_mesh.source.indexCount));
		};
		meshes.Settle(GpuResources::Frame(), a_meshes, fill, refused);
		slots.Take(a_slots);
	}

	const Group* Mirror::GroupIn(std::uint32_t a_slot) const
	{
		const auto* shape = a_slot < slotGroups.size() ? slotGroups[a_slot] : nullptr;
		const auto it = shape ? groups.find(shape) : groups.end();
		return it != groups.end() ? &it->second : nullptr;
	}

	std::size_t Mirror::InstanceCount() const
	{
		std::size_t count = 0;
		for (const auto& [shape, group] : groups)
			count += group.instances.size();
		return count;
	}

	namespace
	{
		[[maybe_unused]] const bool g_treeLodMirrorHolders = Snapshot::Holders::Register({ .name = "DCLF.TreeLod.Mirror", .bound = Snapshot::Holders::Bound::Record, .side = Snapshot::Holders::Side::Render, .count = [] { return Snapshot::Holders::Count{ .items = RenderMirror().Size() }; }, .holds = "a mirrored tree LOD group" });
		[[maybe_unused]] const bool g_treeLodRetiredHolders = Snapshot::Holders::Register({ .name = "DCLF.TreeLod.Retired", .bound = Snapshot::Holders::Bound::Frame, .side = Snapshot::Holders::Side::Render, .count = [] { return Snapshot::Holders::Count{ .items = RenderMirror().RetiredCount() }; }, .holds = "a mesh lease no table names, waiting for the next tree LOD commit" });
	}
}
