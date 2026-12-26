// The test runner's "plugin-texture" command: a diffuse texture another plugin makes itself, on the player's hair, as mods that recolour
// hair do. In native mode the texture goes to the side device, and the hair reads native's copy of it (SideTextures.h).
// Release builds (CS_RELEASE_PROFILE) have none of it.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "EnginePorts/Textures/SideTextures.h"
#	include "EnginePorts/Tripwire/EngineDevice.h"
#	include "Globals.h"
#	include "RenderGraph/Native/Native.h"
#	include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#	include "Testing/ForeignCall.h"

namespace Testing
{
	namespace
	{
		namespace Tripwire = RenderGraph::Engine::Tripwire;

		constexpr UINT kSize = 2048;  // as hair textures are
		constexpr UINT kMips = 12;

		// The main thread's. Never released: the hair keeps the texture until the game ends.
		ID3D11Texture2D* g_texture = nullptr;
		ID3D11RenderTargetView* g_target = nullptr;
		ID3D11ShaderResourceView* g_view = nullptr;
		std::atomic<std::uint32_t> g_writes{ 0 };  // "every": writes left, one per game update

		/** @brief The device's or the context's method, called as another plugin in native mode. */
		template <class Object, class Result, class... Args>
		Result Call(Object* a_object, Tripwire::Kind a_kind, std::string_view a_name, Result (STDMETHODCALLTYPE Object::*a_method)(Args...), std::type_identity_t<Args>... a_args)
		{
			if (!RenderGraph::Engine::Native::Active())
				return (a_object->*a_method)(a_args...);
			using Fn = Result(STDMETHODCALLTYPE*)(Object*, Args...);
			return ForeignCall::Foreign<Fn>(a_object, a_kind, a_name)(a_object, a_args...);
		}

		ID3D11Device* Device() { return RenderGraph::Engine::Native::Active() ? Tripwire::EngineDevice() : globals::d3d::device; }
		ID3D11DeviceContext* Context() { return RenderGraph::Engine::Native::Active() ? Tripwire::EngineContext() : globals::d3d::context; }

		/** @brief The whole texture in one colour: a clear of mip 0 recorded in the plugin's list, and mips made from it. */
		void Fill(std::uint32_t a_rgb)
		{
			const FLOAT colour[4]{ static_cast<float>(a_rgb >> 16 & 0xff) / 255.0f, static_cast<float>(a_rgb >> 8 & 0xff) / 255.0f, static_cast<float>(a_rgb & 0xff) / 255.0f, 1.0f };
			Call(Context(), Tripwire::Kind::DeviceContext, "ClearRenderTargetView", &ID3D11DeviceContext::ClearRenderTargetView, g_target, colour);
			Call(Context(), Tripwire::Kind::DeviceContext, "GenerateMips", &ID3D11DeviceContext::GenerateMips, g_view);
		}

		bool Make()
		{
			const D3D11_TEXTURE2D_DESC desc{ kSize, kSize, kMips, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
				D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS };
			return SUCCEEDED(Call(Device(), Tripwire::Kind::Device, "CreateTexture2D", &ID3D11Device::CreateTexture2D, &desc, nullptr, &g_texture)) &&
			       SUCCEEDED(Call(Device(), Tripwire::Kind::Device, "CreateRenderTargetView", &ID3D11Device::CreateRenderTargetView, g_texture, nullptr, &g_target)) &&
			       SUCCEEDED(Call(Device(), Tripwire::Kind::Device, "CreateShaderResourceView", &ID3D11Device::CreateShaderResourceView, g_texture, nullptr, &g_view));
		}

		/** @brief Puts the texture on every hair shape of the player and reports the materials. */
		std::uint32_t Dress()
		{
			auto* const player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
			auto* const root = player ? player->Get3D(false) : nullptr;
			const auto* const api = SceneRenderer::SceneWriter::Api();
			std::uint32_t dressed = 0;
			if (!root)
				return dressed;
			RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
				auto* const property = netimmerse_cast<RE::BSLightingShaderProperty*>(a_geometry->GetGeometryRuntimeData().shaderProperty.get());
				auto* const material = property ? static_cast<RE::BSLightingShaderMaterialBase*>(property->material) : nullptr;
				if (!material || material->GetFeature() != RE::BSShaderMaterial::Feature::kHairTint || !material->diffuseTexture || !material->diffuseTexture->rendererTexture)
					return RE::BSVisit::BSVisitControl::kContinue;
				// The view it replaces is not released: the test does not know who else holds it.
				g_view->AddRef();
				material->diffuseTexture->rendererTexture->resourceView = reinterpret_cast<decltype(material->diffuseTexture->rendererTexture->resourceView)>(g_view);
				if (api)
					api->NotifyWritten(property, SWF_FIELD_MATERIAL);
				++dressed;
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return dressed;
		}

		/** @brief <rrggbb>: made in that colour and put on the hair. again=<rrggbb>: only drawn again. every=<n>: drawn again in each of n updates. check: native has a copy. */
		bool Start(const std::string& a_arg, std::string& a_error)
		{
			if (a_arg == "check") {
				if (!RenderGraph::Engine::Native::Active() || (g_view && RenderGraph::Engine::SideTextures::Current(g_view)))
					return true;
				a_error = "native has no copy of the plugin's texture";
				return false;
			}
			if (a_arg.starts_with("every=")) {
				g_writes.store(static_cast<std::uint32_t>(std::strtoul(a_arg.c_str() + 6, nullptr, 10)), std::memory_order_relaxed);
				return true;
			}
			const bool again = a_arg.starts_with("again=");
			const auto digits = again ? a_arg.substr(6) : a_arg;
			if (digits.size() != 6 || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
				a_error = fmt::format("'{}' is not <rrggbb>, again=<rrggbb>, every=<n> or check", a_arg);
				return false;
			}
			AddTask([again, rgb = static_cast<std::uint32_t>(std::strtoul(digits.c_str(), nullptr, 16))] {
				if (!g_view && (again || !Make())) {
					logger::error("[TEST] plugin-texture: there is no texture");
					return;
				}
				Fill(rgb);
				if (again)
					logger::info("[TEST] plugin-texture: drawn again in {:06X}", rgb);
				else
					logger::info("[TEST] plugin-texture: {:06X} on {} hair shapes", rgb, Dress());
			});
			return true;
		}
	}

	void TickPluginTexture()
	{
		if (!g_writes.load(std::memory_order_relaxed))
			return;
		AddTask([] {
			// Ends in green, so a shot shows whether the last write arrived.
			if (const auto left = g_writes.load(std::memory_order_relaxed); left && g_view) {
				Fill(left == 1 ? 0x20E020 : left * 0x10307);
				g_writes.store(left - 1, std::memory_order_relaxed);
			}
		});
	}

	void RegisterPluginTextureCommand()
	{
		RegisterCommand("plugin-texture", Start);
	}
}

#endif
