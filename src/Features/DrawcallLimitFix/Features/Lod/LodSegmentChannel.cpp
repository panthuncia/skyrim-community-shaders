// The segment events' channel and component. The component copies each named shape's drawn ranges from the mirror
// into Core's kept ranges, which the walk reads as one geometry slot per range.

#include "Features/DrawcallLimitFix/Features/Lod/LodSegmentEvents.h"
#include "Features/DrawcallLimitFix/Features/Lod/LodSegments.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/CoordinatorComponents.h"
#include "SceneRenderer/Observe/Hooks.h"
#include "SceneRenderer/Observe/ReportEvents.h"
#include "SceneRenderer/Scene/Model/SceneMirror.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace DCLF::Features::Lod
{
	namespace
	{
		/** @brief Scene lane. Counters since the last report. */
		struct SegmentState
		{
			std::uint64_t events = 0, changed = 0;
		};

		Api::EngineChannelId segmentChannel;

		std::shared_ptr<void> MakeState() { return std::make_shared<SegmentState>(); }

		void ApplySegmentEvents(const Api::CoordinatorComponentContext& a_context, Api::EngineChannelId a_channel, std::span<const void* const> a_keys)
		{
			if (a_channel != segmentChannel)
				return;
			auto& stats = a_context.State<SegmentState>();
			for (const void* key : a_keys) {
				++stats.events;
				// Only a tracked shape is known to be alive.
				const auto* kept = a_context.EntryRangesOf(key);
				if (!kept)
					continue;
				const auto* mirrored = a_context.MirroredRanges(key);
				auto next = mirrored ? *mirrored : std::vector<Api::EntryRange>{};
				const bool changed = next != *kept;
				if (changed) {
					++stats.changed;
					Diagnostics::Notify(Diagnostics::EntryRangesChanged{ key, next });
				}
				a_context.SetEntryRanges(key, std::move(next), changed);
			}
		}

		void SegmentLines(const Api::CoordinatorComponentContext& a_context, std::string& a_text)
		{
			auto& l = a_context.State<SegmentState>();
			const auto& ranges = a_context.EntryRanges();
			if (!l.events && ranges.empty())
				return;
			std::size_t partial = 0;
			for (const auto& [shape, shapeRanges] : ranges) {
				const auto* geometry = a_context.Mirror().Geometry(shape);
				partial += geometry && !Api::EntryRangesWhole(geometry->triangleCount, shapeRanges) ? 1 : 0;
			}
			a_text += fmt::format("[DCLF] object LOD segments: {} shapes ({} partly hidden); {} segment events, {} drawn-range changes\n",
				ranges.size(), partial, l.events, l.changed);
			l = {};
		}
	}

	void RegisterSegmentChannel(Api::InstallContext& a_context)
	{
		// The ranges themselves arrive through the mirror's update. This channel only names the shapes.
		segmentChannel = a_context.RegisterEngineChannel({ .name = "object LOD segments",
			.kind = Api::ChannelKind::Keys,
			.apply = Api::ChannelApply::AfterSwitches,
			.namesKeys = true,
			.drain = &DrainSegmentEvents });
		const auto component = a_context.RegisterCoordinatorComponent({ .name = "object LOD segments",
			.make = &MakeState,
			.events = { .keys = &ApplySegmentEvents } });
		a_context.RegisterReportLines({ .name = "object LOD segments",
			.point = Api::ReportPoint::SceneCoordinatorSegments,
			.component = component,
			.componentText = &SegmentLines });
	}
}
