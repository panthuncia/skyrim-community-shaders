// The test command "foreigndepth": a draw another plugin would make, binding the engine's depth and colour. See ForeignDepth.h.
#include "Testing/ForeignDepth.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Globals.h"
#	include "RenderGraph/Native/Native.h"
#	include "EnginePorts/Tripwire/ForeignDraws/EngineMirrors.h"
#	include "EnginePorts/Tripwire/Tripwire.h"
#	include "Testing/ForeignCall.h"
#	include "Testing/Testing.h"

#	include <algorithm>
#	include <array>
#	include <cstring>
#	include <string_view>
#	include <unordered_map>

namespace Testing::ForeignDepth
{
	namespace
	{
		namespace Tripwire = RenderGraph::Engine::Tripwire;
		using Testing::ForeignCall::Foreign;

		struct State
		{
			std::uint32_t left = 0;
			bool made = false, failed = false;
			ID3D11VertexShader* vs = nullptr;  // the side device's (made through the engine's device from outside CS)
			ID3D11PixelShader* ps = nullptr;
			ID3D11BlendState* blend = nullptr;
			std::uint64_t draws = 0, copiesAtStart = 0;
		} g_state;

		constexpr std::string_view kSource = R"(
Texture2D<float> Depth : register(t0);
Texture2D<float4> Color : register(t1);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V VSMain(uint id : SV_VertexID)
{
	V o;
	float2 uv = float2((id << 1) & 2, id & 2);
	o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
	o.uv = uv;
	return o;
}
float4 PSMain(V i) : SV_Target
{
	uint w, h;
	if (i.uv.x < 0.25 && i.uv.y < 0.25) {
		Color.GetDimensions(w, h);
		return float4(saturate(Color.Load(int3(i.uv * 4.0 * float2(w, h), 0)).rgb), 1.0);
	}
	Depth.GetDimensions(w, h);
	float d = Depth.Load(int3(i.uv * float2(w, h), 0));
	return d > 0.0 && d < 0.99999 ? float4(0.0, 0.8, 0.0, 0.5) : float4(0.0, 0.0, 0.0, 0.0);
}
)";

