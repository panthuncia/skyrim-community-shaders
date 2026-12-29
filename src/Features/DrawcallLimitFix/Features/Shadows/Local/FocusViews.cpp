#include "Features/DrawcallLimitFix/Features/Shadows/Local/FocusViews.h"

#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/ShadowViews.h"

#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

namespace DCLF::Features::Shadows::Local
{
	FocusFrame& FocusBoard()
	{
		static FocusFrame frame;
		return frame;
	}

	void FocusCamera(Api::ShadowSourceCamera& a_camera)
	{
		const auto* boards = Native::AdoptedBoards();
		const auto& board = boards ? *boards->focus : FocusBoard();
		const std::uint32_t frame = boards ? board.sceneFrame : a_camera.sceneFrame;
		a_camera.camera = board.CascadeOf(a_camera.light, a_camera.descriptor, frame);
		a_camera.focusTarget = board.TargetOf(a_camera.descriptor, frame);
	}

	void FocusTargets(Api::ShadowFocusTargets& a_targets)
	{
		const auto* boards = Native::AdoptedBoards();
		const auto& board = boards ? *boards->focus : FocusBoard();
		if (!boards && board.sceneFrame != a_targets.sceneFrame)
			return;
		a_targets.count = (std::min)(board.targetCount, Api::ShadowFocusTargets::kMax);
		for (std::uint32_t i = 0; i < a_targets.count; ++i)
			a_targets.targets[i] = board.targets[i];
	}

	void RecordFocusViews(const RE::BSShadowLight* a_light)
	{
		auto& board = FocusBoard();
		auto& hosts = board.hosts;
		const std::uint32_t frame = Scene::FrameView::Get().SceneStep();
		if (frame != board.sceneFrame) {
			hosts.clear();
			board.sceneFrame = frame;
		}
		namespace Address = SceneRenderer::Engine::Address;
		const std::uint32_t targetCount = board.targetCount = std::min(SceneRenderer::Engine::Global<std::uint32_t>(Address::kFocusTargetCount), FocusFrame::kMaxFocus);
		const auto* targets = SceneRenderer::Engine::Global<const std::byte*>(Address::kFocusTargets);
		for (std::uint32_t i = 0; i < FocusFrame::kMaxFocus; ++i)
			board.targets[i] = targets && i < targetCount ? SceneRenderer::Engine::At<const RE::NiAVObject*>(targets, std::size_t(i) * 16 + 8) : nullptr;
		auto host = std::ranges::find(hosts, a_light, &FocusFrame::Host::light);
		if (host == hosts.end())
			host = hosts.insert(host, FocusFrame::Host{ .light = a_light });
		auto& data = const_cast<RE::BSShadowLight*>(a_light)->GetRuntimeData();
		host->views.assign(targetCount, ShadowCameras::Camera{});
		for (std::uint32_t d = 0; d < targetCount; ++d) {
			const auto* camera = data.focusShadowmapDescriptors[d].camera.get();
			if (!camera)
				continue;
			auto& view = host->views[d];
			ShadowCameras::CameraMatrices(*camera, view);
			ShadowCameras::FrustumPlanes(const_cast<RE::NiCamera*>(camera)->GetRuntimeData2().viewFrustum, camera->world, view.frustum);
			view.valid = true;
		}
	}
}
