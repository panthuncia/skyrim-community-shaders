
#include "Features/DrawcallLimitFix/Features/Reflection/ReflectionFaces.h"
#include "Features/DrawcallLimitFix/Features/Reflection/ReflectionView.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/RenderThreadBudget.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"

#include <string>

namespace DCLF::Features::Reflection
{
	namespace
	{
		void Lines(std::string& a_text)
		{
			a_text += Report();
		}

		/** @brief Only slots of a LOD Lighting technique, with their own descriptors. */
		bool LodPipelines(const Api::ViewSetSlot& a_slot, Api::ViewSetPipeline&)
		{
			return SceneRenderer::LodLightingTechnique(a_slot.passDescriptor);
		}

		/** @brief The main set's LOD techniques and tree LOD on the engine's cube, with DCLF's own depth. */
		Api::ViewContribution Contribution()
		{
			return { .phase = kSetReflection,
				.membership = Api::ViewMembership::LodTechniques,
				.shape = { .faces = kFaces,
					.trees = true,
					.viewBits = kViewReflection,
					.name = "reflection",
					.prefix = "cs.dclf.reflection",
					.blocks = "face-blocks",
					.target = "cube",
					.labels = { "reflection bucket map", "reflection bucket tables", "reflection culling latches", "reflection face per-frame data",
						"reflection tree rows" },
					.pipeline = { .cull = Api::ViewPipeline::Cull::Frustum } },
				.life = Api::ViewShapeLife::KeepLast,
				.area = Api::ViewArea::Target,
				.targetImport = Api::ViewTargetImport::ColourWithOwnDepth,
				.coveredInitially = true,
				.covered = &Covered,
				.cpuPipeline = true,
				.pipelines = &LodPipelines };
		}

		/** @brief First of the early hooks, before Core's observers. */
		void InstallHooks()
		{
			ReflectionFaces::Install();
			ReflectionFaces::SetFaceOriented([](const ShadowCameras::Camera& a_camera, std::uint32_t a_face, bool a_drawn) {
				RenderThreadBudget::Hook budget(RenderThreadBudget::Site::ReflectionFace);
				FaceOriented(a_camera, a_face, a_drawn);
			});
			ReflectionFaces::SetRootStates([] {
				RenderThreadBudget::Hook budget(RenderThreadBudget::Site::ReflectionFace);
				auto& draws = IndirectDraws::Get();
				const auto gaps = draws.ViewLodRootGaps(gView);
				return ReflectionFaces::RootStates{ draws.ViewLodRootsOwned(gView), gaps.waiting, gaps.failed };
			});
		}

		void Install(Api::InstallContext& a_context)
		{
			// The sky family draws the faces' sky.
			gView = a_context.RegisterView(Contribution());
			a_context.RegisterViewWork({ .view = gView, .point = Api::ViewPoint::FrameStartAfterTreeLod, .run = &Prepare });
			a_context.RegisterViewWork({ .view = gView, .point = Api::ViewPoint::DepthCommitted, .run = &Execute });
			// The engine's update hides these.
			a_context.RegisterCullHiddenSource({ .bit = Api::CullHiddenBit::AsNow, .nodes = &CullHiddenByUpdate });
			a_context.RegisterReportLines({ .name = "reflection", .point = Api::ReportPoint::AsyncWorkViews, .text = &Lines });
		}
	}

	Api::Feature Feature()
	{
		return { .name = "reflection", .install = &Install, .earlyHooks = &InstallHooks, .preflight = &ReflectionFaces::Preflight };
	}
}
