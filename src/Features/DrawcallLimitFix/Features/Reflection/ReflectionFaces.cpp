
#include "Features/DrawcallLimitFix/Features/Reflection/ReflectionFaces.h"
#include "Features/DrawcallLimitFix/Features/Reflection/ReflectionView.h"
#include "Features/DrawcallLimitFix/Features/Sky/Sky.h"
#include "RenderGraph/Native/WaterEffects.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/HookSites.h"
#include "SceneRenderer/EngineAccess/RenderThreadBudget.h"
#include "SceneRenderer/Render/LoadHold.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "Snapshot/EngineReads.h"
#include "Utils/Zones.h"

#include "Deferred.h"
#include "EnginePorts/Targets/EngineTargetSet.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"

#include <array>
#include <cstring>
#include <utility>

namespace DCLF::Features::Reflection::ReflectionFaces
{
	static_assert(kLodRoots == Api::ViewRootBit(Api::ViewRoot::LodLandAndObjects) && kTreeRoot == Api::ViewRootBit(Api::ViewRoot::LodTrees),
		"ReflectionFaces' root bits are Api::ViewRootBit's");

	namespace
	{
		namespace Address
		{
			inline constexpr Engine::Offset kUpdateCall{ { 32174, 0xc1c }, { 31383, 0x8a0 } };  // TESWaterReflections::Update's call
			// AE has a function for them (AE 32258). SE calls the shared array append (SE 15623), so AddLodRoot's first argument is the array there.
			inline constexpr std::array<Engine::Offset, 3> kAddRootCalls{ { { { 32160, 0x29d }, { 31373, 0x28e } }, { { 32160, 0x2b6 }, { 31373, 0x2ae } }, { { 32160, 0x2cf }, { 31373, 0x2ce } } } };
		}

		// Set at install, then render thread only.
		FaceOriented faceOriented = nullptr;
		RootStatesOf rootStates = nullptr;
		// The running or last update's (AddLodRoot). Game thread.
		std::uint32_t updateLodRoots = 0;
		// Render thread.
		std::uint32_t faceLodRoots = kReflectAll;

		struct FaceStats
		{
			std::uint32_t drawn = 0, noSky = 0, left = 0, submitFailed = 0;
			std::string leftWhy;  // the last reason a face was not drawn
		};
		FaceStats faceStats;

		/**
		 * @brief BSCubeMapCamera::SetFace's world rotations (AE 107563, SE 100722), by rows. The columns are the view direction, up and right in
		 * D3D's cube map order (+X, -X, +Y, -Y, +Z, -Z).
		 */
		constexpr std::array<std::array<float, 9>, 6> kFaceRotations{ {
			{ 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f },
			{ -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f },
			{ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f },
			{ 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f },
			{ 0.0f, 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f },
		} };

		/** @brief As TESWaterReflections::Update placed the cube camera. */
		struct CubeView
		{
			RE::NiPoint3 translate;
			float scale = 1.0f;
			RE::NiFrustum frustum;
			std::array<float, 4> port{};  // NiRect<float>: left, right, top, bottom
		};

		std::array<std::uint32_t, 2> CubeSize()
		{
			const auto shape = ::RenderGraph::Engine::Targets::AdoptedShape(::RenderGraph::Engine::Targets::Cubemap(RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS));
			return { shape.width, shape.height };
		}

		/** @brief Uses the camera's local translate: its world transform follows only at the engine's SetFace. */
		Sky::FaceView FaceViewOf(const CubeView& a_cube, std::uint32_t a_face, const std::array<std::uint32_t, 2>& a_size, ShadowCameras::Camera& a_camera)
		{
			Sky::FaceView view;
			view.face = a_face;
			const auto& rotation = kFaceRotations[a_face];
			for (std::uint32_t r = 0; r < 3; ++r)
				for (std::uint32_t c = 0; c < 3; ++c)
					view.world.rotate.entry[r][c] = rotation[r * 3 + c];
			view.world.translate = a_cube.translate;
			view.world.scale = a_cube.scale;
			view.frustum = a_cube.frustum;
			ShadowCameras::CameraMatrices(view.world, view.frustum, a_cube.port, a_camera);
			view.view = a_camera.view;
			view.proj = a_camera.proj;
			view.viewProj = a_camera.viewProj;
			view.eye = view.world.translate;
			view.rect = ShadowCameras::Viewport(a_cube.port, a_size[0], a_size[1]);
			return view;
		}

