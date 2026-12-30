// The coordinator component for dynamic shapes. It gives each a region of the positions buffer, and on each new snapshot of a parent updates
// the shapes' vertex streams in place instead of rewriting them. A parent is called a head here, since it nearly always is one.

#include "Features/DrawcallLimitFix/Features/Faces/FaceSnapshots.h"
#include "Features/DrawcallLimitFix/Features/Faces/Faces.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Scene/Model/SceneMirror.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"

#include <ORGModuleServices/Buffers/RangeAllocator.h>
#include <ankerl/unordered_dense.h>

#include <memory>
#include <utility>
#include <vector>

namespace DCLF::Features::Faces
{
	namespace
	{
		constexpr std::uint32_t kNoFaceRegion = Api::VertexStreamRow::kNoFirst;

		struct FaceShapes
		{
			struct FaceRegion
			{
				std::uint32_t first = 0, count = 0;
			};
			ankerl::unordered_dense::map<const RE::BSGeometry*, FaceRegion> faceRegions;
			org::buffers::FreeRuns faceRegionFree;
			std::uint32_t faceRegionTop = 0;
			ankerl::unordered_dense::map<const RE::NiNode*, std::vector<RE::BSGeometry*>> faceHeads;
			std::vector<const RE::NiNode*> facePublished, faceStale;
			ankerl::unordered_dense::map<const RE::BSGeometry*, const RE::NiNode*> listedHeads;  // each is in its head's list in faceHeads
		};

		std::uint32_t StreamRowOf(const SceneTables& a_tables, std::uint32_t a_slot)
		{
			return a_slot < a_tables.streamRow.size() ? a_tables.streamRow[a_slot] : kNoStreamRow;
		}

		std::shared_ptr<void> Make() { return std::make_shared<FaceShapes>(); }

		// Walk thread only.
		std::uint32_t FaceRegionOf(const Api::CoordinatorComponentContext& a_context, FaceShapes& a_state, const RE::BSGeometry* a_geometry, std::uint32_t a_vertexCount)
		{
			auto& region = a_state.faceRegions[a_geometry];
			if (region.count != a_vertexCount) {
				// Retire rather than free, since an installed publication's streams may still name it.
				if (region.count)
					a_context.RetireRange(region.first, region.count);
				region = { org::buffers::AllocateRange(a_state.faceRegionFree, a_state.faceRegionTop, a_vertexCount), a_vertexCount };
			}
			return region.first;
		}

		void UnlistFaceShape(FaceShapes& a_state, const RE::BSGeometry* a_geometry)
		{
			const auto listed = a_state.listedHeads.find(a_geometry);
			if (listed == a_state.listedHeads.end())
				return;
			const auto* head = listed->second;
			a_state.listedHeads.erase(listed);
			const auto it = a_state.faceHeads.find(head);
			std::erase(it->second, a_geometry);
			if (!it->second.empty()) {
				// Rewriting the siblings rebuilds the head's record without this shape.
				a_state.faceStale.push_back(head);
				return;
			}
			a_state.faceHeads.erase(it);
			FaceSnapshots::Get().Release(head);
		}

		// Shapes that are waiting, mismatched or under a stale head are rewritten instead.
		void ApplyFacePublications(const Api::CoordinatorComponentContext& a_context, FaceShapes& a_state)
		{
			auto& tables = a_context.tables;
			for (const auto* head : a_state.faceStale) {
				const auto it = a_state.faceHeads.find(head);
				if (it == a_state.faceHeads.end())
					continue;
				for (auto* geometry : it->second)
					a_context.ScheduleWrite(geometry);
			}
			a_state.faceStale.clear();
			auto& snapshots = FaceSnapshots::Get();
			for (const auto* head : a_state.facePublished) {
				const auto it = a_state.faceHeads.find(head);
				if (it == a_state.faceHeads.end())
					continue;
				for (auto* geometry : it->second) {
					const auto entry = a_context.TrackedWriteOf(geometry);
					if (!entry.tracked)
						continue;
					const std::uint32_t index = StreamRowOf(tables, entry.slot);
					if (index == kNoStreamRow) {
						if (entry.streamWaiting)
							a_context.ScheduleWrite(geometry);
						continue;
					}
					auto& stream = tables.streamRows[index];
					auto view = snapshots.View(geometry, head);
					if (!view.positions || view.vertexCount != stream.count) {
						a_context.ScheduleWrite(geometry);
						continue;
					}
					stream.vertices = view.positions;
					stream.generation = view.generation;
					stream.owner = std::move(view.owner);
					++tables.streamStamp;
				}
			}
			a_state.facePublished.clear();
		}

		// Freed records' engine references are released on the main thread, through the retirement chain.
		void WalkBegun(const Api::CoordinatorComponentContext& a_context)
		{
			auto& state = a_context.State<FaceShapes>();
			FaceSnapshots::Get().BeginWalk(state.facePublished, state.faceStale);
			std::vector<RE::NiRefObject*> released;
			FaceSnapshots::Get().TakeReleased(released);
			for (auto* object : released) {
				RE::NiPointer<RE::NiRefObject> reference(object);
				object->DecRefCount();  // the count TakeReleased handed over
				a_context.HandBack(std::move(reference));
			}
		}

