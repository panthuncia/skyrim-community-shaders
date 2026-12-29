#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneView.h"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace DCLF::Diagnostics
{
	/** @brief A slice for the game half to capture. It drops the held geometries. */
	struct MirrorProbeRequest
	{
		std::vector<RE::NiPointer<RE::BSGeometry>> geometries;
	};

	/** @brief A slice captured live, with each record's owning reference form ID, 0 above any reference's root. */
	struct MirrorProbe
	{
		SceneCapture::Records records;
		ankerl::unordered_dense::map<const void*, std::uint32_t> owners;
		// Sorted. The engine hides and shows these nodes around views within a frame, so their hidden bit is not compared.
		std::vector<const void*> frameLocalHidden;
		std::size_t left = 0;  // the slice's geometries the time budget left out
	};

	/** @brief The coordinator's, but for what passes to and from the game half. */
	struct MirrorParityState
	{
		// The next slice's position and the frame it was asked in, then what events named: in this pass, and since the last check.
		std::size_t probeCursor = 0;
		std::uint32_t probeFrame = ~0u;
		std::unique_ptr<MirrorProbe> batchProbe, probe;
		SceneMirror::KeySet passKeys, eventKeys;
		SceneMirror::FieldMap eventFields;
		// To the game half, one slice at a time, and back.
		RenderGraph::Frame::EventQueue<std::shared_ptr<MirrorProbeRequest>, 16> probeRequests;
		::RenderGraph::Frame::LatestSlot<MirrorProbe, ::RenderGraph::Frame::WholeValue> probePosted;
		std::atomic<bool> probeAsked{ false };
		struct Pending
		{
			std::uint8_t type = 0;
			std::uint32_t fields = 0;
			std::string what;
			std::uint32_t flagBits = 0;  // for a node, the flag bits that differ
			std::uint32_t owner = 0;     // MirrorProbe::owners
		};
		ankerl::unordered_dense::map<std::uintptr_t, Pending> pending;  // by SceneMirror::Key
		// Objects an event named since their last capture. A field differing on one of them has a hook.
		SceneMirror::KeySet named;
		struct Tally
		{
			std::uint64_t probes = 0, checked = 0, absent = 0;
			std::array<std::array<std::uint64_t, SceneMirror::kMaxFields>, SceneMirror::kTypes> evented{}, late{}, missed{};
			std::string firstAbsent, firstMissed, firstEvented;
			// Per type and field, the first missed object. Per node flag bit, how often it differed.
			std::array<std::array<std::string, SceneMirror::kMaxFields>, SceneMirror::kTypes> firstMissedBy;
			std::array<std::uint64_t, 32> flagBitsMissed{}, flagBitsEvented{};
		} tally;
	};

	struct SceneState
	{
		MirrorParityState mirror;
	};

	SceneState& SceneDiagnostics();
}
