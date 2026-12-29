#pragma once

// The second vertex stream: per-frame float4 positions for objects whose engine draws read BSDynamicTriShape::dynamicData.
// Core's draws have a single second-stream slot, so only one stream exists. Objects of its entry class wait until they have a row.

#include "SceneRenderer/Api/ObjectContributors.h"
#include "SceneRenderer/Api/SceneResources.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace SceneRenderer::Api
{
	class VertexStreamSelect;
	class VertexStreamUpload;

	struct VertexStreamRow
	{
		static constexpr std::uint32_t kNoObject = ~0u;
		static constexpr std::uint32_t kNoFirst = ~0u;
		std::uint32_t object = kNoObject;  // kNoObject marks a free row
		std::uint32_t first = kNoFirst;
		std::uint32_t count = 0;
		std::uint64_t generation = 0;     // a new value triggers an upload
		const float* vertices = nullptr;  // float4 per vertex, valid while owner is held
		std::shared_ptr<const std::vector<float>> owner;
		const void* source = nullptr;  // the entry's BSGeometry, a key for the row's release
	};

	/**
	 * @brief The vertex stream. Without the resources' state the scene's tables are retried next frame.
	 *
	 * - select: render thread, once after setup. Picks the versioned buffer holding the rows.
	 * - upload: render thread, first in each commit. Returns how many rows it sent.
	 */
	struct VertexStreamContribution
	{
		std::string_view name;
		EntryClass entryClass = EntryClass::Count;
		SceneResourcesId resources;
		void (*select)(VertexStreamSelect& a_select) = nullptr;
		std::uint32_t (*upload)(const VertexStreamUpload& a_upload) = nullptr;
	};
}
