#pragma once

#include "Features/DrawcallLimitFix/Features/Particles/FollowedRecords.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/FrameValues.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace RE
{
	class BSGeometry;
	class NiParticleSystem;
}

namespace SceneRenderer::Api
{
	class InstallContext;
}

namespace DCLF::Features::Particles
{
	/**
	 * @brief The particle systems' state, so DCLF never reads a system's particle data after the update.
	 * A thunk after each update slot copies the state into the system's triple buffer, on whatever thread updates it. FrameValues' producer
	 * holds an immutable copy of the newest (Hold), which every render's upload expands for its camera (ExpandHeld), as the engine's expansion
	 * (AE 77463), into palette rows that Effect.hlsl pulls by vertex index. Neither side waits, and no engine reference is held (FollowedRecords).
	 */
	class ParticleSnapshots
	{
	public:
		/** @brief The systems drawn as quads. */
		static ParticleSnapshots& Get();
		static bool RegisterHolders();
		/** @brief The strip systems. Their snapshots are the rows their vertex stage pulls (CopyStrips). */
		static ParticleSnapshots& Strips();

		/** @brief Render thread, at install. */
		static void Install(Api::InstallContext& a_context);

		// Four corner rows per particle, relative to the model bound's centre with the colour in w, then the subtexture rect.
		static constexpr std::uint32_t kRowsPerParticle = 5;
		// The engine draws at most 0x800 particles a system (AE 107637) with a quad index list of as many quads (AE 77401).
		static constexpr std::uint32_t kMaxQuads = 0x800;
		static constexpr std::uint32_t kMinQuads = 8;
		// A quarter octave: powers of two leave large lists at up to three times their capacity.
		static constexpr std::uint32_t kOctaveSteps = 4;
		static constexpr Api::PaletteRowsContribution::BlockRule kBlockRule{ .rowsPerUnit = kRowsPerParticle, .minUnits = kMinQuads, .maxUnits = kMaxQuads, .pow2 = true, .octaveSteps = kOctaveSteps };
		/**
		 * @brief The engine builds two ribbons from a point's four vertices (AE 77464). Rows 0 to 3 hold the vertices' positions, with the packed
		 * colour, the texture's u, and each ribbon's packed normal in w. Row 4 holds the texture's v at each ribbon's first and second vertex, then
		 * (as uints) the strip's first point in the block and its count.
		 */
		static constexpr std::uint32_t kRowsPerStripPoint = 5;
		// Each point starts a quad in both ribbons, and 16-bit indices name 0x4000 quads.
		static constexpr std::uint32_t kMaxStripPoints = 0x2000;
		static constexpr Api::PaletteRowsContribution::BlockRule kStripBlockRule{ .rowsPerUnit = kRowsPerStripPoint, .minUnits = kMinQuads, .maxUnits = kMaxStripPoints, .pow2 = true, .octaveSteps = kOctaveSteps };
		struct Camera
		{
			float up[3]{}, right[3]{}, forward[3]{}, eye[3]{};
			bool valid = false;
		};
		class Record;
		/** @brief Producer only. */
		Record* Follow(const void* a_geometry);
		struct Expanded
		{
			float world[12]{};
			float bound[4]{};
			std::uint32_t particles = 0;
			bool worldSpace = false;  // its particles lie in world space: the snapshot's world does not carry them
			bool snapshot = false;    // false: no snapshot yet, so the block is all degenerate quads
		};
		/** @brief Zeroes the rows past the snapshot's points. One thread per record. */
		void CopyStrips(Record& a_record, std::uint32_t a_points, float* a_rows, Expanded& a_out);
		/**
		 * @brief A copy of the newest snapshot for ExpandHeld, the same one while the snapshot is unchanged, and its placement in a_out. Null, with
		 * a_out.snapshot false, before the first snapshot. One thread per record.
		 * @param a_blends a render may draw the placement between two snapshots' (PaletteRowsWrite::blends). A system in its own space then has its
		 * quads relative to the system, not to the bound's centre, which moves with the particles.
		 */
		std::shared_ptr<const void> Hold(Record& a_record, std::uint32_t a_quads, bool a_blends, Expanded& a_out);
		/**
		 * @brief Expands a copy into a_rows (a block of a_quads quads), back to front, and returns the quads it wrote: none without a valid camera.
		 * a_rows' quads from a_liveQuads on must be zero already. Any thread.
		 */
		std::uint32_t ExpandHeld(const void* a_held, const Camera& a_camera, std::uint32_t a_quads, std::uint32_t a_liveQuads, float* a_rows);
		/** @brief ExpandHeld for a system's state read now, for a menu scene, whose draws are made right after its update half. Main thread. */
		static void ExpandNow(const RE::NiParticleSystem& a_system, const Camera& a_camera, std::uint32_t a_quads, float* a_rows, Expanded& a_out);
		/** @brief A strip system's points read now, as CopyStrips hands them out, for a menu scene. Main thread. */
		static std::vector<float> StripsNow(const RE::NiParticleSystem& a_system);
		/** @brief Prunes records and frees what no writer can hold. Producer, after its items. */
		void EndRun();

		/** @brief A snapshot unchanged for this many runs counts as frozen in the report. */
		static constexpr std::uint32_t kFrozenRuns = 30;

		struct Counters
		{
			std::uint64_t captures = 0, contended = 0, aligned = 0, expansions = 0, expandedParticles = 0, withoutSnapshot = 0;
			std::uint64_t published = 0, pruned = 0, unchanged = 0, frozen = 0;
			std::uint64_t holds = 0, copies = 0;
			std::uint32_t followed = 0;
		};
		Counters Take();

		~ParticleSnapshots();

	private:
		ParticleSnapshots();
		template <std::size_t kSlot, bool kStrips>
		struct UpdateHook;

		/** @brief After the engine updated a_system. Any thread. */
		void Capture(const RE::NiParticleSystem& a_system);

		FollowedRecords<Record> records;

		std::atomic<std::uint64_t> captures{ 0 }, contended{ 0 }, aligned{ 0 }, expansions{ 0 }, expandedParticles{ 0 }, withoutSnapshot{ 0 };
		std::atomic<std::uint64_t> unchanged{ 0 }, frozen{ 0 };
		std::atomic<std::uint64_t> holds{ 0 }, copies{ 0 };
	};
}
