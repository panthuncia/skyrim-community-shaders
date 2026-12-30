// Four constant rows and the soft effects' depth. The camera and the depth are sampled on the render thread by each commit, and the game's
// values are captured with the frame's globals.

#include "Features/DrawcallLimitFix/Features/Effects/EffectConstants.h"
#include "Features/DrawcallLimitFix/Features/Effects/Effects.h"
#include "Globals.h"
#include "RenderGraph/Native/WorldPass.h"
#include "RenderGraph/PublishedResources.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"

#include <cstddef>
#include <cstring>
#include <string_view>

namespace DCLF::Features::Effects
{
	namespace
	{
		/** @brief Far, near and far - near, as SetupTechnique (AE 107524) passes them. */
		void SampleEffectCamera(float* a_out)
		{
			namespace WorldPass = ::RenderGraph::Engine::Native::WorldPass;
			// The far plane is nearer inside a depth shift window.
			const auto current = WorldPass::CurrentCameraPlanes();
			const auto planes = current ? *current : WorldPass::CameraPlanes(false);
			a_out[0] = planes[1];
			a_out[1] = planes[0];
			a_out[2] = planes[1] - planes[0];
			a_out[3] = 0.0f;
		}

		/** @brief AlphaTestRef.yz (AE 415167, AE 415168), written only by BSTempEffectWeaponBlood. Game side. */
		void CaptureEffectBlood(float* a_out)
		{
			static const REL::Relocation<const float*> globals{ REL::Offset(Address::kEffectBlood) };
			const float* blood = globals.get();
			a_out[1] = blood[0];
			a_out[2] = blood[1];
		}

		/**
		 * @brief DLightColor as SetupGeometry (AE 107527) writes it: fade (+0x134) times HDR multiplier times NiLight +0x14c. A kCloudLOD property
		 * uses the cloud light (ShadowSceneNode +0x208) instead of the sun (+0x200).
		 */
		template <bool Cloud>
		void CaptureLightZero(float* a_out)
		{
			// In the engine's mulss order, HDR multiplier first.
			static const REL::Relocation<const std::byte* const*> imageSpace{ REL::Offset(Engine::Address::kImageSpaceManager) };
			auto* sceneNode = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState) ? CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState)->shadowSceneNode[0] : nullptr;
			const RE::BSLight* lightZero = sceneNode ? (Cloud ? sceneNode->GetRuntimeData().cloudLight : sceneNode->GetRuntimeData().sunLight) : nullptr;
			const std::byte* light = nullptr;
			if (lightZero)
				std::memcpy(&light, reinterpret_cast<const std::byte*>(lightZero) + 0x48, sizeof(light));
			const std::byte* manager = *imageSpace.get();
			if (!light || !manager)
				return;
			auto read = [](const std::byte* a_base, std::size_t a_offset) {
				float value = 0.0f;
				std::memcpy(&value, a_base + a_offset, sizeof(value));
				return value;
			};
			const float scale = read(manager, 0xe0) * read(light, 0x134);
			a_out[0] = scale * read(light, 0x14c);
			a_out[1] = scale * read(light, 0x150);
			a_out[2] = scale * read(light, 0x154);
		}

		constexpr std::string_view kDepthCopyId = "Engine::Depth::kPOST_ZPREPASS_COPY";

		/** @brief While Terrain Blending blends, the engine's field holds its blended depth, which is read instead. By id, as the colour passes declare it. */
		std::string_view SoftDepthId()
		{
			auto* const renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto* const view = renderer ? REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV) : nullptr;
			return PublishedResources::IsExportOf(view, TerrainBlendingPasses::kBlendedDepthId) ? TerrainBlendingPasses::kBlendedDepthId : kDepthCopyId;
		}
	}

	void RegisterFrame(Api::InstallContext& a_context)
	{
		a_context.RegisterFrameConstantRow({ .name = "effect camera", .row = kEffectCameraFrameRow, .sample = &SampleEffectCamera });
		a_context.RegisterFrameConstantRow({ .name = "effect light", .row = kEffectLightFrameRow, .capture = &CaptureLightZero<false> });
		a_context.RegisterFrameConstantRow({ .name = "effect blood", .row = kEffectBloodFrameRow, .capture = &CaptureEffectBlood });
		a_context.RegisterFrameConstantRow({ .name = "effect cloud light", .row = kEffectCloudLightFrameRow, .capture = &CaptureLightZero<true> });
		a_context.RegisterFrameTexture({ .name = "effect soft depth",
			.textureRegister = kSoftDepthRegister,
			.faces = true,
			.graphResources = { TerrainBlendingPasses::kBlendedDepthId, kDepthCopyId },
			.graphId = &SoftDepthId });
	}
}