		// After a reset, a load or a live toggle, kept streams cannot be trusted.
		void Scheduling(const Api::CoordinatorComponentContext& a_context, Api::WalkScheduling& a_scheduling)
		{
			auto& state = a_context.State<FaceShapes>();
			if (a_scheduling.full) {
				state.facePublished.clear();
				state.faceStale.clear();
				return;
			}
			ApplyFacePublications(a_context, state);
		}

		void WalkEnded(const Api::CoordinatorComponentContext& a_context)
		{
			auto& state = a_context.State<FaceShapes>();
			auto& tables = a_context.tables;
			for (const auto& [source, first] : tables.streamRowsReleased) {
				const auto* geometry = static_cast<const RE::BSGeometry*>(source);
				const auto it = state.faceRegions.find(geometry);
				if (it == state.faceRegions.end() || it->second.first != first)
					continue;
				if (const auto entry = a_context.TrackedWriteOf(geometry); entry.tracked)
					if (const std::uint32_t row = StreamRowOf(tables, entry.slot); row != kNoStreamRow && tables.streamRows[row].first == first)
						continue;
				a_context.RetireRange(it->second.first, it->second.count);
				state.faceRegions.erase(it);
			}
			tables.streamRowsReleased.clear();
		}

		void Reset(const Api::CoordinatorComponentContext& a_context)
		{
			auto& state = a_context.State<FaceShapes>();
			state.faceRegions.clear();
			state.faceRegionFree.clear();
			state.faceRegionTop = 0;
			a_context.tables.streamRowsReleased.clear();
		}

		void Forgot(const Api::CoordinatorComponentContext& a_context, const void* a_entry)
		{
			UnlistFaceShape(a_context.State<FaceShapes>(), static_cast<const RE::BSGeometry*>(a_entry));
		}

		void Recycled(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_first, std::uint32_t a_count)
		{
			auto& state = a_context.State<FaceShapes>();
			org::buffers::ReturnRange(state.faceRegionFree, state.faceRegionTop, a_first, a_count);
		}

		void Listed(const Api::CoordinatorComponentContext& a_context, const Api::EntryWrite& a_write)
		{
			const RE::NiNode* head = a_write.source;
			auto& state = a_context.State<FaceShapes>();
			// It may have been detached and attached again in one batch, also under another head.
			if (const auto it = state.listedHeads.find(&a_write.geometry); it != state.listedHeads.end()) {
				if (it->second == head)
					return;
				UnlistFaceShape(state, &a_write.geometry);
			}
			if (!head)
				return;
			state.faceHeads[head].push_back(&a_write.geometry);
			state.listedHeads.emplace(&a_write.geometry, head);
		}

		Api::CoordinatorComponent::Resolution Resolve(const Api::CoordinatorComponentContext& a_context, Api::EntryWrite& a_write)
		{
			using Resolution = Api::CoordinatorComponent::Resolution;
			FaceSnapshots::ShapeView face{};
			if (auto* head = a_write.source) {
				const auto& mirror = a_context.Mirror();
				face = FaceSnapshots::Get().Shape(&a_write.geometry, head, [&](std::vector<FaceSnapshots::ShapeInput>& a_out) {
					const auto* record = mirror.Node(head);
					if (!record)
						return;
					for (const void* child : record->children) {
						const auto* g = child ? mirror.Geometry(child) : nullptr;
						if (!g || !DynamicGeometryType(g->type))
							continue;
						auto* geometry = a_context.TrackedGeometry(child);
						if (!geometry)
							continue;
						a_out.push_back({ geometry, g->vertexCount });
					}
				});
			}
			a_write.region = face.positions ? FaceRegionOf(a_context, a_context.State<FaceShapes>(), &a_write.geometry, face.vertexCount) : kNoFaceRegion;
			a_write.positions = face.positions;
			a_write.vertexCount = face.vertexCount;
			a_write.generation = face.generation;
			a_write.owner = std::move(face.owner);
			if (face.positions)
				return Resolution::Ready;
			return face.waiting ? Resolution::Waiting : Resolution::Refused;
		}

		void Streamed(const Api::CoordinatorComponentContext& a_context, std::uint32_t a_slot, Api::EntryWrite& a_write)
		{
			a_context.tables.SetStreamRow(a_slot, { .object = a_slot,
													  .first = a_write.region,
													  .count = a_write.vertexCount,
													  .generation = a_write.generation,
													  .vertices = a_write.positions,
													  .owner = a_write.owner,
													  .source = &a_write.geometry });
		}
	}

	void RegisterShapes(Api::InstallContext& a_context)
	{
		a_context.RegisterCoordinatorComponent({ .name = "faces",
			.make = &Make,
			.walk = { .begun = &WalkBegun, .scheduling = &Scheduling, .ended = &WalkEnded },
			.retirement = { .reset = &Reset, .forgot = &Forgot, .recycled = &Recycled },
			.entryClass = { .follows = Api::EntryClass::DynamicShape, .takes = true, .listed = &Listed, .resolve = &Resolve, .streamed = &Streamed } });
	}
}
