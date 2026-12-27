// The Effect port's per-frame inputs. Four constant rows (camera planes, sun colour, blood globals, cloud light colour) and the soft
// effects' depth. Sampled on the render thread by each commit; the game's values among them (the lights, the blood globals) come from
// the frame's globals, which DCLF's frame start took on the game side.

#include "Features/DrawcallLimitFix/Features/Effects/EffectConstants.h"
#include "Features/DrawcallLimitFix/Features/Effects/Effects.h"
#include "Globals.h"
#include "RenderGraph/Native/WorldPass.h"
#include "RenderGraph/PublishedResources.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/TerrainBlending/TerrainBlendingPasses.h"

#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace DCLF::Features::Effects
{
	namespace
	{
		/** @brief Far, near and far - near, as SetupTechnique (0x1414ea2c0) passes them for a Soft pass. */
		void SampleEffectCamera(float (&a_out)[4])
		{
			namespace WorldPass = ::RenderGraph::Engine::Native::WorldPass;
			// RenderWorld: the world camera StartAccumulating made current, its far plane nearer inside a depth shift window.
			// Elsewhere: the world camera.
			const auto current = WorldPass::CurrentCameraPlanes();
			const auto planes = current ? *current : WorldPass::CameraPlanes(false);
			a_out[0] = planes[1];
			a_out[1] = planes[0];
			a_out[2] = planes[1] - planes[0];
			a_out[3] = 0.0f;
		}

		/** @brief Weapon blood's AlphaTestRef.yz globals (0x1433dccf0, 0x1433dccf4), written only by BSTempEffectWeaponBlood. Game side. */
		std::array<float, 4> CaptureEffectBlood()
		{
			static const REL::Relocation<const float*> globals{ REL::Offset(Address::kEffectBlood) };
			const float* blood = globals.get();
			return { 0.0f, blood[0], blood[1], 0.0f };
		}

		/**
		 * @brief DLightColor as SetupGeometry (0x1414eab10) writes it from light 0. Fade (+0x134) times HDR multiplier times NiLight +0x14c.
		 * A kCloudLOD property uses the cloud light (ShadowSceneNode +0x208) instead of the sun (+0x200).
		 */
		std::array<float, 4> CaptureLightZero(bool a_cloud)
		{
			// Multiply in the engine's mulss order, HDR multiplier first. Light 0 is BSLight +0x48's NiLight.
			static const REL::Relocation<const std::byte* const*> imageSpace{ REL::Offset(Engine::Address::kImageSpaceManager) };
			auto* sceneNode = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState) ? CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState)->shadowSceneNode[0] : nullptr;
			const RE::BSLight* lightZero = sceneNode ? (a_cloud ? sceneNode->GetRuntimeData().cloudLight : sceneNode->GetRuntimeData().sunLight) : nullptr;
			const std::byte* light = nullptr;
			if (lightZero)
				std::memcpy(&light, reinterpret_cast<const std::byte*>(lightZero) + 0x48, sizeof(light));
			const std::byte* manager = *imageSpace.get();
			if (!light || !manager)
				return {};
			auto read = [](const std::byte* a_base, std::size_t a_offset) {
				float value = 0.0f;
				std::memcpy(&value, a_base + a_offset, sizeof(value));
				return value;
			};
			const float scale = read(manager, 0xe0) * read(light, 0x134);
			return { scale * read(light, 0x14c), scale * read(light, 0x150), scale * read(light, 0x154), 0.0f };
		}

		// The game's rows in the frame's globals: the sun's, the blood's and the cloud light's, four floats each.
		constexpr std::uint32_t kLightRow = 0, kBloodRow = 4, kCloudLightRow = 8, kGameFloats = 12;
		Api::FrameGlobalsSlot gameSlot;  // install

		/** @brief DCLF's frame start, game side: the rows read of the game. */
		void CaptureGameRows(float* a_out)
		{
			const auto light = CaptureLightZero(false), blood = CaptureEffectBlood(), cloud = CaptureLightZero(true);
			std::memcpy(a_out + kLightRow, light.data(), sizeof(light));
			std::memcpy(a_out + kBloodRow, blood.data(), sizeof(blood));
			std::memcpy(a_out + kCloudLightRow, cloud.data(), sizeof(cloud));
		}

		/** @brief A game row as the frame's ticket took it. */
		std::array<float, 4> GameRow(std::uint32_t a_row)
		{
			std::array<float, 4> row{};
			if (gameSlot)
				std::memcpy(row.data(), &FrameGlobals::Current().features[gameSlot.first + a_row], sizeof(row));
			return row;
		}

		template <std::uint32_t kRow>
		void SampleGameRow(float (&a_out)[4])
		{
			const auto value = GameRow(kRow);
			static_assert(sizeof(value) == sizeof(a_out));
			std::memcpy(a_out, value.data(), sizeof(a_out));
		}

		constexpr std::string_view kDepthCopyId = "Engine::Depth::kPOST_ZPREPASS_COPY";

		/**
		 * @brief The depth copy SetupTechnique binds for a Soft pass. While Terrain Blending blends, the engine's field holds its blended
		 * depth, which is read instead. Read by id, so that the read is the one the colour passes declare.
		 */
		std::string_view SoftDepthId()
		{
			auto* const renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto* const view = renderer ? REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV) : nullptr;
			return PublishedResources::IsExportOf(view, TerrainBlendingPasses::kBlendedDepthId) ? TerrainBlendingPasses::kBlendedDepthId : kDepthCopyId;
		}
	}

	void RegisterFrame(Api::InstallContext& a_context)
	{
		gameSlot = a_context.RegisterFrameGlobals({ .name = "effect rows", .floats = kGameFloats, .capture = &CaptureGameRows });
		// Latched in row order regardless of registration order.
		a_context.RegisterFrameConstantRow({ "effect camera", kEffectCameraFrameRow, &SampleEffectCamera });
		a_context.RegisterFrameConstantRow({ "effect light", kEffectLightFrameRow, &SampleGameRow<kLightRow> });
		a_context.RegisterFrameConstantRow({ "effect blood", kEffectBloodFrameRow, &SampleGameRow<kBloodRow> });
		a_context.RegisterFrameConstantRow({ "effect cloud light", kEffectCloudLightFrameRow, &SampleGameRow<kCloudLightRow> });
		a_context.RegisterFrameTexture({ .name = "effect soft depth",
			.textureRegister = kSoftDepthRegister,
			.faces = true,
			.graphResources = { TerrainBlendingPasses::kBlendedDepthId, kDepthCopyId },
			.graphId = &SoftDepthId });
	}
}
