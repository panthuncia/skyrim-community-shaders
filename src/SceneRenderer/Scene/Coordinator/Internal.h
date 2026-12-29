#pragma once

// Shared by this folder's files only. Runs on the scene lane and the pass's pool workers.

// Later headers use names from earlier ones, so the order is kept by hand.
// clang-format off
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/Capture/SceneTracker.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Extensions/EngineEvents.h"
#include "SceneRenderer/Gpu/GpuResources.h"
#include "SceneRenderer/Gpu/Pipelines/EngineStates.h"
#include "SceneRenderer/Handoff/EntryOwnership.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Scene/Coordinator/Coordinator.h"
#include "SceneRenderer/Scene/EntrySpace.h"
#include "SceneRenderer/Scene/Model/MapHide.h"
#include "SceneRenderer/Settings/Switches.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "SceneRenderer/Shading/MaterialSources.h"
#include "SceneRenderer/Shading/MaterialWrites.h"
#include "SceneRenderer/Shading/VertexInput.h"
#include "SceneRenderer/Observe/ReleaseGuard.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/Observation.h"
#include "SceneRenderer/Observe/Policy.h"
#include "SceneRenderer/Observe/SceneEvents.h"
#include "Utils/Zones.h"
#include "RenderGraph/Async/EventQueue.h"
#include "Snapshot/CopyGroup.h"
#include "State.h"
#include "Utils/Hash.h"
#include <bit>
#include <cassert>
#include <chrono>
#include <exception>
#include <optional>
#include <xbyak/xbyak.h>
// clang-format on

namespace SceneRenderer
{
	namespace Scene
	{
		using Engine::kMaxParentDepth;
		constexpr std::size_t kValidationSlice = 256;
		constexpr std::uint32_t kIndexFormatR16 = 57;
		// The property records hold this view too.
		constexpr std::size_t kDiffuseTextureField = offsetof(RE::BSLightingShaderMaterialBase, diffuseTexture);

		template <class T>
		void SortUnique(std::vector<T>& a_values)
		{
			std::sort(a_values.begin(), a_values.end());
			a_values.erase(std::unique(a_values.begin(), a_values.end()), a_values.end());
		}

		/** @brief Runs a_function on each slot set in a_used but not in a_seen, which becomes a_used. */
		template <class F>
		void ForEachAddedBit(std::vector<std::uint64_t>& a_seen, const std::vector<std::uint64_t>& a_used, F&& a_function)
		{
			a_seen.resize(a_used.size(), 0);
			for (std::size_t word = 0; word < a_used.size(); ++word) {
				for (std::uint64_t added = a_used[word] & ~a_seen[word]; added; added &= added - 1)
					a_function(static_cast<std::uint32_t>(word * 64 + std::countr_zero(added)));
				a_seen[word] = a_used[word];
			}
		}

		/** @brief Drops up to two entries of a_map that a_expired names, going on from a_at, so the clean-up is spread over the calls. */
		template <class Map, class Expired>
		void SweepExpired(Map& a_map, std::size_t& a_at, Expired&& a_expired)
		{
			for (std::uint32_t i = 0; i < 2 && !a_map.empty(); ++i) {
				a_at = (a_at + 1) % a_map.size();
				if (const auto swept = a_map.begin() + static_cast<std::ptrdiff_t>(a_at); a_expired(swept->second))
					a_map.erase(swept);
			}
		}

		inline ObjectRecord FreeObjectRecord()
		{
			ObjectRecord record{};
			record.flags = kObjectFree | kObjectNoBindings | kObjectNoShadow;
			return record;
		}

		inline constexpr auto kGrowColumn = [](auto& a_column, auto&&... a_initial) { a_column.emplace_back(a_initial...); };

