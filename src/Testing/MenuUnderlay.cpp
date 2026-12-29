// CS_TEST_MENU_UNDERLAY: a plugin's draw under the main menu's movie. See MenuUnderlay.h.
#include "Testing/MenuUnderlay.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/ForeignCall.h"
#	include "Utils/Switches.h"

#	include <atomic>
#	include <cstdint>
#	include <string_view>

namespace Testing::MenuUnderlay
{
	namespace
	{
		using PostDisplayFn = void (*)(RE::IMenu*);

		struct UnderlayState
		{
			PostDisplayFn original = nullptr;
			bool made = false, failed = false;
			ID3D11VertexShader* vs = nullptr;  // made through the engine's device from outside CS: the side device's
			ID3D11PixelShader* ps = nullptr;
			std::atomic<std::uint64_t> draws{ 0 };
		} g_underlay;

		constexpr std::string_view kUnderlaySource = R"(
float4 VSMain(uint id : SV_VertexID) : SV_Position
{
	float2 uv = float2((id << 1) & 2, id & 2);
	return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 PSMain() : SV_Target
{
	return float4(1.0, 0.0, 1.0, 1.0);
}
)";

		/** @brief The engine's device and context, as other plugins take them: tripwire handles. */
		ID3D11Device* EngineDevice()
		{
			auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
			return renderer ? reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder) : nullptr;
		}

		ID3D11DeviceContext* EngineContext()
		{
			auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
			return renderer ? reinterpret_cast<ID3D11DeviceContext*>(renderer->GetRuntimeData().context) : nullptr;
		}

		bool MakeShaders()
		{
			auto* device = EngineDevice();
			if (!device)
				return false;
			std::string error;
			const auto vs = ForeignCall::CompileSource(kUnderlaySource, "MenuUnderlay.hlsl", "VSMain", "vs_5_0", error);
			const auto ps = ForeignCall::CompileSource(kUnderlaySource, "MenuUnderlay.hlsl", "PSMain", "ps_5_0", error);
			if (!vs || !ps) {
				logger::error("[TEST] menu underlay: the shaders did not compile");
				return false;
			}
			if (FAILED(ForeignCall::CreateShader(device, "CreateVertexShader", &g_underlay.vs, vs.get())) ||
				FAILED(ForeignCall::CreateShader(device, "CreatePixelShader", &g_underlay.ps, ps.get()))) {
				logger::error("[TEST] menu underlay: the shaders could not be made on the engine's device");
				return false;
			}
			return true;
		}

		/** @brief The full-screen magenta triangle, opaque, on whatever target the engine's context has bound. */
		void DrawUnderlay()
		{
			auto* context = EngineContext();
			if (!context)
				return;
			if (!ForeignCall::DrawTriangle(context, g_underlay.vs, g_underlay.ps, nullptr)) {
				logger::error("[TEST] menu underlay: a context method was not found in Tripwire's slot names");
				g_underlay.failed = true;
				return;
			}
			if (g_underlay.draws.fetch_add(1, std::memory_order_relaxed) == 0)
				logger::info("[TEST] menu underlay: first magenta draw under the main menu's movie");
		}

		/** @brief MainMenu::PostDisplay, reached through a stub in no module: the draw, then the menu's own display over it. */
		void PostDisplay(RE::IMenu* a_menu)
		{
			if (!g_underlay.made) {
				g_underlay.made = true;
				g_underlay.failed = !MakeShaders();
			}
			if (!g_underlay.failed)
				DrawUnderlay();
			g_underlay.original(a_menu);
		}
	}

	void Install()
	{
		if (!::Switches::On("CS_TEST_MENU_UNDERLAY") || REL::Module::IsVR())
			return;
		auto* stub = ForeignCall::Stub(reinterpret_cast<void*>(&PostDisplay));
		if (!stub) {
			logger::error("[TEST] menu underlay: no page for the hook's stub");
			return;
		}
		REL::Relocation<std::uintptr_t> vtable{ RE::VTABLE_MainMenu[0] };
		g_underlay.original = reinterpret_cast<PostDisplayFn>(vtable.write_vfunc(6, reinterpret_cast<std::uintptr_t>(stub)));
		logger::info("[TEST] menu underlay: MainMenu::PostDisplay hooked through a stub in no module; it draws magenta before the menu's movie");
	}
}

#else

namespace Testing::MenuUnderlay
{
	void Install() {}
}

#endif
