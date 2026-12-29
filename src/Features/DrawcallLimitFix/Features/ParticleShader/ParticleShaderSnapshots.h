#pragma once

#include "Features/DrawcallLimitFix/Features/Particles/FollowedRecords.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace RE
{
	class BSGeometry;
}

namespace SceneRenderer::Api
{
	class InstallContext;
}

namespace DCLF::Features::ParticleShader
{
	/** @brief As the quad writer (AE 107051) lays a vertex out, four per quad. */
	inline constexpr std::uint32_t kVertexBytes = 0x30;
	inline constexpr std::uint32_t kQuadBytes = 4 * kVertexBytes;
	/** @brief The property bytes the draw's constants read: alpha to the emitter. */
	inline constexpr std::size_t kPropertyStart = 0x30, kPropertyEnd = 0x190;

	/** @brief By the dynamic data's allocation, not the vertex count. */
	std::uint32_t AllocatedQuads(const RE::BSGeometry& a_geometry);

	/**
	 * @brief The particle shader geometries' quads, so DCLF never reads them after the engine wrote them.
	 *
	 * A thunk after BSParticleShaderGeometry's UpdateDownwardPass (slot 0x2C, AE 107058), which writes the quads, copies them and the
	 * property's values into the geometry's triple buffer, on the job thread that updates the particle shader root (AE 17341). The palette rows
	 * producer takes the newest snapshot that fits the geometry's block. The engine may grow the allocation in that slot (AE 70953) and never
	 * shrinks it: for a snapshot bigger than the block the writer pushes a re-capture, and the old one draws until the bigger block is published.
	 */
	class Snapshots
	{
	public:
		static Snapshots& Get();
		static bool RegisterHolders();

		/** @brief Main thread, at install. */
		void Install(Api::InstallContext& a_context);

		struct Slot
		{
			std::vector<std::byte> vertices;  // quads * kQuadBytes
			std::uint32_t quads = 0;
			std::array<std::byte, kPropertyEnd - kPropertyStart> property{};
			float world[12]{};  // row-major 3x4: rotation times scale, translation in w
			float bound[4]{};
			float scale = 1.0f;
			std::uint64_t sequence = 0;  // 0: never written
		};

		class Record;
		/** @brief Producer only. */
		Record* Follow(const void* a_geometry);
		/** @brief The newest snapshot that fits a_blockQuads quads, or null. Tells the writer the block's size. Producer, one thread per record. */
		const Slot* Take(Record& a_record, std::uint32_t a_blockQuads);
		/** @brief Core captured a_geometry's record. Without a property in it, the writer has one to push again. Any thread. */
		void NoteCaptured(const RE::BSGeometry& a_geometry);
		/** @brief Prunes records and frees what no writer can hold. Producer, after its items. */
		void EndRun();

		struct Counters
		{
			std::uint64_t thunks = 0, captures = 0, contended = 0, grown = 0, unfit = 0, withoutSnapshot = 0, taken = 0, recaptured = 0;
			std::uint64_t published = 0, pruned = 0, leafRecaptured = 0;
			std::uint32_t followed = 0, peakQuads = 0;
		};
		Counters TakeCounters();

		~Snapshots();

	private:
		Snapshots();
		struct UpdateHook;

		/** @brief After the engine wrote a_geometry's quads. Any thread. */
		void Capture(const RE::BSGeometry& a_geometry);
		/** @brief Pushes a property recapture when its technique or textures changed. The record's writer only. */
		void NoteProperty(const RE::BSGeometry& a_geometry, Record& a_record);
		/** @brief Pushes a leaf recapture when a geometry no record follows has a property it has not pushed. Any thread. */
		void NoteUnfollowed(const RE::BSGeometry& a_geometry);

		bool installed = false;
		FollowedRecords<Record> records;

		/** @brief The property a geometry's last leaf recapture pushed, and the run the writer last saw it in. */
		struct Unfollowed
		{
			const void* property = nullptr;
			std::uint32_t run = 0;
		};
		std::mutex unfollowedLock;
		std::unordered_map<const void*, Unfollowed> unfollowed;

		std::atomic<std::uint64_t> thunks{ 0 }, captures{ 0 }, contended{ 0 }, grown{ 0 }, unfit{ 0 }, withoutSnapshot{ 0 }, taken{ 0 }, recaptured{ 0 };
		std::atomic<std::uint64_t> leafRecaptured{ 0 };
		std::atomic<std::uint32_t> peakQuads{ 0 };
	};
}
