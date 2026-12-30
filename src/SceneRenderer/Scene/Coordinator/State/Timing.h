#pragma once

#include "SceneRenderer/Extensions/ObjectContributors.h"

namespace SceneRenderer
{
	enum class BuildPart : std::uint32_t
	{
		Walk,            // the setup before the loop
		PassLookup,      // the loop's order
		ClassifyStatic,  // type, skin, property, material alpha, DeriveLightingDescriptors
		ClassifyFrame,   // the parent chain and the fade
		Resolve,         // GpuResources::Resolve for the vertex and index buffers
		Dedup,           // the geometry, pipeline and material map probes that miss
		PipelineEval,    // a new pipeline's technique row and constants
		MaterialEval,    // a new material's port
		Record,          // the record's writes, and the joins' bookkeeping
		CapturePatch,    // the joins' room index and tree wind
		ApplyPatch,      // ApplyAccumulatePatch
		DedupHit,        // the map probes that hit
		LoopTail,        // a rejected object's path, and the iteration itself
		Skinning,        // palette rows counted
		Count
	};

	inline constexpr std::array<const char*, static_cast<std::size_t>(BuildPart::Count)> kBuildPartNames{
		"walk", "pass-lookup", "classify-static", "classify-frame",
		"resolve", "dedup", "pipeline-eval", "material-eval", "record", "capture-patch", "apply-patch",
		"dedup-hit", "loop-tail", "skinning"
	};

	/** @brief Each is a Tracy zone and a Stats::scenePartMs sum. */
	enum class ScenePart : std::uint32_t
	{
		CategoryNodes,  // with the attach queue's drain
		AttachDetach,
		Validate,
		StructuralEvents,  // the fade, property, node and switch queues' drains
		Prologue,          // used sets, change log trim, LOD fade settings, GpuResources::BeginFrame
		SweepSlots,        // and UpdateSlotReferences
		Schedule,          // BeginWalk and the order
		SwitchEvents,
		Evaluate,      // the first round
		GeometryScan,  // FinishDeltaWalk's slot touches and stale-slot scan
		LaterRounds,   // for stale and refreshed geometry slots
		ShadowSets,
		ObjectSweep,  // a full walk only
		EntryCandidates,
		FaceWalk,    // ComponentsWalkEnded
		Shading,     // NameShadingEvents
		Placements,  // PublishPlacementPlan
		Joins,       // BindObjects, new pipelines' blocks, bindings, lookups
		Commit,
		Publish,
		// Nested in the parts above: the halves of each fan-out.
		EvaluateFanout,
		EvaluateMerge,
		JoinsFanout,
		JoinsMerge,
		SubtreesFanout,
		SubtreesMerge,
		Count
	};

	inline constexpr std::array<const char*, static_cast<std::size_t>(ScenePart::Count)> kScenePartNames{
		"category nodes", "attach/detach", "validate", "structural events", "prologue", "sweep slots",
		"schedule", "switch events", "evaluate", "geometry scan", "later rounds", "shadow sets",
		"object sweep", "entry candidates", "face walk", "shading", "placement plan", "joins", "commit", "publish",
		"evaluate (fan-out)", "evaluate merge", "joins (fan-out)", "joins merge", "subtrees (fan-out)", "subtrees merge"
	};

	/** @brief Left out of the parts' sum. */
	inline constexpr bool ScenePartNested(std::size_t a_part)
	{
		return a_part >= static_cast<std::size_t>(ScenePart::EvaluateFanout);
	}

	enum class EvaluateKind : std::uint32_t
	{
		Light,          // the light path kept or moved it
		LightMissed,    // the light path fell through to the full write
		Owned,          // an actor's, with a record
		OwnedNoRecord,  // an actor's without one (hidden, fading, ...)
		EntryClass,     // an entry class's, such as a face shape
		PerFrame,       // any other per-frame entry
		Event,          // scheduled by an event, a pending evaluation or a full walk
		Count
	};

	inline constexpr std::array<const char*, static_cast<std::size_t>(EvaluateKind::Count)> kEvaluateKindNames{
		"light path", "light path missed", "actor", "actor without a record", "face", "other per-frame", "event"
	};
}
