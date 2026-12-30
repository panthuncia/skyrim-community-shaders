#include "EnginePorts/Pipeline/Descriptions.h"
#include "Features/DrawcallLimitFix/Features/Forward/Forward.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/Main/Resources.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "Snapshot/EngineReads.h"
#include "Utils/Zones.h"

#include <d3d11.h>

#include <cstdint>
#include <string>

namespace DCLF::Features::Forward
{
	namespace
	{
		// Render thread.
		struct RefractionStats
		{
			std::uint64_t drawn = 0, notReady = 0;
		};
		RefractionStats refraction;

		// Whether this recording draws the refraction normals.
		bool PrepareRefraction(const Draws::Resources* a_resources, const Draws::PassFrame& a_shape)
		{
			auto& pipelines = DrawPipelines::Get();
			pipelines.RequestRefraction();
			if (a_resources && a_resources->refractionNormals && CS_ENGINE_READ(Shaders, RecordTime, globals::game::utilityShader)) {
				// The engine's write mask for write mode 2 with blending off (AE 106599). Refraction is outside the deferred pass.
				static const std::uint8_t writeMask = [] {
					D3D11_BLEND_DESC desc{};
					::RenderGraph::Engine::Pipeline::EngineBlendState(0, 0, 2, 0)->GetDesc(&desc);
					return static_cast<std::uint8_t>(desc.RenderTarget[0].RenderTargetWriteMask & 0xF);
				}();
				pipelines.SetRefractionInputs(*CS_ENGINE_READ(Shaders, RecordTime, globals::game::utilityShader), a_resources->refractionFormat, writeMask);
			}
			bool drawn = false;
			if (a_shape.refractionCapacity) {
				drawn = a_resources && a_resources->refractionNormals && a_resources->pool && a_shape.indirect.refraction.valid() &&
				        a_shape.indirect.refractionFormat == a_resources->refractionFormat;
				if (!drawn)
					++refraction.notReady;
			}
			return drawn;
		}

		void ReportLines(std::string& a_text)
		{
			const auto f = IndirectDraws::Get().TakeForwardStats();
			a_text += fmt::format(
				"[DCLF] forward epoch: reached {} frames, {} epochs; not submitted: {} without this frame's colour epoch, "
				"{} without a forward recording{}, {} with nothing to draw (no forward or refraction slot), {} failed{}\n",
				f.reached, f.epochs, f.noColour, f.noRecording,
				f.noRecording ? " <- NO FORWARD RECORDING" : "", f.empty, f.failed,
				f.failed ? " <- EPOCH FAILED" : "");
			a_text += fmt::format(
				"[DCLF] refraction: {} forward epochs drew the refraction normals, {} with refraction slots could not "
				"(no refraction pipeline yet, or no refraction normals){}\n",
				refraction.drawn, refraction.notReady,
				refraction.notReady && !refraction.drawn ? " <- NO REFRACTION DRAW" : "");
			refraction.drawn = refraction.notReady = 0;
		}
	}

	bool SubmitForwardEpoch()
	{
		DCLF_ZONE("CS.DCLF.ExecuteForward");
		if (!IndirectDraws::Get().SubmitForward(&PrepareRefraction))
			return false;
		++refraction.drawn;
		return true;
	}

	void RegisterReport(Api::InstallContext& a_context)
	{
		a_context.RegisterReportLines({ .name = "forward", .point = Api::ReportPoint::AsyncWorkForward, .text = &ReportLines });
	}
}
