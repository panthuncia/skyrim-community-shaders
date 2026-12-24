#include "RenderGraph/FileTexture.h"

#include "RenderGraph/Fatal.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/PublishedResources.h"

#include <DirectXTex.h>

#include <format>
#include <string>
#include <vector>

namespace RenderGraph
{
	std::unique_ptr<GraphResources::Texture2D> MakeImageTexture(const DirectX::ScratchImage& a_image, std::string a_name)
	{
		const auto& metadata = a_image.GetMetadata();
		if (metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D)
			return nullptr;
		const D3D11_TEXTURE2D_DESC desc{ .Width = static_cast<UINT>(metadata.width),
			.Height = static_cast<UINT>(metadata.height),
			.MipLevels = static_cast<UINT>(metadata.mipLevels),
			.ArraySize = static_cast<UINT>(metadata.arraySize),
			.Format = metadata.format,
			.SampleDesc = { .Count = 1 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE,
			.MiscFlags = metadata.IsCubemap() ? static_cast<UINT>(D3D11_RESOURCE_MISC_TEXTURECUBE) : 0u };
		auto texture = std::make_unique<GraphResources::Texture2D>(desc, std::move(a_name),
			GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
		if (!texture->Graph())
			return nullptr;
		// DirectXTex keeps its images in D3D11CalcSubresource order: each slice's mips, slice by slice.
		std::vector<GraphResources::SubresourceData> subresources;
		subresources.reserve(a_image.GetImageCount());
		for (std::size_t i = 0; i < a_image.GetImageCount(); ++i) {
			const auto& image = a_image.GetImages()[i];
			subresources.push_back({ image.pixels, static_cast<UINT>(image.rowPitch), static_cast<UINT>(image.slicePitch) });
		}
		texture->Upload(subresources);
		return texture;
	}

	std::unique_ptr<GraphResources::Texture2D> PublishFileTexture(const std::filesystem::path& a_path, std::string_view a_id)
	{
		DirectX::ScratchImage file;
		if (const HRESULT result = DirectX::LoadFromDDSFile(a_path.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, file); FAILED(result))
			Fatal(a_id, std::format("{} could not be read ({:#x})", a_path.string(), static_cast<std::uint32_t>(result)));
		auto texture = MakeImageTexture(file, std::string(a_id));
		if (!texture)
			Fatal(a_id, std::format("{} is not a 2D texture, or its texture could not be made", a_path.string()));
		PublishedResources::Publish(*texture);
		return texture;
	}
}
