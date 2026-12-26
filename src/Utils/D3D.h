#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <optional>
#include <d3d11.h>
#include <d3d11_1.h>
#include <filesystem>
#include <winrt/base.h>

namespace DirectX
{
	class ScratchImage;
}

namespace Util
{
	/** @brief A format in words for logs: "BC1_UNORM_SRGB", or "format <n>" for one without a name. */
	std::string FormatName(DXGI_FORMAT a_format);

	/** @brief WKPDID_D3DDebugObjectName, the private-data GUID SetResourceName names objects with. */
	extern GUID WKPDID_D3DDebugObjectNameT;

	/**
	 * @brief Set a debug name on a D3D11 resource for RenderDoc debuggability.
	 * @param Resource The D3D11 device child to name.
	 * @param Format A printf-style format string for the name.
	 */
	void SetResourceName(ID3D11DeviceChild* Resource, const char* Format, ...);

	/**
	 * @brief Names a D3D11 object unless it already has a name. Callers serialise writes to one object themselves.
	 * @param a_resource The D3D11 device child to name; null does nothing.
	 * @param a_name The name.
	 */
	void SetResourceNameIfUnnamed(ID3D11DeviceChild* a_resource, std::string_view a_name);

	/** @brief a_value / a_divisor rounded up: the groups a dispatch needs to cover a_value threads. */
	template <class T, class U>
	constexpr auto DivideRoundUp(T a_value, U a_divisor)
	{
		return (a_value + a_divisor - 1) / a_divisor;
	}

	/**
	 * @brief Mip count for a texture of the given size, capped at a_maxMips.
	 * D3D11 allows at most floor(log2(largest side)) + 1 levels, and minimizing shrinks the engine's targets to 8x8.
	 * @return At least 1, since a count of 0 would request a full chain.
	 */
	constexpr uint32_t MipChainLength(uint32_t a_width, uint32_t a_height, uint32_t a_maxMips)
	{
		return std::max(1u, std::min(a_maxMips, static_cast<uint32_t>(std::bit_width(std::max(a_width, a_height)))));
	}

	/**
	 * @brief The defines the render graph's programs get after their own: State's shader defines, then each loaded feature's
	 * common defines that neither the program (a_explicit) nor an earlier entry already names.
	 */
	std::vector<std::pair<std::string, std::string>> GetCommonShaderDefines(std::span<const std::string_view> a_explicit = {});

	/**
	 * @brief Save a CPU image to a DDS file on disk, through a temporary file and a rename.
	 * @param path Destination file path (parent directories are created if needed).
	 * @param image The image to save, with all its mips and array slices.
	 * @return S_OK on success, or an error HRESULT.
	 */
	HRESULT SaveImageToFile(const std::filesystem::path& path, const DirectX::ScratchImage& image);

	/**
	 * @brief Load a DDS texture from disk and create a texture with its SRV.
	 * @param device The D3D11 device.
	 * @param path Path to the DDS file.
	 * @param outTex Receives the loaded texture.
	 * @param outSRV Receives the shader resource view for the texture.
	 * @return S_OK on success, or an error HRESULT.
	 */
	HRESULT LoadTextureFromFile(ID3D11Device* device, const std::filesystem::path& path, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSRV);

	/**
	 * @brief Get the current scene depth SRV, preferring terrain-blended depth when active.
	 *
	 * The caller does NOT own the returned pointer.
	 *
	 * Returns prepass depth until Deferred::DeferredPasses copies the finished opaque
	 * depth, and that final depth (R24_UNORM_X8) for the rest of the frame.
	 *
	 * @param prefer16bit Before the final depth is available: when false (default) returns
	 *        R32_FLOAT for compute shaders doing arithmetic on depth; when true returns
	 *        R16_UNORM for pixel shaders via slot 17 / SharedData::GetDepth. Ignored after.
	 * @return The depth SRV, or nullptr if unavailable.
	 */
	ID3D11ShaderResourceView* GetCurrentSceneDepthSRV(bool prefer16bit = false);
}  // namespace Util
