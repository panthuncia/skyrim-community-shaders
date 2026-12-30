#include "Features/DrawcallLimitFix/Features/Shadows/Local/LightViews.h"

#include "SceneRenderer/Extensions/ShadowViews.h"

#include "Features/DrawcallLimitFix/Features/LocalLights/LightSelection.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"

namespace DCLF::Features::Shadows::Local
{
	LightFrame& LightsBoard()
	{
		static LightFrame frame;
		return frame;
	}

	void LightCamera(Api::ShadowSourceCamera& a_camera)
	{
		if (const auto* boards = Native::AdoptedBoards())
			a_camera.camera = boards->lights->CascadeOf(a_camera.light, a_camera.descriptor, boards->lights->sceneFrame);
		else
			a_camera.camera = LightsBoard().CascadeOf(a_camera.light, a_camera.descriptor, a_camera.sceneFrame);
	}

	/** @brief a_portalContext: the light's entry in the selection's atlas + 1, or 0. Its casters pass the entry's strict gates. */
	static LightFrame::Light ViewsOf(RE::BSShadowLight* a_light, std::uint32_t a_portalContext)
	{
		LightFrame::Light light;
		light.light = a_light;
		auto& data = a_light->GetRuntimeData();
		if (const auto* niLight = a_light->light.get())
			light.sphere = { niLight->world.translate.x, niLight->world.translate.y, niLight->world.translate.z,
				const_cast<RE::NiLight*>(niLight)->GetLightRuntimeData().radius.x };
		light.views.resize(data.shadowmapDescriptors.size());
		for (std::uint32_t d = 0; d < data.shadowmapDescriptors.size(); ++d) {
			const auto& descriptor = data.shadowmapDescriptors[d];
			const auto* camera = descriptor.camera.get();
			if (!camera)
				continue;
			auto& view = light.views[d];
			ShadowCameras::CameraMatrices(*camera, view);
			ShadowCameras::FrustumPlanes(const_cast<RE::NiCamera*>(camera)->GetRuntimeData2().viewFrustum, camera->world, view.frustum);
			// The caster volume UpdateCamera left on the light's culling process, and what its cull tests.
			const auto* process = static_cast<const RE::NiCullingProcess*>(descriptor.cullingProcess);
			if (process && process->doCustomCullPlanes)
				ShadowCameras::CullPlanes(process, *camera, view.caster);
			// A point light's process (BSParabolicCullingProcess) culls without planes, and with none nothing is outside.
			if (!a_light->GetIsParabolicLight() || (process && process->doCustomCullPlanes))
				ShadowCameras::CullPlanes(process, *camera, view.cull);
			view.portalContext = a_portalContext;
			view.valid = true;
		}
		// A point light's cull (AE 108602) tests descriptor 0's camera and the light's radius for every view.
		if (a_light->GetIsParabolicLight() && !light.views.empty() && light.views[0].valid)
			if (const auto* camera = data.shadowmapDescriptors[0].camera.get()) {
				const auto& r = camera->world.rotate.entry;
				const auto& t = camera->world.translate;
				const std::array<float, 4> sphere{ t.x, t.y, t.z, light.sphere[3] };
				const std::array<float, 4> plane{ r[0][0], r[1][0], r[2][0], (t.y * r[1][0] + r[0][0] * t.x) + t.z * r[2][0] };
				const bool bothSides = a_light->shadowMapCount == 2;
				for (std::uint32_t d = 0; d < light.views.size(); ++d) {
					auto& view = light.views[d];
					view.parabolic = true;
					view.parabolicBack = d == 1;
					view.parabolicBothSides = bothSides;
					view.parabolicSphere = sphere;
					view.parabolicPlane = plane;
				}
			}
		return light;
	}

	void RecordLightViews(const LightSelectionFrame& a_selection)
	{
		auto& board = LightsBoard();
		board.lights.clear();
		board.sceneFrame = a_selection.sceneFrame;
		for (const auto& selected : a_selection.locals) {
			auto* light = const_cast<RE::BSShadowLight*>(selected.light);
			if (light->GetIsFrustumLight() || light->GetIsParabolicLight())
				board.lights.push_back(ViewsOf(light, selected.portalContextIndex + 1));  // ~0u + 1 is 0
		}
	}
}
