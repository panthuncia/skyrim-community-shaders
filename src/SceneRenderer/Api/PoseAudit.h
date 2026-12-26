#pragma once

// The scene renderer's side of the pose watch (PoseWatch.h): how far the drawn actor records trail the bones. Implemented by
// SceneRenderer/Gpu/WriterPublish.cpp.

#include <cstdint>
#include <string>

namespace RE
{
	class TESObjectREFR;
}

namespace SceneRenderer::WriterPublish
{
	/** @brief How far an actor's newest record trails its skins' bones now. */
	struct RecordLag
	{
		std::uint32_t geometries = 0;  // skinned geometries in the record compared
		std::uint32_t bones = 0;       // their bones
		std::uint32_t differing = 0;   // bones whose palette translation moved since the record
		float maxDelta = 0.0f;         // the largest such move, in game units
		std::string worstBone;         // the bone it belongs to
		std::uint64_t seq = 0;         // the record's publish order
	};

	/**
	* @brief a_actor's newest record against its skins' palettes from their bones now. A bone written after the record was
	* published shows here. Main thread, with the actor's 3D stable (the capture, an update's end).
	*/
	RecordLag AuditRecordLag(const RE::TESObjectREFR& a_actor);
	/** @brief The last second's actor records that mix two poses, as a log line. Any thread. */
	std::string TakeMixedRecordLine();
}
