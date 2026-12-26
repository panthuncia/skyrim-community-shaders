#include "D3D.h"
#include "Snapshot/EngineReads.h"

#include "Deferred.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Feature.h"
#include "Features/TerrainBlending.h"
#include "State.h"
#include "Utils/FileRename.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"
#include "Utils/Logging.h"
#include <DDSTextureLoader.h>
#include <DirectXTex.h>

namespace Util
{
	static_assert(MipChainLength(8, 8, 5) == 4);
	static_assert(MipChainLength(1920, 1080, 5) == 5);
	static_assert(MipChainLength(0, 0, 5) == 1);

	ID3D11ShaderResourceView* GetCurrentSceneDepthSRV(bool prefer16bit)
	{
		auto renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
		if (!renderer)
			return nullptr;
		// The field can be a tripwire handle (CS_ORG_ENGINE_TARGET_HANDLES). Callers bind it on DXVK's context, so they get the
		// wrapped view.
		auto* zPrepassCopy = RenderGraph::Engine::Tripwire::Unwrap(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV);
		if (globals::deferred && globals::deferred->sceneDepthFinal)
			return zPrepassCopy;

		auto& tb = globals::features::terrainBlending;
		if (tb.loaded && tb.BlendsDepth()) {
			// The graph's export on Terrain Blending's ORG path, else its D3D11 texture.
			if (auto* srv = tb.GetBlendedDepthSRV(prefer16bit))
				return srv;
		}
		return zPrepassCopy;
	}

	std::string FormatName(DXGI_FORMAT a_format)
	{
		constexpr std::string_view prefix = "DXGI_FORMAT_";
		auto name = magic_enum::enum_name(a_format);
		if (name.empty())
			return std::format("format {}", static_cast<std::uint32_t>(a_format));
		if (name.starts_with(prefix))
			name.remove_prefix(prefix.size());
		return std::string(name);
	}

	GUID WKPDID_D3DDebugObjectNameT = { 0x429b8c22, 0x9188, 0x4b0c, 0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00 };

	void SetResourceName(ID3D11DeviceChild* Resource, const char* Format, ...)
	{
		if (!Resource)
			return;

		char buffer[1024];
		va_list va;

		va_start(va, Format);
		int len = _vsnprintf_s(buffer, _TRUNCATE, Format, va);
		va_end(va);

		if (len < 0)
			len = static_cast<int>(strnlen(buffer, sizeof(buffer)));
		Resource->SetPrivateData(WKPDID_D3DDebugObjectNameT, static_cast<UINT>(len), buffer);
	}

	void SetResourceNameIfUnnamed(ID3D11DeviceChild* a_resource, std::string_view a_name)
	{
		if (!a_resource)
			return;
		UINT size = 0;
		if (a_resource->GetPrivateData(WKPDID_D3DDebugObjectNameT, &size, nullptr) != S_OK || size == 0)
			a_resource->SetPrivateData(WKPDID_D3DDebugObjectNameT, static_cast<UINT>(a_name.size()), a_name.data());
	}

	std::vector<std::pair<std::string, std::string>> GetCommonShaderDefines(std::span<const std::string_view> a_explicit)
	{
		std::vector<std::pair<std::string, std::string>> defines;
		const auto shaderDefines = globals::state->GetDefines();
		defines.assign(shaderDefines->begin(), shaderDefines->end());
		const auto present = [&](std::string_view a_name) {
			return std::ranges::find(a_explicit, a_name) != a_explicit.end() ||
			       std::ranges::any_of(defines, [&](const auto& a_define) { return a_define.first == a_name; });
		};
		for (auto* feature : Feature::GetFeatureList()) {
			if (!feature->loaded)
				continue;
			for (const auto& [name, value] : feature->GetCommonShaderDefines())
				if (!present(name))
					defines.emplace_back(name, value);
		}
		return defines;
	}

	HRESULT SaveImageToFile(const std::filesystem::path& path, const DirectX::ScratchImage& image)
	{
		if (path.empty()) {
			logger::error("SaveImageToFile: path parameter is empty");
			return E_INVALIDARG;
		}

		namespace fs = std::filesystem;

		const auto parent = path.parent_path();
		std::error_code ec;
		if (!parent.empty() && !fs::exists(parent, ec)) {
			if (!fs::create_directories(parent, ec)) {
				logger::error("SaveImageToFile: failed to create directories");
				return HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
			}
		}

		const std::wstring tmp = path.wstring().append(L".tmp");
		std::error_code ignored;  // removing a leftover is best effort
		if (const auto hr = SaveToDDSFile(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DirectX::DDS_FLAGS_NONE, tmp.c_str()); FAILED(hr)) {
			logger::error("SaveImageToFile: failed to save to file");
			fs::remove(tmp, ignored);
			return hr;
		}

		Util::RenameSerialized(tmp, path, ec);
		if (ec) {
			fs::remove(path, ec);
			if (ec) {
				logger::error("SaveImageToFile: failed to remove existing file");
				fs::remove(tmp, ignored);
				return HRESULT_FROM_WIN32(static_cast<DWORD>(ec.value()));
			}
			Util::RenameSerialized(tmp, path, ec);
			if (ec) {
				logger::warn("SaveImageToFile: failed to rename {} onto {}: {} {} ({}); writing it in place", Util::WStringToString(tmp),
					Util::WStringToString(path.wstring()), ec.value(), ec.message(), Util::UnderUsvfs() ? "under usvfs" : "no usvfs");
				fs::remove(tmp, ignored);
				// The temporary file could be written beside it, so the folder takes files: only the rename fails there.
				if (const auto hr = SaveToDDSFile(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DirectX::DDS_FLAGS_NONE, path.c_str()); FAILED(hr)) {
					logger::error("SaveImageToFile: failed to write {}: {:08X}", Util::WStringToString(path.wstring()), static_cast<std::uint32_t>(hr));
					// A partial file would be loaded at the next start.
					fs::remove(path, ignored);
					return hr;
				}
			}
		}

		return S_OK;
	}

	HRESULT LoadTextureFromFile(ID3D11Device* device, const std::filesystem::path& path, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSRV)
	{
		// Input validation
		if (!device) {
			logger::error("LoadTextureFromFile: device parameter is null");
			return E_INVALIDARG;
		}

		if (path.empty()) {
			logger::error("LoadTextureFromFile: path parameter is empty");
			return E_INVALIDARG;
		}

		*outTex = nullptr;
		*outSRV = nullptr;

		ID3D11Resource* resource;
		if (const auto hr = DirectX::CreateDDSTextureFromFile(device, path.wstring().c_str(), &resource, outSRV); FAILED(hr)) {
			logger::error("LoadTextureFromFile: failed to load resource from file");
			return hr;
		}

		const auto hr = resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(outTex));
		resource->Release();
		resource = nullptr;

		if (FAILED(hr)) {
			logger::error("LoadTextureFromFile: failed to query texture interface");
			(*outSRV)->Release();
			*outSRV = nullptr;
			*outTex = nullptr;
			return hr;
		}

		return S_OK;
	}
}  // namespace Util
