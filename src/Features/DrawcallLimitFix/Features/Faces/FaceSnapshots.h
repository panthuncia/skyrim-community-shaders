#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace RE
{
	class NiRefObject;
	class NiNode;
	class BSGeometry;
}

namespace DCLF::Features::Faces
{
	/**
	 * @brief Dynamic shapes' positions: an NPC's face shapes, copied out by hooks in the engine's own face morph job, and the dynamic
	 * shapes under any other node, such as RaceMenu's face overlays.
	 *
	 * This way no draw or upload reads a shape's dynamic data. One hook runs after each head's whole morph job
	 * (AE 1.6.1170 0x1404334e0), so it also copies what other plugins' hooks on the morph call wrote. Another runs after the stage join
	 * (0x1406d36fd), for the shapes no morph job writes. The first snapshot is the scene walk's, when it adds the shapes: the morph
	 * stage does not run while a load's hold pauses the game, and never queues some heads.
	 *
	 * A record holds the dynamic shapes directly under one node (its head). No morph job runs for a node that is not a face node, and
	 * nothing says when its shapes' positions are written: they can share a head's data, which the morph job writes. So the stage join
	 * compares them with their last snapshot and takes a new one when they differ.
	 *
	 * Each head is triple-buffered, so neither side waits and all shapes of a head come from the same morph run.
	 * A retired record is freed only after a later morph stage completes, because no job outlives a stage join.
	 */
	class FaceSnapshots
	{
	public:
		static FaceSnapshots& Get();

		/** @brief Start-up: the face records' rows in the holder table (Snapshot/Holders.h). */
		static bool RegisterHolders();

		/** @brief Main thread only. */
		void Install();
		/** @brief Both hooks or neither. The stage join hook is what frees retired snapshots' engine references. */
		static void Preflight();

		/**
		 * @brief Takes a head's positions again after another plugin rewrote those of a_shape and reported it. Needed for
		 * a write made outside the head's morph job: the job's own hook copies what is written inside it. Any thread.
		 */
		void Retake(const RE::BSGeometry& a_shape);

		/** @brief float4 per vertex. */
		struct ShapeView
		{
			// Without positions: whether the next capture will publish them, or none can (no head, no dynamic shape, no data in the shape
			// yet). A capture that finds data in such a shape has the head's shapes written again.
			bool waiting = false;
			const float* positions = nullptr;
			std::uint32_t vertexCount = 0;
			std::uint64_t generation = 0;  // unique across all heads
			// Pins the whole head update. The writer never reuses a backing that a view still owns.
			std::shared_ptr<const std::vector<float>> owner;
		};
		// The scene walk functions below run on one thread at a time.

		/** @brief Lists heads with a fresh snapshot and heads whose shapes changed, so callers need not visit every head each frame. */
		void BeginWalk(std::vector<const RE::NiNode*>& a_published, std::vector<const RE::NiNode*>& a_stale);
		struct ShapeInput
		{
			RE::BSGeometry* shape = nullptr;  // of a dynamic type (DynamicGeometryType). The caller holds a reference
			std::uint32_t vertexCount = 0;    // 0: the shape's data tells
		};
		/**
		 * @brief Registers the head or rebuilds its record, and returns the shape's positions. Empty while the head has no snapshot.
		 * The head is not drawn then. a_shapes is called only on the head's first shape this walk.
		 */
		ShapeView Shape(const RE::BSGeometry* a_shape, RE::NiNode* a_head, const std::function<void(std::vector<ShapeInput>&)>& a_shapes);
		/** @brief Hands over freed records' engine references. Release them where a last release is safe, never on the scene work. */
		void TakeReleased(std::vector<RE::NiRefObject*>& a_out);
		/** @brief Like Shape but registers nothing. */
		ShapeView View(const RE::BSGeometry* a_shape, const RE::NiNode* a_head);
		/** @brief Call when the head's last face shape leaves the scene. */
		void Release(const RE::NiNode* a_head);
		~FaceSnapshots();

	private:
		FaceSnapshots();
		struct Impl;
		std::unique_ptr<Impl> impl;
		struct MorphHook;
		struct StageJoinHook;
	};
}
