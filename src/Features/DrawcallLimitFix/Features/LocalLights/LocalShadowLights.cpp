#include "Features/DrawcallLimitFix/Features/LocalLights/LocalShadowLights.h"
#include "Snapshot/EngineReads.h"

#include "Features/DrawcallLimitFix/Features/LocalLights/LightSelection.h"
#include "Features/DrawcallLimitFix/Features/LocalLights/NearestLights.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "RenderGraph/Native/RenderThread.h"
#include "SceneRenderer/Api/LightRecords.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/ShadowViews.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "Simulation/Publication.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/FrameSnapshot.h"
#include "Snapshot/PresentationTrack.h"
#include "Snapshot/ShadowCameras.h"
#include "State.h"
#include "Utils/ThreadOwned.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace DCLF
{
	namespace
	{
		using Features::Shadows::Native::ShadowLight;

		/** @brief a_light's values in the adopted light set, or null. */
		const ShadowLight* ValuesOf(const RE::BSShadowLight* a_light)
		{
			const auto* set = Features::Shadows::Native::RenderSet();
			return set ? set->Find(a_light) : nullptr;
		}

		using Clock = ::Simulation::Publication::Clock;

		std::shared_ptr<const PlainLights>& AdoptedPlainLights()
		{
			static ThreadSide::OwnedBy<ThreadSide::Side::Render, std::shared_ptr<const PlainLights>> adopted("the point light table's plain lights");
			return adopted.Get();
		}

		/** @brief Blends the plain lights' positions on the bodies' clocks, so a light on an actor moves with it. Render thread. */
		::Snapshot::PresentationTrack& PlainLightTrack()
		{
			static ::Snapshot::PresentationTrack track;
			return track;
		}

		/** @brief Starts this render's blend and feeds a capture it has not seen. False when nothing blends. */
		bool SyncPlainLightTrack(const PlainLights& a_lights)
		{
			namespace PresentationClock = ::Snapshot::PresentationClock;
			if (!PresentationClock::Available())
				return false;
			// The frame camera's take starts the render's presentation clocks.
			(void)::Snapshot::FrameCamera::View();
			auto& track = PlainLightTrack();
			track.BeginRender(PresentationClock::Current());
			if (!PresentationClock::Current().enabled) {
				PresentationClock::NoteHeld(PresentationClock::Held::Lights, 0);
				return false;
			}
			if (track.BeginFeed(a_lights.id + 1)) {
				for (const auto& light : a_lights.lights)
					track.Feed(light.key, static_cast<Clock>(light.clock), a_lights.times[light.clock], light.position);
				track.EndFeed();
				PresentationClock::NoteHeld(PresentationClock::Held::Lights, track.Size());
			}
			return true;
		}
	}

	std::shared_ptr<const PlainLights> LocalShadowLights::CapturePlainLights(const ::Snapshot::FrameSnapshot* a_snapshot)
	{
		const ::Snapshot::EngineReads::CaptureScope scope;
		auto out = std::make_shared<PlainLights>();
		if (a_snapshot) {
			out->id = a_snapshot->id;
			out->times[static_cast<std::size_t>(Clock::Main)] = ::Snapshot::PresentationClock::MainTime(*a_snapshot);
			if (a_snapshot->sim)
				out->times[static_cast<std::size_t>(Clock::Lane)] = ::Snapshot::PresentationClock::LaneTime(*a_snapshot->sim);
		}
		const auto* state = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
		auto* sceneNode = state ? state->shadowSceneNode[0] : nullptr;
		if (!sceneNode)
			return out;
		for (const auto& entry : sceneNode->GetRuntimeData().activeLights) {
			const auto* light = entry.get();
			const auto* niLight = light ? light->light.get() : nullptr;
			if (!niLight || light->frustrumCull == 0xFFu)
				continue;
			// The simulation's step publishes the lights it writes. The main thread's (the player's, projectiles') are read here.
			ScenePublish::LightRecord record{};
			const bool published = ScenePublish::ReadLight(*light, record);
			if (!published) {
				const auto& data = niLight->GetLightRuntimeData();
				record = { { niLight->world.translate.x, niLight->world.translate.y, niLight->world.translate.z }, data.radius.x, data.fade,
					{ data.diffuse.red, data.diffuse.green, data.diffuse.blue }, niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden), true };
			}
			if (record.hidden)
				continue;
			auto& to = out->lights.emplace_back();
			to.key = reinterpret_cast<std::uintptr_t>(light);
			to.radius = record.radius;
			const float scale = record.fade * light->lodDimmer;
			for (std::size_t c = 0; c < 3; ++c) {
				to.position[c] = record.position[c];
				to.color[c] = scale * record.diffuse[c];
			}
			to.affectsLand = light->affectLand;
			to.clock = static_cast<std::uint8_t>(published ? Clock::Lane : Clock::Main);
		}
		return out;
	}

	void LocalShadowLights::AdoptPlainLights(std::shared_ptr<const PlainLights> a_lights)
	{
		AdoptedPlainLights() = std::move(a_lights);
	}

	void LocalShadowLights::SampleVolumes(std::vector<Draws::GpuShadowVolume>& a_out)
	{
		const std::uint32_t sceneFrame = Scene::FrameView::Get().SceneStep();
		const auto* selection = LightSelection::Get().Current(sceneFrame);
		if (!selection)
			return;
		for (const auto& selected : selection->locals) {
			const auto* values = selected.light != selection->sun ? ValuesOf(selected.light) : nullptr;
			if (!values)
				continue;
			const auto source = values->kind == Features::Shadows::Native::LightKind::Parabolic ? Api::ShadowSource::Point : Api::ShadowSource::Spot;
			for (std::uint32_t d = 0; d < values->descriptors.size(); ++d) {
				if (!values->descriptors[d].culls)
					continue;
				Api::ShadowSourceCamera request{ selected.light, d, sceneFrame };
				const auto* view = Extensions::SourceCamera(source, request);
				if (!view)
					continue;
				// Only the first of the two plane sets: the other is for a cascade.
				auto& out = a_out.emplace_back();
				out.masks[0] = view->cull.mask & 0x3Fu;
				static_assert(sizeof(view->cull.plane) <= sizeof(out.planes));
				std::memcpy(out.planes, view->cull.plane.data(), sizeof(view->cull.plane));
				out.maskBit = 1u << (selected.maskIndex & 31);
				out.affectsLand = values->affectsLand ? 1u : 0u;
				if (values->hasNiLight) {
					std::ranges::copy(values->position, out.sphere);
					out.sphere[3] = values->radius;
				}
				out.portalContext = selected.portalContextIndex + 1;  // ~0u + 1 is 0
			}
		}
	}

	std::uint32_t LocalShadowLights::SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity)
	{
		std::uint32_t count = 0;
		if (const auto* selection = LightSelection::Get().Current(Scene::FrameView::Get().SceneStep()))
			for (const auto& selected : selection->locals) {
				const auto* values = ValuesOf(selected.light);
				if (selected.light == selection->sun || count >= a_capacity || !values || !values->hasNiLight || values->hidden)
					continue;
				auto& out = a_out[count++];
				std::ranges::copy(values->position, out.position);
				out.radius = values->radius;
				const float scale = values->fade * values->lodDimmer;
				for (std::size_t c = 0; c < 3; ++c)
					out.color[c] = scale * values->diffuse[c];
				out.shadowMaskIndex = selected.maskIndex;
				out.affectsLand = values->affectsLand;
			}
		auto plain = AdoptedPlainLights();
		const bool blends = plain && SyncPlainLightTrack(*plain);
		if (!plain && !::RenderGraph::Engine::Native::RenderThread::OnRenderThread())
			plain = CapturePlainLights(nullptr);
		if (!plain)
			return count;
		const auto put = [&](const PlainLights::Light& a_light) {
			auto& out = a_out[count++];
			if (!blends || !PlainLightTrack().Evaluate(a_light.key, out.position))
				std::ranges::copy(a_light.position, out.position);
			out.radius = a_light.radius;
			std::ranges::copy(a_light.color, out.color);
			out.shadowMaskIndex = ~0u;
			out.affectsLand = a_light.affectsLand;
		};
		const std::size_t room = a_capacity - count;
		if (plain->lights.size() <= room) {
			std::ranges::for_each(plain->lights, put);
			return count;
		}
		const auto drawnEye = ::Snapshot::FrameCamera::DrawnEye();
		const float eye[3]{ drawnEye.x, drawnEye.y, drawnEye.z };
		for (const auto index : NearestLights(std::span<const PlainLights::Light>(plain->lights), eye, room))
			put(plain->lights[index]);
		return count;
	}
}
