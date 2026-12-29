#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Snapshot/ShadowCameras.h"

#include <array>
#include <cstdint>
#include <vector>

namespace RE
{
	class BSShadowLight;
	class NiAVObject;
}

namespace SceneRenderer::Api
{
	class ShadowSourceCamera;
	class ShadowFocusTargets;
}

namespace DCLF::Features::Shadows::Local
{
	/** @brief The focus shadows' views and target nodes, by focus descriptor. No caster volume: the engine's focus accumulation (AE 107603) culls nothing. */
	struct FocusFrame
	{
		static constexpr std::uint32_t kMaxFocus = 4;  // focusShadowmapDescriptors

		struct Host
		{
			const RE::BSShadowLight* light = nullptr;
			std::vector<ShadowCameras::Camera> views;  // by focus descriptor
		};
		std::vector<Host> hosts;  // this frame's
		std::array<const RE::NiAVObject*, kMaxFocus> targets{};
		std::uint32_t targetCount = 0;
		std::uint32_t sceneFrame = ~0u;

		const ShadowCameras::Camera* CascadeOf(const RE::BSShadowLight* a_light, std::uint32_t a_descriptor, std::uint32_t a_sceneFrame) const
		{
			if (a_sceneFrame != sceneFrame)
				return nullptr;
			for (const auto& host : hosts)
				if (host.light == a_light)
					return a_descriptor < host.views.size() && host.views[a_descriptor].valid ? &host.views[a_descriptor] : nullptr;
			return nullptr;
		}
		const RE::NiAVObject* TargetOf(std::uint32_t a_descriptor, std::uint32_t a_sceneFrame) const
		{
			return a_sceneFrame == sceneFrame && a_descriptor < targetCount ? targets[a_descriptor] : nullptr;
		}
	};

	/** @brief Game half. The render side reads its light set's copy. */
	FocusFrame& FocusBoard();

	/** @brief Records a_light's focus views from the cameras Native::UpdateFocusCameras just aimed. Game half. */
	void RecordFocusViews(const RE::BSShadowLight* a_light);

	/** @brief The node, or null past the count. */
	const RE::NiAVObject* EngineFocusTarget(std::uint32_t a_index);
	std::uint32_t EngineFocusTargetCount();

	void FocusCamera(Api::ShadowSourceCamera& a_camera);
	/** @brief The Focus source's targets, when the board holds a_targets' frame. Render thread. */
	void FocusTargets(Api::ShadowFocusTargets& a_targets);
}