		/**
		 * @brief The render target views another plugin makes of engine targets, as a loading-screen plugin makes one of the texture
		 * behind kFRAMEBUFFER's shader resource view: the texture from the view's GetResource, the view from the engine's device. A
		 * native target's handle wraps another handle, and the side device must get null for it (E_INVALIDARG), never a handle.
		 */
		void ProbeEngineViews()
		{
			// The engine's device, as plugins take it: a handle.
			auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
			auto* device = renderer ? reinterpret_cast<ID3D11Device*>(renderer->GetRuntimeData().forwarder) : nullptr;
			using CreateRTV = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_RENDER_TARGET_VIEW_DESC*, ID3D11RenderTargetView**);
			const auto createRTV = device ? Foreign<CreateRTV>(device, Tripwire::Kind::Device, "CreateRenderTargetView") : nullptr;
			if (!renderer || !createRTV)
				return;
			for (const auto target : { RE::RENDER_TARGETS::kFRAMEBUFFER, RE::RENDER_TARGETS::kMAIN }) {
				auto* view = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[target].SRV);
				winrt::com_ptr<ID3D11Resource> resource;
				if (view)
					view->GetResource(resource.put());
				const auto texture = resource.try_as<ID3D11Texture2D>();
				if (!texture)
					continue;
				winrt::com_ptr<ID3D11RenderTargetView> rtv;
				const HRESULT result = createRTV(device, texture.get(), nullptr, rtv.put());
				logger::info("[TEST] foreigndepth: another plugin's render target view of \"{}\": hr {:#x}, view {}", Tripwire::Describe(texture.get()).name,
					static_cast<std::uint32_t>(result), fmt::ptr(rtv.get()));
			}
		}

		/** @brief The shaders and the blend, made on the engine's device from outside CS, so they are the side device's. */
		bool Make()
		{
			auto* device = globals::d3d::device;
			if (!device)
				return false;
			std::string error;
			const auto vs = ForeignCall::CompileSource(kSource, "ForeignDepth.hlsl", "VSMain", "vs_5_0", error);
			const auto ps = ForeignCall::CompileSource(kSource, "ForeignDepth.hlsl", "PSMain", "ps_5_0", error);
			if (!vs || !ps) {
				logger::error("[TEST] foreigndepth: the shaders did not compile");
				return false;
			}
			D3D11_BLEND_DESC blend{};
			blend.RenderTarget[0] = { TRUE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
				D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL };
			if (FAILED(ForeignCall::CreateShader(device, "CreateVertexShader", &g_state.vs, vs.get())) ||
				FAILED(ForeignCall::CreateShader(device, "CreatePixelShader", &g_state.ps, ps.get())) ||
				FAILED(ForeignCall::CallCreate(device, "CreateBlendState", &g_state.blend, &blend))) {
				logger::error("[TEST] foreigndepth: the shaders or the blend could not be made on the engine's device");
				return false;
			}
			logger::info("[TEST] foreigndepth: shaders made on the engine's device from outside CS (vertex {}, pixel {}; handles: {}, {})", fmt::ptr(g_state.vs),
				fmt::ptr(g_state.ps), Tripwire::IsHandle(g_state.vs), Tripwire::IsHandle(g_state.ps));
			ProbeEngineViews();
			return true;
		}

		void Draw()
		{
			auto* context = globals::d3d::context;
			auto* renderer = RE::BSGraphics::Renderer::GetSingleton();
			if (!context || !renderer)
				return;
			auto* depth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].depthSRV);
			auto* color = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].SRV);
			// The list starts on the overlay target over its whole extent (ForeignDraws).
			ID3D11ShaderResourceView* views[] = { depth, color };
			ID3D11ShaderResourceView* none[] = { nullptr, nullptr };
			if (!ForeignCall::CallContext(context, "PSSetShaderResources", 0u, 2u, &views[0]) ||
				!ForeignCall::DrawTriangle(context, g_state.vs, g_state.ps, g_state.blend) ||
				!ForeignCall::CallContext(context, "PSSetShaderResources", 0u, 2u, &none[0])) {
				logger::error("[TEST] foreigndepth: a context method was not found in Tripwire's slot names");
				g_state.failed = true;
				return;
			}
			++g_state.draws;
		}
	}

	void Start(std::uint32_t a_updates)
	{
		g_state.left = a_updates;
		g_state.copiesAtStart = RenderGraph::Engine::Tripwire::ForeignDraws::EngineMirrors::Copies();
		logger::info("[TEST] foreigndepth: drawing with the engine's depth and colour for {} updates", a_updates);
	}

	void OnGameUpdate()
	{
		if (!g_state.left || g_state.failed)
			return;
		--g_state.left;
		if (!g_state.made) {
			g_state.made = true;
			g_state.failed = !Make();
			if (g_state.failed)
				return;
		}
		Draw();
	}

	bool Check(std::string& a_error)
	{
		const auto copies = RenderGraph::Engine::Tripwire::ForeignDraws::EngineMirrors::Copies() - g_state.copiesAtStart;
		logger::info("[TEST] foreigndepth: {} draws, {} engine texture copies for the side device", g_state.draws, copies);
		if (!g_state.draws)
			return Refuse(a_error, "foreigndepth drew nothing");
		if (RenderGraph::Engine::Native::Active() && !copies) {
			logger::error("[TEST] foreigndepth: the side device read no engine texture");
			return Refuse(a_error, "no engine texture copy for the side device");
		}
		return true;
	}
}

#else

namespace Testing::ForeignDepth
{
	void Start(std::uint32_t) {}
	void OnGameUpdate() {}
	bool Check(std::string&) { return true; }
}

#endif