		/** @brief At TESWaterSystem::Update's call. */
		struct Update
		{
			static void thunk(void* a_reflection)
			{
				updateLodRoots = 0;
				func(a_reflection);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief The update calls it only when the root's bReflectLOD* setting is on. */
		template <std::uint32_t Root>
		struct AddLodRoot
		{
			static void thunk(void* a_camera, void* a_root)
			{
				updateLodRoots |= Root;
				func(a_camera, a_root);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		void ClearFace(std::uint32_t a_face, const std::array<float, 4>& a_colour)
		{
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			auto* view = renderer ? REX::W32::AsReal(renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS].cubeSideRTV[a_face]) : nullptr;
			if (view && globals::d3d::context)
				globals::d3d::context->ClearRenderTargetView(::RenderGraph::Engine::Tripwire::Unwrap(view), a_colour.data());
		}

		Family::RefusalLog& Refusals()
		{
			static Family::RefusalLog log("[DCLF] reflection faces: a face is not drawn");
			return log;
		}

		/**
		 * @brief Draws a face's sky, then DCLF's LOD camera after CS's reflection prepasses (Deferred). A face without a sky is cleared to a_clear and
		 * holds only its LOD: with a_noSky (bReflectSky off), and where the sky shows nothing, as in an interior. False, reported, when not drawn.
		 */
		bool DrawFace(const CubeView& a_camera, std::uint32_t a_face, const std::array<float, 4>& a_clear, bool a_noSky)
		{
			DCLF_ZONE("CS.DCLF.Reflection.NativeFaces");
			ShadowCameras::Camera camera;
			const auto view = FaceViewOf(a_camera, a_face, CubeSize(), camera);
			std::shared_ptr<Sky::Run> run;
			if (!a_noSky) {
				std::string why;
				Family::PassResult result;
				run = Sky::PrepareFace(view, result, why);
				if (!run) {
					++faceStats.left;
					Refusals().Report(result, fmt::format("face {}", a_face), why);
					faceStats.leftWhy = std::move(why);
					return false;
				}
			}
			const bool cleared = !run || run->draws.empty();
			// A frame may hold several updates, but the prepasses' graph clients run only at the frame's first.
			static std::uint32_t preparedFrame = UINT32_MAX;
			static Sky::FaceInputs inputs;
			const auto frame = Family::RenderFrame();
			const bool first = std::exchange(preparedFrame, frame) != frame;
			globals::deferred->BeginReflectionFace(first);
			if (first)
				inputs = Sky::ReadFaceInputs();
			if (cleared)
				ClearFace(a_face, a_clear);
			else if (!Sky::SubmitFace(std::move(run), inputs))
				++faceStats.submitFailed;
			faceOriented(camera, a_face, true);
			globals::deferred->EndReflectionFace();
			++faceStats.drawn;
			faceStats.noSky += cleared ? 1u : 0u;
			return true;
		}
	}

	namespace
	{
		bool Known()
		{
			using namespace Address;
			for (const auto& offset : { kUpdateCall, kAddRootCalls[0], kAddRootCalls[1], kAddRootCalls[2] })
				if (!offset.Known())
					return false;
			return true;
		}
	}

	void Preflight()
	{
		using namespace Address;
		if (!Known())
			return;
		const auto base = REL::Module::get().base();
		HookSites::RequireCall("the water reflection's update call", base + kUpdateCall);
		for (const auto& site : kAddRootCalls)
			HookSites::RequireCall("the water reflection's LOD add-root calls", base + site);
	}

	void Install()
	{
		using namespace Address;
		const auto base = REL::Module::get().base();
		if (!Known()) {
			logger::warn("[DCLF] reflection update hooks not installed: this runtime lacks their addresses");
			return;
		}
		stl::write_thunk_call<Update>(base + kUpdateCall);
		// LOD land AE 402324, LOD objects AE 402325, LOD trees AE 402321.
		stl::write_thunk_call<AddLodRoot<kReflectLand>>(base + kAddRootCalls[0]);
		stl::write_thunk_call<AddLodRoot<kReflectObjects>>(base + kAddRootCalls[1]);
		stl::write_thunk_call<AddLodRoot<kReflectTrees>>(base + kAddRootCalls[2]);
		logger::info("[DCLF] reflection hooks installed: the update and its LOD add-roots");
	}

	void SetFaceOriented(FaceOriented a_callback) { faceOriented = a_callback; }
	void SetRootStates(RootStatesOf a_callback) { rootStates = a_callback; }
	std::uint32_t UpdateLodRoots() { return updateLodRoots; }
	std::uint32_t FaceLodRoots() { return faceLodRoots; }

	std::array<float, 4> FaceClearColour()
	{
		// TESWaterReflections::Update (AE 32160 +0x2E8) sets it as the clear colour, but CS's water update skips that call.
		std::array<float, 4> colour{};
		const auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky);
		const auto* state = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState);
		if (!sky || !state)
			return colour;
		const auto& lower = sky->skyColor[RE::TESWeather::ColorTypes::kSkyLower];
		colour = { lower.red * state->invFrameBufferRange, lower.green * state->invFrameBufferRange, lower.blue * state->invFrameBufferRange, 0.0f };
		return colour;
	}