		/** @brief Bitwise, all that EvaluateTechnique reads except fog, which a row keeps from its making. */
		inline bool SameTechniqueWitness(const TechniqueInputs& a_a, const TechniqueInputs& a_b)
		{
			auto same = [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
			return same(a_a.highDetailRange, a_b.highDetailRange) && a_a.shadowMask == a_b.shadowMask && a_a.shadowMaskFilter == a_b.shadowMaskFilter &&
			       a_a.shadowMaskSized == a_b.shadowMaskSized && same(a_a.shadowMaskInverseSize, a_b.shadowMaskInverseSize) && same(a_a.colourClamp, a_b.colourClamp);
		}

		inline bool SameTechniqueFloats(const TechniqueConstants& a_a, const TechniqueConstants& a_b) { return a_a.vs.SameBits(a_b.vs) && a_a.ps.SameBits(a_b.ps); }
		inline bool SameTechniqueBindings(const TechniqueConstants& a_a, const TechniqueConstants& a_b)
		{
			return a_a.filterModes == a_b.filterModes && a_a.shadowMask == a_b.shadowMask && a_a.shadowMaskTexture == a_b.shadowMaskTexture;
		}

		// The columns the accumulate patch can change.
		struct AccumulateSnapshot
		{
			std::uint32_t flags, featureBits, material, pipeline, drawPipeline, extras;
			ObjectAncestorValue ancestorValue;
			float fade;
			std::uint8_t resident;

			AccumulateSnapshot(const Coordinator::Tables& a_tables, std::uint32_t a_slot) :
				flags(a_tables.objects[a_slot].flags), featureBits(a_tables.featureBits[a_slot]), material(a_tables.objects[a_slot].materialIndex),
				pipeline(a_tables.objects[a_slot].pipelineIndex), drawPipeline(a_tables.draws[a_slot].pipelineIndex),
				extras(a_tables.extraOffset[a_slot]), ancestorValue(a_tables.ancestorValue[a_slot]), fade(a_tables.fadeDistance[a_slot]),
				resident(a_tables.residentSlot[a_slot])
			{}

			void NoteWrite(Coordinator::Tables& a_tables, std::uint32_t a_slot) const
			{
				auto differs = [](const auto& a, const auto& b) { return std::memcmp(&a, &b, sizeof(a)) != 0; };
				const auto& object = a_tables.objects[a_slot];
				std::uint32_t causes = 0;
				if (flags != object.flags || featureBits != a_tables.featureBits[a_slot] || material != object.materialIndex || pipeline != object.pipelineIndex ||
					drawPipeline != a_tables.draws[a_slot].pipelineIndex || differs(fade, a_tables.fadeDistance[a_slot]))
					causes |= kChangeBindings;
				if (differs(ancestorValue, a_tables.ancestorValue[a_slot]))
					causes |= kChangeAncestorValue;
				if (extras != a_tables.extraOffset[a_slot])
					causes |= kChangeExtras;
				if (resident != a_tables.residentSlot[a_slot])
					causes |= kChangeMembership;
				a_tables.NoteChange(a_slot, causes);
			}
		};
	}

	using namespace Scene;

	/** @brief A pass's events. Its tracker events hold attached subtrees, so it is released whole through the retire queue. */
	struct Scene::Coordinator::EventBatch
	{
		SceneTracker::Event* head = nullptr;  // and the game half's mirror-only captures
		SceneTracker::Event* tail = nullptr;
		std::vector<const void*> properties;
		std::vector<RE::NiPointer<RE::NiAVObject>> nodes;
		std::array<std::vector<const void*>, Extensions::kEngineChannelSlots> channelKeys;
		std::uint64_t oldestNs = 0;
		std::uint32_t oldestFrame = 0;
		std::uint64_t heldDetachRounds = 0;  // before the drains
		std::uint64_t floor = 0;             // SceneCapture::SequenceFloor before the drains: every older event is in this batch or an earlier one

		EventBatch() = default;
		EventBatch(const EventBatch&) = delete;
		EventBatch& operator=(const EventBatch&) = delete;
		~EventBatch()
		{
			SceneTracker::FreeEvents(head);
		}

		void Append(SceneTracker::Event* a_events)
		{
			if (!a_events)
				return;
			(tail ? tail->next : head) = a_events;
			for (tail = a_events; tail->next;)
				tail = tail->next;
		}
	};

