// The test runner's "plugin-texture" command: a diffuse texture another plugin makes itself, on the player's hair, as mods that recolour
// hair do. The texture goes to the side device, and the hair reads native's copy of it (SideTextures.h). It can be of other formats and
// shapes, a game file, or a plugin's view of one. Not in Release builds.
#include "Testing/Internal.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "EnginePorts/Textures/GpuTextures.h"
#	include "EnginePorts/Textures/ReadableFormat.h"
#	include "EnginePorts/Textures/SideTextures.h"
#	include "EnginePorts/Tripwire/EngineDevice.h"
#	include "Globals.h"
#	include "RenderGraph/Native/Native.h"
#	include "SceneRenderer/EngineAccess/Capture/SceneWriter.h"
#	include "Testing/ForeignCall.h"
#	include "TextureStreaming/Streamer.h"

#	include <algorithm>
#	include <cstring>
#	include <vector>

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
		bool g_made = false;                       // g_view is on a texture made here, not on a file's
		bool g_unsupported = false;                // the plugins' device lacks the format asked for last
		std::atomic<std::uint32_t> g_writes{ 0 };  // "every": writes left, one per game update

		/** @brief The device's or the context's method, called as another plugin. */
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

		/** @brief A texture that is written with UpdateSubresource. Its view shows the slices from shown on, and only they have the asked colour. */
		struct Variant
		{
			const char* name;
			DXGI_FORMAT format;
			UINT slices = 1;
			UINT shown = 0, shownSlices = 1;
			bool cube = false;
			UINT mips = 9;
		};
		constexpr UINT kVariantSize = 256;
		constexpr std::uint32_t kWrong = 0xFF00FF;  // of the slices that no slot may show
		// One mip for the packed formats: Vulkan's kin of them, in which the plugins' device keeps them, have no more.
		constexpr Variant kVariants[] = {
			{ .name = "bgrx", .format = DXGI_FORMAT_B8G8R8X8_UNORM },
			{ .name = "bgra4", .format = DXGI_FORMAT_B4G4R4A4_UNORM },
			{ .name = "rgbg", .format = DXGI_FORMAT_R8G8_B8G8_UNORM, .mips = 1 },
			{ .name = "grgb", .format = DXGI_FORMAT_G8R8_G8B8_UNORM, .mips = 1 },
			{ .name = "array", .format = DXGI_FORMAT_R8G8B8A8_UNORM, .slices = 3, .shown = 1 },
			{ .name = "cube", .format = DXGI_FORMAT_R8G8B8A8_UNORM, .slices = 6, .shownSlices = 6, .cube = true },
			{ .name = "cubearray", .format = DXGI_FORMAT_R8G8B8A8_UNORM, .slices = 12, .shown = 6, .shownSlices = 6, .cube = true },
		};
		const Variant* g_variant = nullptr;  // of g_texture, or null for the drawn one

		/** @brief The bytes that repeat over a row: one texel, or a pair of them in the packed formats. The X of BGRX is 0. */
		std::vector<std::uint8_t> TexelsOf(DXGI_FORMAT a_format, std::uint32_t a_rgb)
		{
			const auto r = static_cast<std::uint8_t>(a_rgb >> 16), g = static_cast<std::uint8_t>(a_rgb >> 8), b = static_cast<std::uint8_t>(a_rgb);
			switch (a_format) {
			case DXGI_FORMAT_B8G8R8X8_UNORM:
				return { b, g, r, 0 };
			case DXGI_FORMAT_B4G4R4A4_UNORM:
				return { static_cast<std::uint8_t>((g & 0xF0) | b >> 4), static_cast<std::uint8_t>(0xF0 | r >> 4) };
			case DXGI_FORMAT_R8G8_B8G8_UNORM:
				return { r, g, b, g };
			case DXGI_FORMAT_G8R8_G8B8_UNORM:
				return { g, r, g, b };
			default:
				return { r, g, b, 0xFF };
			}
		}

		/** @brief Every mip of a_count slices from a_first on, in one colour. */
		void Write(const Variant& a_variant, UINT a_first, UINT a_count, std::uint32_t a_rgb)
		{
			const auto texels = TexelsOf(a_variant.format, a_rgb);
			const UINT texelsPerUnit = RenderGraph::Engine::Textures::IsPackedFormat(a_variant.format) ? 2 : 1;
			for (UINT slice = a_first; slice < a_first + a_count; ++slice)
				for (UINT mip = 0; mip < a_variant.mips; ++mip) {
					const UINT side = (std::max)(kVariantSize >> mip, 1u);
					const UINT pitch = side / texelsPerUnit * static_cast<UINT>(texels.size());
					std::vector<std::uint8_t> bytes(std::size_t(pitch) * side);
					for (std::size_t at = 0; at < bytes.size(); at += texels.size())
						std::memcpy(bytes.data() + at, texels.data(), texels.size());
					Call(Context(), Tripwire::Kind::DeviceContext, "UpdateSubresource", &ID3D11DeviceContext::UpdateSubresource, g_texture, slice * a_variant.mips + mip, nullptr,
						bytes.data(), pitch, pitch * side);
				}
		}

		bool Make(const Variant& a_variant)
		{
			const D3D11_TEXTURE2D_DESC desc{ kVariantSize, kVariantSize, a_variant.mips, a_variant.slices, a_variant.format, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0,
				a_variant.cube ? UINT(D3D11_RESOURCE_MISC_TEXTURECUBE) : 0u };
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = a_variant.format;
			if (a_variant.cube && a_variant.slices > 6) {
				view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
				view.TextureCubeArray = { 0, a_variant.mips, a_variant.shown, 1 };
			} else if (a_variant.cube) {
				view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
				view.TextureCube = { 0, a_variant.mips };
			} else if (a_variant.slices > 1) {
				view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
				view.Texture2DArray = { 0, a_variant.mips, a_variant.shown, a_variant.slices - a_variant.shown };
			} else {
				view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
				view.Texture2D = { 0, a_variant.mips };
			}
			g_texture = nullptr;
			g_target = nullptr;
			g_view = nullptr;
			if (FAILED(Call(Device(), Tripwire::Kind::Device, "CreateTexture2D", &ID3D11Device::CreateTexture2D, &desc, nullptr, &g_texture)) ||
				FAILED(Call(Device(), Tripwire::Kind::Device, "CreateShaderResourceView", &ID3D11Device::CreateShaderResourceView, g_texture, &view, &g_view)))
				return false;
			g_variant = &a_variant;
			g_made = true;
			Write(a_variant, 0, a_variant.slices, kWrong);
			return true;
		}

		/** @brief a_view also makes a plugin's view of the file's texture, from a_firstMip on. */
		bool Load(std::string a_path, bool a_view, UINT a_firstMip)
		{
			// The engine's loader takes a path with other slashes for a missing texture.
			std::ranges::replace(a_path, '/', '\\');
			g_unsupported = false;
			RE::NiPointer<RE::NiTexture> texture;
			if (RE::BSResourceNiBinaryStream(a_path).good())
				RE::BSShaderManager::GetTexture(a_path.c_str(), true, texture, false);
			auto* const source = texture && texture->GetRTTI() == globals::rtti::NiSourceTextureRTTI.get() ? static_cast<RE::NiSourceTexture*>(texture.get()) : nullptr;
			g_view = nullptr;
			if (!source || !source->rendererTexture || !source->rendererTexture->resourceView)
				return false;
			texture->IncRefCount();  // for the hair, as g_view
			g_made = false;
			auto* const own = REX::W32::AsReal(source->rendererTexture->resourceView);
			if (!a_view) {
				own->AddRef();
				g_view = own;
				return true;
			}
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			own->GetDesc(&desc);
			desc.Texture2D = { a_firstMip, ~0u };
			winrt::com_ptr<ID3D11Resource> resource;
			own->GetResource(resource.put());
			return SUCCEEDED(Call(Device(), Tripwire::Kind::Device, "CreateShaderResourceView", &ID3D11Device::CreateShaderResourceView, resource.get(), a_firstMip ? &desc : nullptr, &g_view));
		}

		/** @brief The whole texture in one colour: a clear of mip 0 recorded in the plugin's list, and mips made from it. */
		void Fill(std::uint32_t a_rgb)
		{
			if (!g_made)
				return;
			if (g_variant) {
				Write(*g_variant, g_variant->shown, g_variant->shownSlices, a_rgb);
				return;
			}
			const FLOAT colour[4]{ static_cast<float>(a_rgb >> 16 & 0xff) / 255.0f, static_cast<float>(a_rgb >> 8 & 0xff) / 255.0f, static_cast<float>(a_rgb & 0xff) / 255.0f, 1.0f };
			Call(Context(), Tripwire::Kind::DeviceContext, "ClearRenderTargetView", &ID3D11DeviceContext::ClearRenderTargetView, g_target, colour);
			Call(Context(), Tripwire::Kind::DeviceContext, "GenerateMips", &ID3D11DeviceContext::GenerateMips, g_view);
		}

		bool Make()
		{
			g_variant = nullptr;
			g_made = true;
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

		/** @brief Whether materials read the texture itself, as the kind it is, and not the empty texture. a_how: streamed, whole or nothing. */
		bool Check(const std::string& a_how, std::string& a_error)
		{
			if (!RenderGraph::Engine::Native::Active())
				return true;
			if (g_unsupported) {
				logger::info("[TEST] plugin-texture: the plugins' device has no such format, so there is nothing to check");
				return true;
			}
			if (!g_view)
				return Refuse(a_error, "there is no texture");
			using DCLF::GpuTextures;
			const bool streamed = TextureStreaming::IdOf(g_view) != 0;
			if (!a_how.empty() && streamed != (a_how == "streamed"))
				return Refuse(a_error, "the texture is {}", streamed ? "streamed" : "not streamed");
			if (g_made && !RenderGraph::Engine::SideTextures::Current(g_view))
				return Refuse(a_error, "native has no copy of the plugin's texture");
			GpuTextures::Binding binding;
			if (const auto outcome = GpuTextures::Get().ResolveBinding(g_view).Take(binding); !outcome.Ready())
				return Refuse(a_error, "materials can't read the texture: {}", GpuTextures::DescribeFailure(g_view, 0, outcome));
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			g_view->GetDesc(&desc);
			const bool cube = desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBE || desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
			if (GpuTextures::KindOf(binding.owner.get()) != (cube ? GpuTextures::ViewKind::Cube : GpuTextures::ViewKind::Texture2D))
				return Refuse(a_error, "the texture is not read as a {}", cube ? "cube" : "2D texture");
			logger::info("[TEST] plugin-texture: materials read the {}{}", cube ? "cube" : "2D texture", streamed ? ", which is streamed" : "");
			return true;
		}

		/** @brief docs/development/devtools.md has the arguments. */
		bool Start(const std::string& a_arg, std::string& a_error)
		{
			if (a_arg == "check" || a_arg == "check=streamed" || a_arg == "check=whole")
				return Check(a_arg.size() > 6 ? a_arg.substr(6) : std::string(), a_error);
			if (a_arg.starts_with("no-memory=")) {
				RenderGraph::Engine::SideTextures::RefuseCopies(static_cast<std::uint32_t>(std::strtoul(a_arg.c_str() + 10, nullptr, 10)));
				return true;
			}
			if (const bool view = a_arg.starts_with("view="); view || a_arg.starts_with("file=")) {
				const auto comma = a_arg.find(',');
				const auto firstMip = view && comma != std::string::npos ? static_cast<UINT>(std::strtoul(a_arg.c_str() + comma + 1, nullptr, 10)) : 0u;
				AddTask([path = a_arg.substr(5, comma == std::string::npos ? comma : comma - 5), view, firstMip] {
					if (!Load(path, view, firstMip))
						logger::error("[TEST] plugin-texture: {} of '{}' could not be had", view ? "a plugin's view" : "the texture", path);
					else
						logger::info("[TEST] plugin-texture: {}'{}' on {} hair shapes", view ? "a plugin's view of " : "", path, Dress());
				});
				return true;
			}
			if (a_arg.starts_with("every=")) {
				g_writes.store(static_cast<std::uint32_t>(std::strtoul(a_arg.c_str() + 6, nullptr, 10)), std::memory_order_relaxed);
				return true;
			}
			const bool again = a_arg.starts_with("again=");
			const auto comma = again ? std::string::npos : a_arg.find(',');
			const auto digits = again ? a_arg.substr(6) : a_arg.substr(0, comma);
			const Variant* variant = nullptr;
			if (comma != std::string::npos) {
				const auto found = std::ranges::find_if(kVariants, [name = a_arg.substr(comma + 1)](const Variant& a_variant) { return a_variant.name == name; });
				if (found == std::end(kVariants))
					return Refuse(a_error, "'{}' is no kind of texture this command makes", a_arg.substr(comma + 1));
				variant = &*found;
			}
			if (digits.size() != 6 || digits.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
				return Refuse(a_error, "'{}' is not <rrggbb>[,<kind>], again=<rrggbb>, every=<n>, no-memory=<n>, file=<path>, view=<path>[,<first mip>] or check[=streamed|whole]", a_arg);
			AddTask([again, variant, rgb = static_cast<std::uint32_t>(std::strtoul(digits.c_str(), nullptr, 16))] {
				UINT support = 0;
				g_unsupported = !again && variant && (FAILED(Call(Device(), Tripwire::Kind::Device, "CheckFormatSupport", &ID3D11Device::CheckFormatSupport, variant->format, &support)) || !(support & D3D11_FORMAT_SUPPORT_TEXTURE2D));
				if (g_unsupported) {
					logger::info("[TEST] plugin-texture: the plugins' device has no {}", variant->name);
					return;
				}
				if (again ? !g_view : !(variant ? Make(*variant) : (g_made && g_view && !g_variant) || Make())) {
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
