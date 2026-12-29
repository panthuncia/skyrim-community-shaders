
#include "RenderGraph/Native/WorldPass.h"

#include "Deferred.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "RenderGraph/Native/EngineAccess.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/RenderScene.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"

namespace RenderGraph::Engine::Native::WorldPass
{
	namespace
	{
		using T = RE::RENDER_TARGETS;
		constexpr auto kMain = static_cast<std::int32_t>(T::kMAIN);
		constexpr auto kMotion = static_cast<std::int32_t>(T::kMOTION_VECTOR);
		constexpr auto kMainDepth = static_cast<std::int32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN);
		constexpr std::uint32_t kTest = 1, kTestWrite = 3;  // the engine's depth modes

		thread_local bool inRenderWorld = false;
		thread_local bool inRenderDepth = false;
		thread_local bool shiftWindow = false;
		bool rawWater = false;
		std::int32_t taaForm = 0;
		thread_local bool inScope = false;
		thread_local Point current = Point::Count;
		thread_local State state;

		State Base(std::uint32_t a_depthMode)
		{
			State s;
			s.depth = kMainDepth;
			s.depthMode = a_depthMode;
			return s;
		}

		/** @brief As the engine's resolve functions leave it at a_point. */
		State Of(Point a_point)
		{
			switch (a_point) {
			case Point::SkyBatch:
				{
					// In CS's deferred pass, whose G-buffer starts at slot 2. The pre-resolve turns the alpha test on (reference 128/255).
					auto s = Base(kTestWrite);
					s.colours = { kMain, kMotion, static_cast<std::int32_t>(NORMALROUGHNESS) };
					s.alphaTest = true;
					return s;
				}
			case Point::WaterMask:
				{
					// The water mask is drawn into kMOTION_VECTOR's slot.
					auto s = Base(kTestWrite);
					s.colours = { NormalsTarget(), kMotion, -1 };
					s.shifted = true;
					return s;
				}
			case Point::WaterSurface:
				{
					auto s = Base(kTest);
					s.colours = { kMain, -1, -1 };
					s.shifted = true;
					return s;
				}
			case Point::SunQuery:
				{
					auto s = Base(kTestWrite);
					s.colours = { kMain, -1, -1 };
					return s;
				}
			case Point::SunGlare:
				{
					// The post-resolve's last batch.
					auto s = Base(kTest);
					s.colours = { kMain, -1, -1 };
					return s;
				}
			default:
				return {};
			}
		}
	}

	Scope::Scope(Point a_point) :
		previous(current)
	{
		if (!inRenderWorld)
			return;
		set = true;
		inScope = true;
		current = a_point;
		state = Of(a_point);
	}

	Scope::~Scope()
	{
		if (!set)
			return;
		current = previous;
		inScope = current != Point::Count;
		if (inScope)
			state = Of(current);
	}

	const State* Current()
	{
		return inScope ? &state : nullptr;
	}

	std::int32_t NormalsTarget()
	{
		// The render half reads no engine state, so native's driver took it in its game half.
		if (const auto& prepared = Scene::Current(); prepared.valid)
			return prepared.normalsTarget;
		return EngineNormalsTarget();
	}

	std::int32_t EngineNormalsTarget()
	{
		// ImageSpaceManager+0x1c0 is the reflections pass, whose swap target alternates with the frame counter; +0x10 is whether it runs.
		static REL::Relocation<const std::uint32_t*> frameCounter{ REL::RelocationID(525008, 411489) };
		auto* manager = RE::ImageSpaceManager::GetSingleton();
		const auto reflections = manager ? *reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(manager) + 0x1c0) : 0;
		const bool ssr = reflections && *reinterpret_cast<const bool*>(reflections + 0x10);
		return NormalsTargetOf(ssr, *frameCounter.get());
	}

	bool InRenderWorld()
	{
		return inRenderWorld;
	}

	std::array<RE::RENDER_TARGET, 4> ForwardTargets()
	{
		return { T::kMAIN, T::kMOTION_VECTOR, static_cast<RE::RENDER_TARGET>(NormalsTarget()), T::kNONE };
	}

	namespace
	{
		using Access::Global;

		/**
		 * @brief The depth shift's test (SE 100407 / AE 107125) and the maximum it sets. Game thread. Freezing menus' snapshots take it too:
		 * the frame
		 * that captures their background draws the world, and without it DCLF would get an unshifted depth range until a revision adopts.
		 */
		void CaptureBlock(Snapshot::Builder& a_builder)
		{
			const auto kind = a_builder.Built().kind;
			if (kind != Snapshot::FrameKind::World && kind != Snapshot::FrameKind::MenuOverWorld)
				return;
			Block block;
			const bool mapMenu = Global<bool>(528005, 414950);  // the local map open
			const bool flag = Global<bool>(528095, 415040);     // the shift needs this one off without the map
			const auto* sceneGraph = Global<const void*>(528087, 415032);
			const bool toggle = Global<bool>(513435, 391260);  // ToggleDepthShift
			block.depthShift = (mapMenu || !flag) && sceneGraph && toggle;
			block.shiftedMax = (std::min)(1.0f, Global<float>(304859, 254902));
			if (block.depthShift) {
				// SceneGraph::GetFarDistance and GetNearDistance.
				using Distance = float (*)(const void*);
				const auto* vtable = *static_cast<const std::uintptr_t* const*>(sceneGraph);
				block.farDistance = reinterpret_cast<Distance>(vtable[0x1f0 / 8])(sceneGraph);
				block.nearDistance = reinterpret_cast<Distance>(vtable[0x1f8 / 8])(sceneGraph);
				block.shiftScale = Global<float>(304860, 254903);
			}
			a_builder.Set(block);
		}
	}

	void InstallCapture()
	{
		Snapshot::RegisterCapture(&CaptureBlock);
	}

	std::array<float, 2> DepthRange(bool a_shifted)
	{
		const auto* block = Snapshot::CurrentBlock<Block>();
		return { 0.0f, a_shifted && block && block->depthShift ? block->shiftedMax : 1.0f };
	}

	std::array<float, 2> CameraPlanes(bool a_shifted)
	{
		const auto& snapshot = Snapshot::Current();
		if (!snapshot)
			return { 0.0f, 0.0f };
		const auto* block = snapshot->Block<Block>();
		if (a_shifted && block && block->depthShift) {
			// The operations are in the engine's order.
			const float n = block->nearDistance, f = block->farDistance;
			return { n, (n * f) / ((n - f) * block->shiftScale + f) };
		}
		const auto& frustum = Snapshot::FrameCamera::View().frustum;
		return { frustum.fNear, frustum.fFar };
	}

	bool WaterBlendRuns(std::uint32_t a_flags)
	{
		// TAA's form is CS's (SetTaaForm): 1 after the water mask point.
		const auto& frame = Scene::Current();
		if (!frame.valid || frame.taaWaterHistory || taaForm != 1)
			return false;
		if ((a_flags & 0x280) || (a_flags & 10))
			return false;
		// 1 or 2 under water. At 1 the blend runs only with the drawn camera above the water.
		const auto underwater = Underwater();
		if (underwater == 2)
			return false;
		if (underwater == 1) {
			const auto& drawn = Snapshot::FrameCamera::View();
			if (!drawn.valid || drawn.position.z <= frame.waterHeight)
				return false;
		}
		return !frame.localMapPasses;
	}

	std::int32_t Underwater()
	{
		const auto* inputs = ImageSpace::SnapshotInputs();
		return inputs && inputs->read ? inputs->underwater : 0;
	}

	ShiftWindow::ShiftWindow() { shiftWindow = true; }
	ShiftWindow::~ShiftWindow() { shiftWindow = false; }

	bool InShiftWindow()
	{
		return shiftWindow;
	}

	std::optional<std::array<float, 2>> CurrentCameraPlanes()
	{
		if (!inRenderWorld)
			return std::nullopt;
		return CameraPlanes(shiftWindow);
	}

	void SetRawWater(bool a_raw)
	{
		rawWater = a_raw;
	}

	void SetTaaForm(std::int32_t a_form)
	{
		taaForm = a_form;
	}

	bool RawWater()
	{
		return rawWater;
	}

	bool InRenderDepth()
	{
		return inRenderDepth;
	}

	RenderDepthScope::RenderDepthScope() { inRenderDepth = true; }
	RenderDepthScope::~RenderDepthScope() { inRenderDepth = false; }

	RenderWorldScope::RenderWorldScope() { inRenderWorld = true; }
	RenderWorldScope::~RenderWorldScope() { inRenderWorld = false; }
}
