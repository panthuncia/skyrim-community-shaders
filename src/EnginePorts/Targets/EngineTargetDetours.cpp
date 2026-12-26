/**
* @brief The engine's side of the set (EngineTargets.h): the four create detours and their install, and the end of the engine's set.
*/
#include "EnginePorts/Targets/EngineTargetSetInternal.h"

namespace RenderGraph::Engine::Targets
{
	namespace
	{
		// --- The create detours ---

		/** @brief The engine's fields hold the set's handles for the session, and a window resize goes through Resize, so nothing makes a target again. */
		[[noreturn]] void MadeAgain(const std::string& a_name)
		{
			RenderGraph::Fatal("engine targets", fmt::format("{} was made again after the set was declared", a_name));
		}

		struct CreateRenderTarget
		{
			static void thunk(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_target, const char* a_name, RenderTargetProperties* a_properties)
			{
				if (g_probe) {
					if (a_properties && a_target < kColourSlots)
						g_probe->colours[a_target] = { a_properties->width, a_properties->height };
					return;
				}
				if (!a_properties || a_target >= kColourSlots) {
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				auto& record = Set().colours[a_target];
				if (!g_declared.load(std::memory_order_acquire)) {
					// The first set, made with D3D11 before the graph exists. DeclareSet takes it over.
					record.props = *a_properties;
					record.known = true;
					record.made = true;
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				MadeAgain(ColourName(a_target));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct CreateDepthStencilTarget
		{
			static void thunk(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_target, const char* a_name, DepthStencilTargetProperties* a_properties)
			{
				if (g_probe) {
					if (a_properties && a_target < kDepthSlots)
						g_probe->depths[a_target] = { a_properties->width, a_properties->height };
					return;
				}
				if (!a_properties || a_target >= kDepthSlots) {
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				auto& record = Set().depths[a_target];
				if (!g_declared.load(std::memory_order_acquire)) {
					record.props = *a_properties;
					record.known = true;
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				MadeAgain(DepthName(a_target));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct CreateCubeMapRenderTarget
		{
			static void thunk(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_target, const char* a_name, CubeMapRenderTargetProperties* a_properties)
			{
				// The cubemap's size does not follow the screen.
				if (g_probe)
					return;
				if (!a_properties || a_target >= kCubeSlots) {
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				auto& record = Set().cubes[a_target];
				if (!g_declared.load(std::memory_order_acquire)) {
					record.props = *a_properties;
					record.known = true;
					func(a_renderer, a_target, a_name, a_properties);
					return;
				}
				MadeAgain(CubeName(a_target));
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		// 3D targets are made when volumetric lighting first renders, inside a frame. The set declared them at setup, so this
		// only checks the engine's arguments and fills the fields.
		struct Create3DRenderTarget
		{
			static void thunk(RE::BSGraphics::Renderer* a_renderer, std::uint32_t a_target, const char* a_name, std::uint32_t a_width, std::uint32_t a_height,
				std::uint32_t a_depth, std::int32_t a_usage, std::uint32_t a_format)
			{
				// Dynamic and staging variants are CPU-visible, which an exported image is not.
				if (a_target >= kVolumeSlots || a_usage != D3D11_USAGE_DEFAULT || !g_declared.load(std::memory_order_acquire)) {
					func(a_renderer, a_target, a_name, a_width, a_height, a_depth, a_usage, a_format);
					return;
				}
				auto& record = Set().volumes[a_target];
				const auto name = VolumeName(a_target);
				const Shape asked{ a_width, a_height, a_depth, 1, static_cast<DXGI_FORMAT>(a_format), D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, false,
					false, true };
				if (!record.known) {
					if (!UnbackedVolume(a_target))
						RenderGraph::Fatal("engine targets", fmt::format("the engine made the 3D target {} ({}x{}x{}, format {}), which the set did not declare{}", name, a_width, a_height, a_depth,
																 a_format, a_target == kNoiseVolume ? " (the noise volume's INI size iVolumetricLightingNoiseTexture*:Display was not readable at setup)" : ""));
					MakeUnbackedVolume(a_target, asked);
					logger::info("[ORG] engine target set: {} has no memory ({}x{}x{}): {}", name, a_width, a_height, a_depth, kUnbackedVolume);
				} else if (!(record.shape == asked) && UnbackedVolume(a_target)) {
					// A new volumetric lighting quality makes the volume again at another size. It has no memory and nothing draws
					// through it (the port's VolumetricLighting::Volume follows the setting), so its handles stay.
					logger::info("[ORG] engine target set: {} made again at {}x{}x{}; it has no memory, so its handles stay", name, a_width, a_height, a_depth);
				} else if (!(record.shape == asked)) {
					RenderGraph::Fatal("engine targets", fmt::format("the engine made the 3D target {} as {}x{}x{} format {}, but it is declared as {}x{}x{} format {}", name, a_width, a_height, a_depth,
															 a_format, record.shape.width, record.shape.height, record.shape.depthOrSlices, static_cast<std::uint32_t>(record.shape.format)));
				}
				FillVolume(a_target);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	void Install()
	{
		logger::info("[ORG] engine target set: hooking the render target creation functions");
		stl::detour_thunk<CreateRenderTarget>(REL::RelocationID(75467, 77253));
		stl::detour_thunk<CreateDepthStencilTarget>(REL::RelocationID(75469, 77255));
		stl::detour_thunk<Create3DRenderTarget>(REL::RelocationID(75470, 77256));
		stl::detour_thunk<CreateCubeMapRenderTarget>(REL::RelocationID(75471, 77257));
	}

	void OnEngineSet()
	{
		// The variables from the engine's own fields. DeclareSet writes the table.
		RaiseFromFields();
	}
}