	/** @brief Hands the batch to the engine lane when the pass unwinds, since the engine's destructors must never run on the pump. */
	struct Scene::Coordinator::BatchUnwindGuard
	{
		explicit BatchUnwindGuard(std::shared_ptr<EventBatch>& a_batch) :
			batch(a_batch) {}
		~BatchUnwindGuard()
		{
			if (batch && std::uncaught_exceptions() > exceptions)
				EngineReleases::PushOwner(std::move(batch));
		}
		BatchUnwindGuard(const BatchUnwindGuard&) = delete;
		BatchUnwindGuard& operator=(const BatchUnwindGuard&) = delete;

	private:
		std::shared_ptr<EventBatch>& batch;
		int exceptions = std::uncaught_exceptions();
	};

	struct ScenePartScope
	{
		double& sum;
		double& frame;
		std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

		ScenePartScope(double& a_sum, double& a_frame) :
			sum(a_sum), frame(a_frame) {}
		~ScenePartScope()
		{
			const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			sum += elapsed;
			frame += elapsed;
		}
		ScenePartScope(const ScenePartScope&) = delete;
		ScenePartScope& operator=(const ScenePartScope&) = delete;
	};

	/**
	 * @brief The pass's snapshot of toggles and classify inputs, on whichever thread evaluates. A pool worker also takes the frame globals
	 * and scene work flags, which are per thread. An engine read there without a lease is counted.
	 */
	struct Scene::Coordinator::ShardScope
	{
		ShardScope(const Coordinator& a_store, bool a_worker, MirrorReadStats* a_mirror = nullptr) :
			toggles(&a_store.passSnapshot.toggles),
			inputs(&a_store.passSnapshot.inputs),
			worker(a_worker),
			sink(std::exchange(mirrorReadSink, a_mirror ? a_mirror : mirrorReadSink))
		{
			if (!worker)
				return;
			globalsScope.emplace(a_store.passGlobals);
			marked = std::exchange(sceneWorkThread, true);
			engineMarked = std::exchange(Snapshot::CopyGroup::sceneWork, true);
		}
		~ShardScope()
		{
			if (worker) {
				Snapshot::CopyGroup::sceneWork = engineMarked;
				sceneWorkThread = marked;
			}
			mirrorReadSink = sink;
		}
		ShardScope(const ShardScope&) = delete;
		ShardScope& operator=(const ShardScope&) = delete;

	private:
		ToggleSnapshotScope toggles;
		Extensions::ClassifyInputsScope inputs;
		std::optional<FrameGlobals::Scope> globalsScope;
		bool worker = false;
		bool marked = false;
		bool engineMarked = false;
		MirrorReadStats* sink = nullptr;
	};

// For the rest of the enclosing block. One per block.
#define DCLF_SCENE_PART(a_part, a_zone)                                                           \
	DCLF_ZONE(a_zone);                                                                            \
	ScenePartScope scenePartScope(stats.scenePartMs[static_cast<std::size_t>(ScenePart::a_part)], \
		stats.scenePartFrameMs[static_cast<std::size_t>(ScenePart::a_part)])

	/** @brief Attributes the time since the last call to a BuildPart. Without CS_DCLF_PROFILE=1 it makes no clock calls. */
	struct PartTimer
	{
		std::array<double, static_cast<std::size_t>(BuildPart::Count)>* parts = nullptr;
		std::array<double, static_cast<std::size_t>(BuildPart::Count)>* phaseParts = nullptr;
		std::chrono::steady_clock::time_point last;

		explicit PartTimer(std::array<double, static_cast<std::size_t>(BuildPart::Count)>& a_parts,
			std::array<double, static_cast<std::size_t>(BuildPart::Count)>* a_phaseParts = nullptr)
		{
			if (DCLF::Diagnostics::Observe().profile) {
				parts = &a_parts;
				phaseParts = a_phaseParts;
				last = std::chrono::steady_clock::now();
			}
		}

		void Add(BuildPart a_part)
		{
			if (!parts)
				return;
			const auto now = std::chrono::steady_clock::now();
			const double elapsed = std::chrono::duration<double, std::milli>(now - last).count();
			(*parts)[static_cast<std::size_t>(a_part)] += elapsed;
			if (phaseParts)
				(*phaseParts)[static_cast<std::size_t>(a_part)] += elapsed;
			last = now;
		}
	};
}
