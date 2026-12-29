// Keeps off-screen actors animating at full rate when they cast a shadow. A high actor the pre-cull left kNotVisible does so only if its skin
// property holds this frame's gFrameCounter (AE 38054 +0x9F), which only the engine's depth and shadow registrations write, and DCLF replaces
// those. So every high actor whose bound lies in one of the last scene frame's shadow views is stamped, on the main thread at Main::Update's
// entry, when no job runs. The sun's cascades come from the render side, refit to its drawn cameras (PostDrawnSun).

#include "Features/DrawcallLimitFix/Features/Actors/Actors.h"
#include "RenderGraph/Async/LatestSlot.h"
#include "Snapshot/EngineReads.h"

#include "Features/DrawcallLimitFix/Features/Shadows/Local/LightViews.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Sun/SunViews.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "Snapshot/ShadowCameras.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace DCLF::Features::Actors
{
	namespace
	{
		// The same on AE 1.6.1170 and SE 1.5.97.
		constexpr std::size_t kMiddleHighSkinProperty = 0x178;  // MiddleHighProcessData's, which Actor::ModifyAnimationUpdateData reads
		constexpr std::size_t kPropertyStamp = 0x80;            // BSShaderProperty::lastAccumulatedFrameCount

		/** @brief The full-frustum cull's planes and each cascade's. */
		struct DrawnSun
		{
			std::vector<ShadowCameras::Planes> fullFrusta;
			std::vector<ShadowCameras::Planes> cascades;
			std::vector<ShadowCameras::Planes> wholeBoxes;  // of cascades kept for later frames, whose casters the full-frustum cull doesn't limit
		};
		/** @brief Between two updates. Past it the oldest is dropped. */
		constexpr std::size_t kMaxDrawnSuns = 16;

		using DrawnSuns = std::vector<DrawnSun>;

		void JoinSuns(const DrawnSuns& a_older, DrawnSuns& a_newer)
		{
			const std::size_t kept = std::min(a_older.size(), kMaxDrawnSuns - std::min(a_newer.size(), kMaxDrawnSuns));
			a_newer.insert(a_newer.begin(), a_older.end() - static_cast<std::ptrdiff_t>(kept), a_older.end());
		}

		/** @brief The render thread posts, the main thread takes. */
		auto& Drawn()
		{
			static ::RenderGraph::Frame::LatestSlot<DrawnSuns, ::RenderGraph::Frame::Joined<&JoinSuns>> drawn;
			return drawn;
		}

		DrawnSun PlanesOf(const Shadows::Sun::SunFrame& a_board)
		{
			DrawnSun drawn;
			drawn.fullFrusta = a_board.fullFrusta;
			for (std::uint32_t i = 0; i < a_board.count && i < Shadows::Sun::SunFrame::kMaxCascades; ++i)
				if (const auto& cascade = a_board.cascades[i]; cascade.valid)
					(cascade.wholeBox ? drawn.wholeBoxes : drawn.cascades).push_back(cascade.wholeBox ? cascade.caster : cascade.cull);
			return drawn;
		}

		bool SphereInside(const ShadowCameras::Planes& a_planes, const RE::NiPoint3& a_centre, float a_radius)
		{
			for (std::uint32_t p = 0; p < 6; ++p) {
				if (!((a_planes.mask >> p) & 1))
					continue;
				const auto& plane = a_planes.plane[p];
				if (!(plane[0] * a_centre.x + plane[1] * a_centre.y + plane[2] * a_centre.z - plane[3] > -a_radius))
					return false;
			}
			return true;
		}

		void UpdateActorRate()
		{
			auto* lists = CS_ENGINE_READ(Data, CapturePoint, RE::ProcessLists::GetSingleton());
			if (!lists)
				return;
			const std::uint32_t counter = Engine::Global<std::uint32_t>(Engine::Address::kFrameCounter);
			const std::uint32_t sceneFrame = Scene::FrameView::Get().SceneStep();
			const auto& sun = Shadows::Sun::SunBoard();
			DrawnSuns suns;
			if (const auto drawn = Drawn().Take())
				suns = std::move(*drawn);
			if (sun.valid && sun.sceneFrame == sceneFrame)
				suns.push_back(PlanesOf(sun));
			// The cascade culls only see what the full-frustum cull kept, when there is one.
			const auto inBoard = [](const DrawnSun& a_drawn, const RE::NiBound& a_bound) {
				const auto inAny = [&](const std::vector<ShadowCameras::Planes>& a_list) {
					return std::ranges::any_of(a_list, [&](const auto& a_planes) { return SphereInside(a_planes, a_bound.center, a_bound.radius); });
				};
				return inAny(a_drawn.wholeBoxes) || ((a_drawn.fullFrusta.empty() || inAny(a_drawn.fullFrusta)) && inAny(a_drawn.cascades));
			};
			for (const auto& handle : lists->highActorHandles) {
				const auto actor = handle.get();
				if (!actor)
					continue;
				const auto* process = actor->GetActorRuntimeData().currentProcess;
				const auto* middleHigh = process ? process->middleHigh : nullptr;
				auto* property = middleHigh ? Engine::At<std::byte*>(middleHigh, kMiddleHighSkinProperty) : nullptr;
				auto* root = actor->Get3D2();
				if (!property || !root)
					continue;
				const auto& bound = root->worldBound;
				const bool inSun = std::ranges::any_of(suns, [&](const DrawnSun& a_sun) { return inBoard(a_sun, bound); });
				bool inLocal = false;
				if (!inSun)
					Shadows::Local::LightsBoard().ForEachView(sceneFrame, [&](const ShadowCameras::Camera& a_view, const std::array<float, 4>& a_sphere) {
						// Point lights have no cull planes.
						if (inLocal)
							return;
						if (a_view.cull.mask) {
							inLocal = SphereInside(a_view.cull, bound.center, bound.radius);
						} else if (a_sphere[3] > 0.0f) {
							const float dx = bound.center.x - a_sphere[0], dy = bound.center.y - a_sphere[1], dz = bound.center.z - a_sphere[2];
							const float reach = a_sphere[3] + bound.radius;
							inLocal = dx * dx + dy * dy + dz * dz <= reach * reach;
						}
					});
				if (inSun || inLocal)
					std::atomic_ref<std::uint32_t>(Engine::At<std::uint32_t>(property, kPropertyStamp)).store(counter, std::memory_order_relaxed);
			}
		}
	}

	void PostDrawnSun(const Shadows::Sun::SunFrame& a_board)
	{
		auto boards = std::make_unique<DrawnSuns>();
		boards->push_back(PlanesOf(a_board));
		Drawn().Post(std::move(boards));
	}

	void RegisterActorRate(Api::InstallContext& a_context)
	{
		// After the fade writes. Nothing calls it without the entry ownership.
		a_context.RegisterOwnedRootsObserver({ .afterWrites = &UpdateActorRate });
	}
}
