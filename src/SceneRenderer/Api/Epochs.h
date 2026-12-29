#pragma once

// Types for the frame schedule in Schedule/Frame.cpp.

#include "SceneRenderer/Api/ObjectContributors.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace SceneRenderer::Api
{
	enum class EpochShape : std::uint8_t
	{
		Main,
		Shadow,
		View,
	};

	enum class MainShape : std::uint32_t
	{
		Depth,
		Colour,
	};

	/**
	 * @brief An engine point an epoch is submitted at. Its owner's hook marks it active around its DCLF work, and submitting an epoch
	 * under another trigger is counted and logged once.
	 */
	struct TriggerDef
	{
		std::string_view id;     // "shadow-maps.after", "depth.committed", ...
		std::string_view owner;  // whose hook fires it, such as "Core" or "Features/Forward"
		std::string_view where;  // the engine point and the hook
	};

	/** @brief A schedule trigger's row in FrameSchedule::triggers. */
	struct TriggerId
	{
		std::uint32_t index = ~0u;
		explicit operator bool() const { return index != ~0u; }
		bool operator==(const TriggerId&) const = default;
	};

	/** @brief An epoch and its pass keys in order. Its index in FrameSchedule::epochs is its index in the scene revisions. */
	struct EpochDef
	{
		std::string_view id;        // "main.depth", ...
		std::string_view label;     // name in reports
		std::string_view trigger;   // TriggerDef id
		std::uint32_t segment = 0;  // RenderGraphRuntime::Segment value
		EpochShape shape = EpochShape::Main;
		// Main uses MainShape, Shadow uses 0. View uses viewSet instead.
		std::uint32_t shapeIndex = 0;
		// View only: the view set's shape name (ViewShape::name), resolved to its set at install.
		std::string_view viewSet;
		std::string_view sharesWith;  // the epoch whose shape this one records against, or empty for its own
		bool claims = false;   // the frame's claims need this epoch's recordings
		bool revision = true;  // each submission carries the scene revision's recording
		// An earlier Main epoch that runs this epoch's passes, listed there as "<id>/<key>", such as the reflection's faces in the depth
		// epoch. A hosted epoch has no segment, recording or submission of its own.
		std::string_view hostedBy;
		std::span<const std::string_view> passes;
	};
	inline constexpr char kHostedKey = '/';

	/** @brief frameOrder names every epoch once, except the hosted ones. The host's async ticket loop runs the same order. */
	struct FrameSchedule
	{
		std::span<const TriggerDef> triggers;
		std::span<const EpochDef> epochs;
		std::span<const std::string_view> frameOrder;
	};
}
