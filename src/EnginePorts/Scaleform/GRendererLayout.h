#pragma once

#include <cstddef>
#include <cstdint>

namespace RE
{
	class GTexture;
}

/**
 * @brief Fields of the texture and render target objects of GFx 3.3's GRendererD3D1x, the engine's Scaleform renderer, and its styles.
 * The layout is the same on SE 1.5.97 and AE 1.6.1170, checked on the pure setters and DrawBitmaps (SE 82835 / AE 84956).
 */
namespace RenderGraph::Engine::Scaleform::Layout
{
	// A GRenderTargetD3D1x's views, which PopRenderTarget binds (SE 0x140f61270, AE 0x14104be10).
	inline constexpr std::size_t kRenderTargetRtv = 0x50;  // ID3D11RenderTargetView*
	inline constexpr std::size_t kRenderTargetDsv = 0x58;  // ID3D11DepthStencilView*
	// The target's GTextureD3D1x* and the size its pusher asked for, which PushRenderTarget uses as the viewport.
	// See SE 0x140f61830 and PushTempRenderTarget at SE 0x140f61c70.
	inline constexpr std::size_t kRenderTargetTexture = 0x38;
	inline constexpr std::size_t kRenderTargetWidth = 0x60;   // std::uint32_t
	inline constexpr std::size_t kRenderTargetHeight = 0x64;  // std::uint32_t

	/** @brief GRenderer::VertexFormat as this build numbers it, sequential rather than CommonLib's flags. */
	enum VertexFormat : std::int32_t
	{
		kVertexNone = 0,
		kVertexXY16i = 1,
		kVertexXY32f = 2,
		kVertexXY16iC32 = 3,
		kVertexXY16iCF32 = 4,
	};

	/** @brief GRenderer::FillTexture. */
	struct FillTexture
	{
		RE::GTexture* texture;
		float matrix[6];           // GMatrix2D: m00 m01 m02 / m10 m11 m12
		std::uint32_t wrapMode;    // 0 repeat, 1 clamp
		std::uint32_t sampleMode;  // 0 point, 1 linear
	};
	static_assert(sizeof(FillTexture) == 0x28);

	/** @brief The renderer's fill (and line) style. */
	struct FillStyle
	{
		std::int32_t mode;         // 0 off, 1 colour, 2 bitmap, 3 gouraud
		std::int32_t gouraudType;  // GRenderer::GouraudFillType
		std::uint32_t color;       // BGRA, with the colour transform applied
		float cxform[8];           // the colour transform when the style was set
		std::uint8_t cxformAdds;   // whether an add exceeds 1
		std::uint8_t padding[3];
		FillTexture textures[2];
	};
	static_assert(sizeof(FillStyle) == 0x80);
	static_assert(offsetof(FillStyle, cxform) == 0xC && offsetof(FillStyle, textures) == 0x30);

	/** @brief GTextureD3D1x's fields. */
	inline constexpr std::size_t kTextureWidth = 0x38;     // std::uint32_t
	inline constexpr std::size_t kTextureHeight = 0x3C;    // std::uint32_t
	inline constexpr std::size_t kTextureResource = 0x70;  // ID3D11Texture2D*, null when the data is lost
	inline constexpr std::size_t kTextureView = 0x78;      // ID3D11ShaderResourceView*
	inline constexpr std::size_t kTextureFormat = 0x48;    // DXGI_FORMAT

	/** @brief Reads a renderer member at a field offset. */
	template <class T>
	T& Field(void* a_renderer, std::size_t a_offset)
	{
		return *reinterpret_cast<T*>(static_cast<std::byte*>(a_renderer) + a_offset);
	}
}
