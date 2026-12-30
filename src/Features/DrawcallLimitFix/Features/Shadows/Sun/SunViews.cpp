#include "Features/DrawcallLimitFix/Features/Shadows/Sun/SunViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"

#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Extensions/SunVolume.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

namespace DCLF::Features::Shadows::Sun
{
	SunFrame& SunBoard()
	{
		static SunFrame frame;
		return frame;
	}

	namespace
	{
		/** @brief The board for the calling thread. The render side's copy has its own step, which replaces a_frame. */
		const SunFrame& ReadBoard(std::uint32_t& a_frame)
		{
			if (const auto* boards = Native::AdoptedBoards()) {
				a_frame = boards->sun->sceneFrame;
				return *boards->sun;
			}
			return SunBoard();
		}
	}

	void SunCamera(Api::ShadowSourceCamera& a_camera)
	{
		std::uint32_t frame = a_camera.sceneFrame;
		const auto& board = ReadBoard(frame);
		a_camera.camera = board.CascadeOf(a_camera.descriptor, frame);
	}
}

namespace SceneRenderer::Api
{
	void SampleSunCascades(SunCascadeSink& a_sink)
	{
		using namespace DCLF::Features::Shadows::Sun;
		// None when no sun camera was fitted, as in an interior, where no pass has the sun's bits either.
		std::uint32_t frame = Scene::FrameView::Get().SceneStep();
		const auto& views = ReadBoard(frame);
		if (!views.valid || views.sceneFrame != frame)
			return;
		for (std::uint32_t d = 0; d < views.count && d < views.cascades.size(); ++d)
			if (const auto* cascade = views.CascadeOf(d, frame))
				a_sink.Put(*cascade);
	}

	bool SampleSunEntryPlanes(SunEntryPlanesSink& a_sink, std::uint32_t a_frame)
	{
		using namespace DCLF::Features::Shadows::Sun;
		// The build ahead is posted before this frame's fit, so it takes the frame before's.
		const auto& views = ReadBoard(a_frame);
		if (!views.valid || (views.sceneFrame != a_frame && views.sceneFrame + 1 != a_frame))
			return false;
		a_sink.Put(views.fullFrustum);
		return true;
	}
}