	void UpdateReflection(RE::TESWaterReflections* a_reflection)
	{
		updateLodRoots = 0;
		a_reflection->UpdateActor();
	}

	void ReleaseRoots(RE::NiCamera* a_camera)
	{
		auto& roots = *reinterpret_cast<RE::BSTArray<RE::NiPointer<RE::NiAVObject>>*>(reinterpret_cast<std::byte*>(a_camera) + 0x188);
		roots.clear();
	}

	DrawnFaces DrawRecorded(std::span<const ::RenderGraph::Engine::Native::WaterEffects::Face> a_faces)
	{
		// DCLF cannot draw every LOD root before the load's first publications.
		const auto [owned, waiting, failed] = rootStates();
		DrawnFaces result;
		for (const auto& face : a_faces) {
			const CubeView view{ .translate = face.translate, .scale = face.scale, .frustum = face.frustum, .port = face.port };
			faceLodRoots = face.lodRoots;
			if (!face.plain && !face.noSky) {
				++faceStats.left;
				faceStats.leftWhy = "a face with silhouettes, which CS does not draw";
				Refusals().Report(fmt::format("face {}", face.face), faceStats.leftWhy);
				result.refused |= 1u << face.face;
				continue;
			}
			if (owned != (kLodRoots | kTreeRoot)) {
				++faceStats.left;
				faceStats.leftWhy = fmt::format("DCLF cannot draw its LOD roots yet (it can draw {:#x})", owned);
				// The face keeps its last picture. A load's hold waits for it, unless what is missing cannot be built. Outside a hold it is an error,
				// unless what is missing is still building.
				const std::uint32_t missing = (kLodRoots | kTreeRoot) & ~owned;
				if (missing & ~(LoadHold::Active() ? failed : waiting))
					LoadHold::NoteUndrawable(LoadHold::View::Reflection, fmt::format("reflection face {}: {}", face.face, faceStats.leftWhy));
				// The view's coverage starts from the targets it learns here.
				ShadowCameras::Camera camera;
				(void)FaceViewOf(view, face.face, CubeSize(), camera);
				faceOriented(camera, face.face, false);
				continue;
			}
			if (DrawFace(view, face.face, face.clear, face.noSky))
				result.drawn |= 1u << face.face;
		}
		return result;
	}

	std::string TakeReport()
	{
		const auto s = std::exchange(faceStats, {});
		return fmt::format("[DCLF] reflection faces: {} drawn ({} without the sky), {} sky submits failed{}, {} not drawn{}\n", s.drawn, s.noSky, s.submitFailed,
			s.submitFailed ? " <- FAILED" : "", s.left, s.leftWhy.empty() ? std::string() : fmt::format(" (last: {})", s.leftWhy));
	}
}
