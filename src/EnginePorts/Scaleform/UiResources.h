#pragma once

#include <d3d11.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

namespace RE
{
	class GTexture;
}

/**
 * @brief CS's own GTexture and GRenderTarget objects, the video mode and the texture uploads.
 *
 * GFx gets objects with the D3D1x classes' field layout, reference count and base functions, and CS's ports of the D3D1x functions.
 *
 * A texture made from an image gets its contents at once. Later writes (the glyph cache's Update, Unmap) are queued as uploads of the UI
 * stream being recorded, and the render owner applies them in call order before it replays that stream, or a later one if that is skipped.
 * A write over glyphs the stream has drawn already gives the texture new memory first, so those draws keep the old contents.
 */
namespace RenderGraph::Engine::Scaleform::UiResources
{
	/** @brief Builds the vtables. Call it before the renderer makes its first texture. */
	void Install();

	/** @brief GTextureD3D1x's layout, which CS's texture keeps. */
	struct Texture
	{
		void** vtable;                   // 0x00
		volatile long refCount;          // 0x08
		std::uint32_t pad0C;             // 0x0C
		void* node[2];                   // 0x10: the D3D1x renderer's texture list, unused
		void* userData;                  // 0x20
		std::uint8_t multipleHandlers;   // 0x28
		std::uint8_t pad29[7];           // 0x29
		void* handlers;                  // 0x30: one ChangeHandler, or a GArray of them
		D3D11_TEXTURE2D_DESC desc;       // 0x38
		std::uint32_t pad64;             // 0x64
		void* renderer;                  // 0x68
		ID3D11Texture2D* texture;        // 0x70, one reference
		ID3D11ShaderResourceView* view;  // 0x78, one reference
		// CS's own, past the D3D1x layout.
		std::uint8_t* mapped;  // Map's CPU copy of every level, null when not mapped
		std::uint32_t mappedSize;
		std::uint64_t sideWatch;  // ForeignDraws' watch of the side texture a SideCopy texture follows, 0 for none
		// For the capture's ui/ folder.
		std::uint64_t serial;                           // creation order
		std::uint8_t made;                              // TextureMade
		std::uint8_t failed;                            // TextureFailure
		std::atomic<std::uint32_t> updates;             // Update rectangles queued as uploads
		std::atomic<std::uint32_t> unmaps;              // Unmap level uploads
		std::atomic<std::uint64_t> lastUploadSequence;  // the stream the last upload belongs to, 0 for none
	};
	static_assert(offsetof(Texture, desc) == 0x38 && offsetof(Texture, renderer) == 0x68 && offsetof(Texture, view) == 0x78);

	/** @brief GRenderTargetD3D1x's layout, which CS's target keeps. */
	struct RenderTarget
	{
		void** vtable;                  // 0x00
		volatile long refCount;         // 0x08
		std::uint32_t pad0C;            // 0x0C
		void* node[2];                  // 0x10
		void* userData;                 // 0x20
		std::uint8_t multipleHandlers;  // 0x28
		std::uint8_t pad29[7];          // 0x29
		void* handlers;                 // 0x30
		RE::GTexture* target;           // 0x38, one GFx reference
		RE::GTexture* depth;            // 0x40, one GFx reference
		void* renderer;                 // 0x48
		ID3D11RenderTargetView* rtv;    // 0x50, borrowed from the engine (InitRenderTarget with views)
		ID3D11DepthStencilView* dsv;    // 0x58, borrowed
		std::uint32_t width;            // 0x60: the size the pusher asked for
		std::uint32_t height;           // 0x64
		std::uint8_t pooled;            // 0x68: a temp pool target, whose depth Pop lets go
	};
	static_assert(offsetof(RenderTarget, target) == 0x38 && offsetof(RenderTarget, rtv) == 0x50 && offsetof(RenderTarget, pooled) == 0x68);

	// Renderer slots 2 (SE 82832 / AE 84953) and 6 (SE 82830 / AE 84951): a CS object with one reference. Any thread.
	RE::GTexture* CreateTexture(void* a_renderer);
	RenderTarget* CreateRenderTarget(void* a_renderer);

	/** @brief Whether the object is one of CS's. */
	bool IsTexture(const RE::GTexture* a_texture);
	bool IsRenderTarget(const void* a_target);

	/** @brief GFx's AddRef and Release on a refcounted object (+0x08, slot 0 with 1 deletes). Null is ignored. */
	void AddRef(void* a_object);
	void Release(void* a_object);

	// The engine's device and context, which textures are made and written through.
	void SetVideoMode(ID3D11Device* a_device, ID3D11DeviceContext* a_context);
	void ResetVideoMode();
	bool VideoModeSet();
	ID3D11Device* Device();
	ID3D11DeviceContext* Context();

	/**
	 * @brief PushTempRenderTarget's pool (SE 82888 / AE 85005): a target at least a_width x a_height, with a depth-stencil when a_stencil.
	 * UI producer.
	 */
	RenderTarget* AcquireTempTarget(void* a_renderer, std::uint32_t a_width, std::uint32_t a_height, bool a_stencil);

	/** @brief ReleaseTempRenderTargets (SE 82895 / AE 85012): keeps the targets in use and the rest up to a_keepPixels. */
	void ReleaseTempTargets(std::uint32_t a_keepPixels);

	/** @brief The recorder opens and closes stream a_sequence. Uploads made between streams belong to the next one. UI producer. */
	void OpenStream(std::uint64_t a_sequence);
	void CloseStream(std::uint64_t a_sequence);
	/** @brief Applies every queued upload of streams up to a_sequence, in call order, and returns how many. Render owner. */
	std::size_t ApplyUploads(std::uint64_t a_sequence);

	/** @brief How a CS texture's data was last made. */
	enum class TextureMade : std::uint8_t
	{
		None,
		Image,     // InitTexture from a GImage
		Dynamic,   // InitDynamicTexture (the glyph cache, filter and render targets)
		External,  // InitTexture from an engine texture
		SideCopy,  // InitTexture from another plugin's side-device texture, kept as a native copy of its contents
	};

	/** @brief Why a CS texture's last Init made no data. */
	enum class TextureFailure : std::uint8_t
	{
		None,
		NoDevice,       // before SetDependentVideoMode, or without a renderer
		NoImage,        // InitTexture with no image or no image data
		Format,         // a GImage or dynamic format the D3D1x renderer does not take either
		CreateTexture,  // the device's CreateTexture2D failed
		CreateView,     // the device's CreateShaderResourceView failed
	};

	const char* FailureName(std::uint8_t a_failure);

	// Diagnostics for the capture's ui/ folder. Any thread.

	struct TextureState
	{
		std::uint64_t serial = 0;
		std::uint8_t made = 0, failed = 0;
		std::uint32_t updates = 0, unmaps = 0;
		std::uint64_t lastUploadSequence = 0;
	};

	/** @brief a_texture's state if it is a live CS texture, else false. */
	bool ReadTextureState(const void* a_texture, TextureState& a_out);

	/** @brief Every live CS texture as a CSV table (ui/resources.csv). */
	std::string CensusCsv();

	/** @brief The uploads queued for a_texture and not applied yet. */
	std::size_t PendingUploads(ID3D11Texture2D* a_texture);

	/** @brief The highest stream sequence ApplyUploads has run for. */
	std::uint64_t AppliedSequence();

	/** @brief The stream an upload made now would belong to. */
	std::uint64_t UploadSequence();

	/** @brief How often a texture got new memory because a draw of the open stream had read it. */
	std::uint64_t NewVersions();
}
