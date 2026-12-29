#pragma once

#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Render/Revision/Epochs.h"

// Included by Internal.h after Impl.h, because it names the producer's key groups.

namespace SceneRenderer::Draws
{
	/** @brief A view set's shapes key group and its graph extension's id. */
	struct ViewSlot
	{
		ViewKind view;
		std::size_t keyGroup;
		const char* extensionId;
	};

	/** @brief In set order. Any thread, after InstallFeatures. */
	inline std::span<const ViewSlot> ViewSlots()
	{
		static const auto kSlots = [] {
			std::vector<ViewSlot> slots;
			for (std::uint32_t v = 0; v < Extensions::ViewSetCount(); ++v)
				slots.push_back({ Api::ViewSetAt(v), ImplProducer::kKeyViewFirst + v, Extensions::ViewEntryOf(Api::ViewSetAt(v)).shape.prefix.data() });
			return slots;
		}();
		return kSlots;
	}

	/** @brief a_kind must be registered. */
	inline const ViewSlot& ViewSlotOf(ViewKind a_kind) { return ViewSlots()[ViewIndex(a_kind)]; }

	/** @brief For reports. */
	inline std::string_view KeyGroupName(std::size_t a_group)
	{
		if (a_group >= ImplProducer::kKeyViewFirst && a_group < ImplProducer::kKeyGroups)
			return Extensions::ViewEntryOf(Api::ViewSetAt(a_group - ImplProducer::kKeyViewFirst)).shape.name;
		return a_group < ImplProducer::kKeyViewFirst ? ImplProducer::kKeyGroupNames[a_group] : "?";
	}
}
