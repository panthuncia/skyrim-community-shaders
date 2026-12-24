#include "Features/DrawcallLimitFix/Features/MenuViews/PluginMapScenes.h"

#include "EnginePorts/Flush/Flush.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/Tripwire/ForeignDraws.h"
#include "EnginePorts/Tripwire/PluginGaps.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuScenes.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/Native.h"
#include "Snapshot/EngineReads.h"

#include <array>
#include <atomic>
#include <cstddef>

namespace DCLF::Features::MenuViews::PluginMapScenes
{
	namespace
	{
		namespace Tripwire = ::RenderGraph::Engine::Tripwire;

		// LocalMapRenderer's camera and accumulator, which one submit of its scene names.
		constexpr std::ptrdiff_t kCamera = 0x302b8, kAccumulator = 0x302c8;

		/** @brief The live LocalMapRenderers: the map menu's, and one for each plugin that made a local map of its own. */
		constexpr std::size_t kRenderers = 16;
		std::array<std::atomic<const std::byte*>, kRenderers> g_renderers{};

		/** @brief The renderer whose scene a plugin submits now, until the plugin runs ISLocalMap for it. */
		std::atomic<const void*> g_open{ nullptr };

		void RemoveRenderer(const void* a_renderer)
		{
			for (auto& slot : g_renderers) {
				const auto* made = static_cast<const std::byte*>(a_renderer);
				slot.compare_exchange_strong(made, nullptr, std::memory_order_acq_rel);
			}
			g_open.compare_exchange_strong(a_renderer, nullptr, std::memory_order_acq_rel);
		}

		void AddRenderer(const void* a_renderer)
		{
			RemoveRenderer(a_renderer);
			for (auto& slot : g_renderers) {
				const std::byte* none = nullptr;
				if (slot.compare_exchange_strong(none, static_cast<const std::byte*>(a_renderer), std::memory_order_acq_rel))
					return;
			}
			logger::warn("[DCLF] local map: more than {} local maps are alive; a plugin's scene with this one is not drawn", kRenderers);
		}

		/** @brief LocalMapRenderer's constructor (SE 16092, AE 16333). */
		struct MakeRenderer
		{
			static void* thunk(void* a_renderer)
			{
				auto* const made = func(a_renderer);
				AddRenderer(a_renderer);
				return made;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/** @brief LocalMapRenderer's destructor (SE 16093, AE 16334). */
		struct EndRenderer
		{
			static void thunk(void* a_renderer)
			{
				RemoveRenderer(a_renderer);
				func(a_renderer);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		const void* RendererOf(const void* a_camera, const void* a_accumulator)
		{
			CS_ENGINE_READ_MARK(Scene, CapturePoint);
			if (!a_camera || !a_accumulator)
				return nullptr;
			const auto at = [](const std::byte* a_renderer, std::ptrdiff_t a_offset) { return *reinterpret_cast<const void* const*>(a_renderer + a_offset); };
			for (const auto& slot : g_renderers) {
				const auto* renderer = slot.load(std::memory_order_acquire);
				if (renderer && at(renderer, kCamera) == a_camera && at(renderer, kAccumulator) == a_accumulator)
					return renderer;
			}
			return nullptr;
		}

		bool IsPlugins(const void* a_caller)
		{
			const auto* caller = Tripwire::ForeignDraws::JudgedCaller(a_caller);
			return !Tripwire::IsGameCode(caller) && !Tripwire::IsOwnCode(caller);
		}

		/** @brief The passes the plugin's culling put into its accumulator. The engine's render of the accumulator would have used them up. */
		void DropPasses(RE::BSShaderAccumulator& a_accumulator)
		{
			auto* batch = a_accumulator.GetRuntimeData().batchRenderer;
			if (!batch)
				return;
			const auto drop = [](RE::BSBatchRenderer::GeometryGroup* a_group) {
				if (!a_group)
					return;
				if (a_group->flags & 1)
					a_group->passList = {};
				else if (a_group->batchRenderer)
					a_group->batchRenderer->ClearAllRenderPasses();
				a_group->count = 0;
			};
			batch->ClearAllRenderPasses();
			for (auto* group : batch->geometryGroups)
				drop(group);
			drop(batch->GetAlphaGroup());
		}

		/** @brief Whether the plugin asked for a clear of its first target, which its next draw would have made. The clears are taken back: CS's map has its own. */
		bool TakeClears()
		{
			using Mode = RE::BSGraphics::SetRenderTargetMode;
			auto& shadow = globals::game::shadowState->GetRuntimeData();  // engine-read: the target modes the plugin set in this call
			const bool cleared = shadow.setRenderTargetMode[0] == Mode::SRTM_CLEAR;
			if (cleared)
				shadow.setRenderTargetMode[0] = Mode::SRTM_NO_CLEAR;
			if (shadow.setDepthStencilMode == Mode::SRTM_CLEAR)
				shadow.setDepthStencilMode = Mode::SRTM_NO_CLEAR;
			return cleared;
		}

		/** @brief Renderer::SubmitAccumulator, before the engine's code. True when the submit was a plugin's local map and is done. */
		bool TakeSubmit(const void* a_caller, void* a_camera, void* a_accumulator)
		{
			if (!::RenderGraph::Engine::Native::Active() || !IsPlugins(a_caller))
				return false;
			if (!::FrameAnchors::IsMainThread() && !::FrameAnchors::IsRenderOwner()) {
				Tripwire::PluginGaps::Note(a_caller, "Renderer", "SubmitAccumulator", "on a thread that may not read the scene, so nothing is drawn");
				return false;
			}
			const auto* renderer = RendererOf(a_camera, a_accumulator);
			if (!renderer)
				return false;
			// A scene starts with the target's clear. A submit without one adds the fog of war to the scene before it, whose request has it already.
			const bool starts = TakeClears();
			if (g_open.exchange(renderer, std::memory_order_acq_rel) != renderer || starts)
				Scenes::Native::RequestLocalMap(renderer);
			// What the engine's submit leaves behind for the plugin's next culling.
			auto& accumulator = *static_cast<RE::BSShaderAccumulator*>(a_accumulator);  // lifetime-ok: the call's argument, which its caller holds
			RE::BSShaderAccumulator::SetCurrentAccumulator(&accumulator);
			RE::BSShaderManager::SetRenderMode(accumulator.GetRuntimeData().renderMode);
			DropPasses(accumulator);
			static std::atomic_flag s_logged;
			if (!s_logged.test_and_set())
				logger::info("[DCLF] local map: {} submits a local map scene of its own; Community Shaders draws the map for it", Tripwire::ModuleNameAt(a_caller));
			return true;
		}

		/** @brief ImageSpaceManager::RenderEffect for ISLocalMap, before the engine's code. True for the last step of a scene TakeSubmit took. */
		bool TakeEffect(const void* a_caller)
		{
			return g_open.load(std::memory_order_acquire) && IsPlugins(a_caller) && g_open.exchange(nullptr, std::memory_order_acq_rel);
		}
	}

	void Install()
	{
		stl::detour_thunk<MakeRenderer>(REL::RelocationID(16092, 16333));
		stl::detour_thunk<EndRenderer>(REL::RelocationID(16093, 16334));
		if (!MakeRenderer::func.address() || !EndRenderer::func.address())
			::RenderGraph::Fatal("menu views", "a detour of the local map renderer's constructor or destructor did not attach");
		::RenderGraph::Engine::Flush::SetForeignSubmit(&TakeSubmit);
		::RenderGraph::Engine::ImageSpace::SetForeignLocalMap(&TakeEffect);
	}
}
