#pragma once

#include <optional>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <source_location>
#include <vector>

#include <winrt/base.h>

#include "RenderGraph/Async/EventQueue.h"
#include "RenderGraph/BufferRef.h"
#include "SceneRenderer/Gpu/MovedBuffers.h"
#include "Utils/Resolved.h"

namespace org
{
	class Range;
}

namespace RenderGraph::Engine::Buffers
{
	struct Direct;
}

namespace SceneRenderer
{
	/**
	 * @brief The game's buffers as the render graph sees them, handed out as leases. An entry lives as long as some lease on it.
	 *
	 * One instance per thread domain, each its maps' only user, so there is no lock. Leases may be released on any thread.
	 * Static geometry lies in the geometry pool: its lease holds the range, and BeginFrame reads from the pool which ranges moved.
	 */
	class GpuResources
	{
	public:
		struct Buffer
		{
			std::uint64_t vkBuffer = 0;  // VkBuffer or ID3D12Resource. 0 for a graph buffer
			std::uint64_t offset = 0;    // of the game's buffer within vkBuffer
			std::uint64_t size = 0;
			std::uint64_t address = 0;  // of the first byte
			RenderGraph::BufferRef ref;
		};
		struct LeasedBuffer
		{
			Buffer buffer;
			std::uint64_t generation = 0;       // unique per successful import
			std::uint64_t contents = 0;         // names the bytes: kept when the pool moves them, new after a write
			std::shared_ptr<const void> owner;  // pins the game's buffer and its range
		};

		struct Stats
		{
			std::uint32_t cached = 0;
			std::uint32_t rejected = 0;
			std::uint64_t resolvedTotal = 0;
			double resolveMsTotal = 0.0;
			double resolveMsMax = 0.0;
		};

		/** @brief For the scene pass's thread. */
		static GpuResources& Scene();
		/** @brief For the render thread: tree LOD meshes. */
		static GpuResources& Frame();

		/** @brief Any thread. */
		bool Enabled() const;

		/** @brief nullopt for a buffer that cannot be described, such as one the game can map. */
		std::optional<LeasedBuffer> Acquire(ID3D11Buffer* a_buffer, std::source_location a_where = std::source_location::current());

		struct MeshLease
		{
			LeasedBuffer vertex, index;
		};
		/** @brief Both of a mesh's buffers. Waits only until the graph is up: a buffer that cannot be leased after that never can. */
		Util::Resolved<MeshLease> LeaseMesh(ID3D11Buffer* a_vertex, ID3D11Buffer* a_index);

		/** @brief Before leases are taken. Removes entries whose last lease went. */
		void BeginFrame();

		/**
		 * @brief The owner's thread, after BeginFrame. The buffers moved or written since a_cursor last read. False when the log no longer reaches
		 * back that far: check everything kept.
		 */
		bool MovedSince(MovedBuffers::Cursor& a_cursor, std::vector<ID3D11Buffer*>& a_moved) const { return moves.Read(a_cursor, a_moved); }

		/** @brief For a LeasedBuffer's owner, on any thread. */
		static Buffer PlaceOf(const std::shared_ptr<const void>& a_owner);
		/** @brief The same: static geometry's range, null for any other buffer. */
		static std::shared_ptr<const org::Range> RangeOf(const std::shared_ptr<const void>& a_owner);
		/** @brief The same: LeasedBuffer::contents. */
		static std::uint64_t ContentsOf(const std::shared_ptr<const void>& a_owner);

		/** @brief Any thread. */
		Stats GetStats() const;

		void Clear();

	private:
		// Its last release ends the import.
		struct Held
		{
			winrt::com_ptr<ID3D11Buffer> reference;
			Buffer place;
			std::shared_ptr<const org::Range> range;  // static geometry's
			std::uint64_t contents = 0;
			std::shared_ptr<const void> refKeep;
		};
		struct Entry
		{
			Buffer buffer;
			std::uint64_t generation = 0;
			std::uint64_t contents = 0;
			std::weak_ptr<Held> owner;
			bool graphMade = false;  // on the graph: its passes are checked where its ref is made
		};
		// Keys whose last lease went, from any thread, for BeginFrame.
		using Released = RenderGraph::Frame::EventQueue<ID3D11Buffer*, 1024>;
		struct Counters
		{
			std::atomic<std::uint32_t> cached{ 0 }, rejected{ 0 };
			std::atomic<std::uint64_t> resolvedTotal{ 0 };
			std::atomic<double> resolveMsTotal{ 0.0 }, resolveMsMax{ 0.0 };
		};

		LeasedBuffer Insert(ID3D11Buffer* a_buffer, winrt::com_ptr<ID3D11Buffer> a_reference, const Buffer& a_resolved,
			RenderGraph::Engine::Buffers::Direct* a_direct = nullptr);
		/** @brief Drops the entries of static geometry the pool moved or wrote. Their leases still read the range they hold. */
		void TakeRangeMoves();
		using Entries = ankerl::unordered_dense::map<ID3D11Buffer*, Entry>;
		void Erase(Entries::iterator a_entry);
		void NoteResolve(double a_ms, std::uint64_t a_buffers);
		Entries entries;
		// Static geometry by contents, as the pool names what it moved.
		ankerl::unordered_dense::map<std::uint64_t, ID3D11Buffer*> geometry;
		std::uint64_t rangeMoves = 0;  // how far the pool's moves were read
		std::shared_ptr<Released> released = std::make_shared<Released>();
		MovedBuffers moves;
		Counters counters;
	};
}
