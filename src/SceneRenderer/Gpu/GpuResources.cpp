// Buffer resolution and leases. Each instance runs on its owner's thread.

#include "SceneRenderer/Gpu/GpuResources.h"
#include "Snapshot/Holders.h"

#include <chrono>
#include <exception>

#include "EnginePorts/Buffers/EngineBuffers.h"
#include "RenderGraph/ImageImport.h"
#include "RenderGraph/Native/NativeInterop.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/UndeclaredAccess.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Resources/RangePool.h>

namespace SceneRenderer
{
	namespace
	{
		// Shared by the instances, so a generation names one import whichever instance made it.
		std::atomic<std::uint64_t> nextGeneration{ 1 };

		// Sets the contents of a buffer that is not in the geometry pool apart from the pool's numbers.
		constexpr std::uint64_t kOutsidePool = 1ull << 63;

		// Only the owner writes these counters, so a relaxed load and store is enough.
		template <class T, class U>
		void Bump(std::atomic<T>& a_counter, U a_amount)
		{
			a_counter.store(a_counter.load(std::memory_order_relaxed) + static_cast<T>(a_amount), std::memory_order_relaxed);
		}
	}

	GpuResources& GpuResources::Scene()
	{
		static GpuResources resources;
		return resources;
	}

	GpuResources& GpuResources::Frame()
	{
		static GpuResources resources;
		return resources;
	}

	bool GpuResources::Enabled() const
	{
		return RenderGraphRuntime::Get().IsActive();
	}

	std::optional<GpuResources::LeasedBuffer> GpuResources::Acquire(ID3D11Buffer* a_buffer, std::source_location a_where)
	{
		if (!a_buffer)
			return std::nullopt;
		// Not for the engine's buffers on the graph, which would report ring chunks as undeclared.
		const auto note = [&] {
			if (RenderGraph::UndeclaredAccess::On())
				RenderGraph::UndeclaredAccess::NoteBuffer(a_buffer, "GpuResources::Acquire", a_where);
		};
		if (const auto it = entries.find(a_buffer); it != entries.end()) {
			if (auto owner = it->second.owner.lock()) {
				if (!it->second.graphMade)
					note();
				return LeasedBuffer{ it->second.buffer, it->second.generation, it->second.contents, std::shared_ptr<const void>(std::move(owner)) };
			}
			// Its last lease went, so a buffer at this address now is a new one.
			Erase(it);
		}

		// The engine's buffers on the graph are read directly.
		if (auto direct = RenderGraph::Engine::Buffers::Resolve(a_buffer)) {
			if (!direct->address) {
				Bump(counters.rejected, 1);
				return std::nullopt;
			}
			winrt::com_ptr<ID3D11Buffer> reference;
			reference.copy_from(a_buffer);
			return Insert(a_buffer, std::move(reference), Buffer{ 0, 0, direct->size, direct->address, direct->ref }, &*direct);
		}
		note();

		const auto start = std::chrono::steady_clock::now();
		winrt::com_ptr<ID3D11Buffer> reference;
		reference.copy_from(a_buffer);
		std::optional<LeasedBuffer> lease;
		NativeResourceInfo info{};
		if (RenderGraphRuntime::Get().DescribeResource(a_buffer, info) && info.kind == NativeResourceKind::Buffer && info.buffer.address != 0)
			lease = Insert(a_buffer, std::move(reference),
				Buffer{ reinterpret_cast<std::uint64_t>(info.buffer.buffer), info.buffer.offset, info.buffer.size, info.buffer.address });
		if (!lease)
			Bump(counters.rejected, 1);
		NoteResolve(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), 1);
		return lease;
	}

	Util::Resolved<GpuResources::MeshLease> GpuResources::LeaseMesh(ID3D11Buffer* a_vertex, ID3D11Buffer* a_index)
	{
		using Result = Util::Resolved<MeshLease>;
		if (!a_vertex || !a_index)
			return Result::Empty();
		if (!Enabled())
			return Result::Pending(Util::Wake::ContextPublished, "the render graph is not up yet");
		auto vertex = Acquire(a_vertex);
		if (!vertex)
			return Result::Never("its vertex buffer cannot be imported");
		auto index = Acquire(a_index);
		if (!index)
			return Result::Never("its index buffer cannot be imported");
		if (!vertex->buffer.ref || !index->buffer.ref)
			return Result::Never("a buffer of it has no view");
		return Result::Ready({ std::move(*vertex), std::move(*index) });
	}

	GpuResources::LeasedBuffer GpuResources::Insert(ID3D11Buffer* a_buffer, winrt::com_ptr<ID3D11Buffer> a_reference, const Buffer& a_resolved,
		RenderGraph::Engine::Buffers::Direct* a_direct)
	{
		Entry entry;
		entry.buffer = a_resolved;
		entry.generation = nextGeneration.fetch_add(1, std::memory_order_relaxed);
		if (!entry.generation)
			std::terminate();
		entry.contents = a_direct && a_direct->range ? a_direct->contents : entry.generation | kOutsidePool;
		entry.graphMade = a_direct != nullptr;
		// The lease holds the reference the description was taken under, so the address cannot be reused while it lives.
		auto* held = new Held;
		held->reference = std::move(a_reference);
		// Only a buffer the graph did not make has no ref yet.
		if (!entry.buffer.ref)
			if (auto* host = RenderGraphRuntime::Get().Host())
				entry.buffer.ref = RenderGraph::ImportBufferRef(org::host::Device(*host), entry.buffer.vkBuffer, entry.buffer.offset, entry.buffer.size, entry.buffer.address, held->refKeep);
		held->place = entry.buffer;
		held->contents = entry.contents;
		if (a_direct && a_direct->range) {
			held->range = std::move(a_direct->range);
			held->place.size = held->range->Size();
			geometry.insert_or_assign(entry.contents, a_buffer);
		}
		std::shared_ptr<Held> owner(held, [released = released, key = a_buffer](Held* a_held) {
			delete a_held;
			released->Push(key);
		});
		entry.owner = owner;
		LeasedBuffer lease{ entry.buffer, entry.generation, entry.contents, std::shared_ptr<const void>(std::move(owner)) };
		entries.insert_or_assign(a_buffer, std::move(entry));
		Bump(counters.cached, 1);
		return lease;
	}

	GpuResources::Buffer GpuResources::PlaceOf(const std::shared_ptr<const void>& a_owner)
	{
		return a_owner ? static_cast<const Held*>(a_owner.get())->place : Buffer{};
	}

	std::shared_ptr<const org::Range> GpuResources::RangeOf(const std::shared_ptr<const void>& a_owner)
	{
		return a_owner ? static_cast<const Held*>(a_owner.get())->range : nullptr;
	}

	std::uint64_t GpuResources::ContentsOf(const std::shared_ptr<const void>& a_owner)
	{
		return a_owner ? static_cast<const Held*>(a_owner.get())->contents : 0;
	}

	void GpuResources::Erase(Entries::iterator a_entry)
	{
		if (!(a_entry->second.contents & kOutsidePool))
			geometry.erase(a_entry->second.contents);
		entries.erase(a_entry);
		Bump(counters.cached, -1);
	}

	void GpuResources::TakeRangeMoves()
	{
		const auto* pool = RenderGraphRuntime::Get().GeometryPool();
		if (!pool)
			return;
		const auto check = [this](ID3D11Buffer* a_buffer) {
			const auto e = entries.find(a_buffer);
			if (e == entries.end())
				return;
			// Without a lease there is nobody to tell, and the buffer may be gone. BeginFrame drops the entry.
			const auto held = e->second.owner.lock();
			if (!held || !held->range)
				return;
			if (const auto now = RenderGraph::Engine::Buffers::Resolve(a_buffer); now && now->range == held->range && now->contents == held->contents)
				return;  // leased after the move or the write
			moves.Note(a_buffer);
			Erase(e);
		};
		const bool complete = pool->ReadMoves(rangeMoves, [&](const org::RangeMoves& a_moves) {
			for (const auto contents : a_moves.contents)
				if (const auto it = geometry.find(contents); it != geometry.end())
					check(it->second);
		});
		if (complete)
			return;
		std::vector<ID3D11Buffer*> all;
		all.reserve(geometry.size());
		for (const auto& [contents, buffer] : geometry)
			all.push_back(buffer);
		for (auto* buffer : all)
			check(buffer);
	}

	void GpuResources::NoteResolve(double a_ms, std::uint64_t a_buffers)
	{
		Bump(counters.resolvedTotal, a_buffers);
		Bump(counters.resolveMsTotal, a_ms);
		if (a_ms > counters.resolveMsMax.load(std::memory_order_relaxed))
			counters.resolveMsMax.store(a_ms, std::memory_order_relaxed);
	}

	void GpuResources::BeginFrame()
	{
		released->Drain([this](ID3D11Buffer*&& a_key) {
			// A key resolved again since has a live lease, so that entry stays.
			if (const auto it = entries.find(a_key); it != entries.end() && it->second.owner.expired())
				Erase(it);
		});
		moves.Trim();
		TakeRangeMoves();
	}

	GpuResources::Stats GpuResources::GetStats() const
	{
		Stats stats;
		stats.cached = counters.cached.load(std::memory_order_relaxed);
		stats.rejected = counters.rejected.load(std::memory_order_relaxed);
		stats.resolvedTotal = counters.resolvedTotal.load(std::memory_order_relaxed);
		stats.resolveMsTotal = counters.resolveMsTotal.load(std::memory_order_relaxed);
		stats.resolveMsMax = counters.resolveMsMax.load(std::memory_order_relaxed);
		return stats;
	}

	void GpuResources::Clear()
	{
		entries.clear();
		geometry.clear();
		released->Discard();
		moves.Invalidate();
		for (auto* counter : { &counters.cached, &counters.rejected })
			counter->store(0, std::memory_order_relaxed);
		counters.resolvedTotal.store(0, std::memory_order_relaxed);
		counters.resolveMsTotal.store(0.0, std::memory_order_relaxed);
		counters.resolveMsMax.store(0.0, std::memory_order_relaxed);
	}

	namespace
	{
		// An entry goes once its lease's holders let go and the buffer's release is seen, so it lasts as long as what holds the lease: a
		// geometry the mirror still records keeps its buffers' leases across a world's end.
		[[maybe_unused]] const bool g_sceneLeaseHolders = Snapshot::Holders::Register({ .name = "DCLF.GpuResources.SceneLeases", .bound = Snapshot::Holders::Bound::Record, .side = Snapshot::Holders::Side::Any, .count = [] { return Snapshot::Holders::Count{ .items = GpuResources::Scene().GetStats().cached }; }, .holds = "a cached lease on an engine D3D11 buffer (its com_ptr), the scene pass's" });
		[[maybe_unused]] const bool g_frameLeaseHolders = Snapshot::Holders::Register({ .name = "DCLF.GpuResources.FrameLeases", .bound = Snapshot::Holders::Bound::Frame, .side = Snapshot::Holders::Side::Any, .count = [] { return Snapshot::Holders::Count{ .items = GpuResources::Frame().GetStats().cached }; }, .holds = "a cached lease on an engine D3D11 buffer (its com_ptr), the render thread's" });
	}
}
