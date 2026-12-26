// Screenshot Feature
// Non-blocking screenshot tool. GPU copy and readback run on the
// render thread; encoding and disk I/O run on the screenshot lane (background tasks) so
// capture does not stall the frame.

#include "Features/ScreenshotFeature.h"
#include "Snapshot/EngineReads.h"

#include <PCH.h>

#include "EnginePorts/Targets/EngineTargetSet.h"
#include "Features/HDRDisplay.h"
#include "Features/HDRDisplay/HDRDisplayPasses.h"
#include "Features/Screenshot/Avif.h"
#include "Features/Screenshot/BurstTaker.h"
#include "Features/Screenshot/ScreenshotPasses.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/Clipboard.h"
#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/GameThread.h"
#include "Utils/Switches.h"

#define I18N_KEY_PREFIX "feature.screenshot."

#include <DirectXPackedVector.h>
#include <DirectXTex.h>
#pragma warning(push)
#pragma warning(disable: 4244)  // double->float conversion in third-party header
#include <sk_hdr_png.hpp>
#pragma warning(pop)

#include <format>
#include <fstream>
#include <functional>
#include <malloc.h>

namespace
{
	// Capture source for the current runtime. SRV is non-owning - the texture's
	// lifetime is owned by the slot or a caller-held com_ptr.
	struct CaptureSource
	{
		ID3D11Texture2D* texture = nullptr;
		ID3D11ShaderResourceView* srv = nullptr;
		// kFRAMEBUFFER's SRV aliases the swap-chain backbuffer, which ImGui's DX11
		// backend can't sample directly. When true, the preview path copies through
		// the SRV-readable cache instead.
		bool needsPreviewCache = false;
		const char* description = "(none)";
		// The render graph's copy (ScreenshotPasses): the engine target it is (-1: none), else its import name.
		std::int32_t engineTarget = -1;
		const char* importName = nullptr;
		// The render graph's clean scene (ScreenshotPasses::SnapshotCleanScene); texture is null.
		bool graphCleanScene = false;
		// A face of the water reflection cube (ScreenshotFeature::kCubeFaceTarget), or -1. texture is the cube.
		std::int32_t cubeFace = -1;
	};

	const DirectX::Image* PrepareSdrImage(const DirectX::ScratchImage& sourceImage, DirectX::ScratchImage& convertedImage)
	{
		if (sourceImage.GetMetadata().format == DXGI_FORMAT_B8G8R8X8_UNORM) {
			return sourceImage.GetImage(0, 0, 0);
		}

		if (SUCCEEDED(DirectX::Convert(
				sourceImage.GetImages(),
				sourceImage.GetImageCount(),
				sourceImage.GetMetadata(),
				DXGI_FORMAT_B8G8R8X8_UNORM,
				DirectX::TEX_FILTER_SRGB,
				0.0f,
				convertedImage))) {
			return convertedImage.GetImage(0, 0, 0);
		}

		return nullptr;
	}

	// Game-root-relative paths (e.g. "Screenshots") must be absolute for CF_HDROP / Discord.
	std::filesystem::path ResolveToAbsoluteGamePath(const std::filesystem::path& path)
	{
		if (path.is_absolute()) {
			return path;
		}
		wchar_t buffer[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
		if (length > 0 && length < MAX_PATH) {
			return std::filesystem::path(buffer).parent_path() / path;
		}
		std::error_code ec;
		return std::filesystem::absolute(path, ec);
	}

	void RunOnMainThread(std::function<void()> fn)
	{
		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask(std::move(fn));
		} else {
			fn();
		}
	}

	void CopySavedPathToClipboard(bool enabled, const std::filesystem::path& path)
	{
		if (!enabled || path.empty()) {
			return;
		}

		const auto absolutePath = ResolveToAbsoluteGamePath(path);
		std::error_code ec;
		if (!std::filesystem::exists(absolutePath, ec)) {
			logger::warn("Screenshot not found for clipboard: {}", Util::PathHelpers::ToUtf8(absolutePath));
			return;
		}
		if (std::filesystem::file_size(absolutePath, ec) == 0) {
			logger::warn("Screenshot file is empty, skipping clipboard: {}", Util::PathHelpers::ToUtf8(absolutePath));
			return;
		}

		if (!Util::CopyFileToClipboard(absolutePath)) {
			logger::warn("Screenshot saved but clipboard copy failed.");
		}
	}

	// Resolves the slot's underlying texture, falling back to QueryInterface on
	// SRV/RTV when slot.texture is null (kFRAMEBUFFER on flat aliases the swap-
	// chain backbuffer that way). `holder` keeps the QI refcount alive across
	// the caller's use of the returned pointer.
	ID3D11Texture2D* ResolveSlotTexture(
		const RE::BSGraphics::RenderTargetData& slot,
		winrt::com_ptr<ID3D11Texture2D>& holder)
	{
		if (slot.texture) {
			return REX::W32::AsReal(slot.texture);
		}
		auto resolveFromView = [&](ID3D11View* view) -> ID3D11Texture2D* {
			if (!view) {
				return nullptr;
			}
			winrt::com_ptr<ID3D11Resource> resource;
			view->GetResource(resource.put());
			if (!resource) {
				return nullptr;
			}
			if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), holder.put_void()))) {
				return nullptr;
			}
			return holder.get();
		};
		if (auto* tex = resolveFromView(REX::W32::AsReal(slot.SRV))) {
			return tex;
		}
		return resolveFromView(REX::W32::AsReal(slot.RTV));
	}

	// ApplyHDR has encoded the back buffer before the actual Present.
	ID3D11Texture2D* ResolveDisplayedBackBuffer(winrt::com_ptr<ID3D11Texture2D>& holder)
	{
		if (!globals::d3d::swapChain) {
			return nullptr;
		}

		winrt::com_ptr<ID3D11Texture2D> backBuffer;
		if (FAILED(globals::d3d::swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), backBuffer.put_void()))) {
			return nullptr;
		}
		holder = std::move(backBuffer);
		return holder.get();
	}

	bool IsFlatHdrScreenshotCapture()
	{
		return globals::features::hdrDisplay.loaded &&
		       globals::features::hdrDisplay.IsHDREnabledForFrame();
	}

	// Picks the capture source:
	//   HDR + CS menu open -> clean HDR composite (no UI, no menu blur): the render graph's.
	//   HDR                -> swap-chain back buffer after ApplyHDR.
	//   otherwise          -> kFRAMEBUFFER (tonemapped UNORM).
	// forCapture: false for the crop preview, which with HDR and the menu open shows the last composite.
	CaptureSource SelectCaptureSource(winrt::com_ptr<ID3D11Texture2D>& holder, bool forCapture, std::int32_t a_engineTarget = -1)
	{
		CaptureSource src;
		auto* renderer = CS_ENGINE_READ(Renderer, CapturePoint, globals::game::renderer);
		if (!renderer) {
			return src;
		}

		// A face of the water reflection cube: the cube texture, copied from the face's array slice.
		if (a_engineTarget >= ScreenshotFeature::kCubeFaceTarget && a_engineTarget < ScreenshotFeature::kCubeFaceTarget + 6) {
			auto& cube = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
			if (cube.texture) {
				src.texture = REX::W32::AsReal(cube.texture);
				src.srv = REX::W32::AsReal(cube.SRV);
				src.needsPreviewCache = true;
				src.description = "a face of the water reflection cube (the request's)";
				src.importName = "screenshot.cube";
				src.cubeFace = a_engineTarget - ScreenshotFeature::kCubeFaceTarget;
				return src;
			}
			src.description = "the frame's source: the reflection cube has no texture";
			return src;
		}
		// A request for an engine render target (RequestCapture's a_engineTarget) comes before every source of the frame. A target with
		// no memory in the render graph's modes (EngineTargetSet) is never imported: its use is fatal there, so the frame's source is
		// shot instead.
		if (a_engineTarget >= 0 && a_engineTarget < RE::RENDER_TARGETS::kTOTAL &&
			!RenderGraph::Engine::Targets::Unbacked(RenderGraph::Engine::Targets::Colour(static_cast<std::uint32_t>(a_engineTarget)))) {
			auto& target = renderer->GetRuntimeData().renderTargets[a_engineTarget];
			if (auto* texture = ResolveSlotTexture(target, holder)) {
				src.texture = texture;
				src.srv = REX::W32::AsReal(target.SRV);
				src.needsPreviewCache = true;
				src.description = "an engine target (the request's)";
				src.engineTarget = a_engineTarget;
				src.importName = "screenshot.target";
				return src;
			}
			// No texture behind it this frame (not created, or a slot the graph does not resolve): the request's capture takes the
			// frame's source instead, which its description names.
			static std::atomic_flag logged;
			if (!logged.test_and_set())
				logger::warn("[Screenshot] engine target {} has no texture to read; the capture takes the frame's source instead (logged once)", a_engineTarget);
			src.description = "the frame's source: the requested engine target has no texture";
		}

		if (IsFlatHdrScreenshotCapture()) {
			// The graph composed the scene alone this frame, since the menu is open (HDRDisplayPasses::Compose).
			if (forCapture && Menu::GetSingleton()->IsOpen()) {
				if (auto* clean = HDRDisplayPasses::Get().CleanOutputThisFrame()) {
					src.texture = clean;
					src.description = "HDR clean composite on the render graph (no UI, no menu blur)";
					src.importName = "screenshot.hdr-clean";
					return src;
				}
			}
			auto& hdr = globals::features::hdrDisplay;
			if (!hdr.outputTexture)
				return src;
			if (!forCapture && Menu::GetSingleton()->IsOpen() && hdr.outputTexture->srv) {
				src.texture = hdr.outputTexture->resource.get();
				src.srv = hdr.outputTexture->srv.get();
				src.description = "HDR composite";
				return src;
			}
		}

		if (!IsFlatHdrScreenshotCapture()) {
			if (forCapture && ScreenshotPasses::Get().HasFreshCleanScene()) {
				src.graphCleanScene = true;
				src.description = "Pre-UI scene snapshot on the render graph (no HUD, no menu blur)";
				return src;
			}
			if (auto* clean = globals::features::screenshotFeature.GetFreshCleanScene()) {
				src.texture = clean;
				src.description = "Pre-UI scene snapshot (no HUD, no menu blur)";
				return src;
			}
		}

		// Generated frames are made by the presenter, after the back buffer: the back buffer is the composite.
		if (IsFlatHdrScreenshotCapture()) {
			src.texture = ResolveDisplayedBackBuffer(holder);
			src.needsPreviewCache = true;
			src.description = "Swap chain back buffer (display composite)";
			src.importName = "screenshot.back-buffer";
			return src;
		}

		// CS_ORG_SHOT_TARGET=<n> (a diagnostic): the shot copies engine render target n instead of the framebuffer, as it is at the
		// capture point.
		static const auto shotTarget = static_cast<std::int32_t>(Switches::Number("CS_ORG_SHOT_TARGET", RE::RENDER_TARGETS::kFRAMEBUFFER));
		if (shotTarget != RE::RENDER_TARGETS::kFRAMEBUFFER && shotTarget >= 0 && shotTarget < RE::RENDER_TARGETS::kTOTAL) {
			auto& target = renderer->GetRuntimeData().renderTargets[shotTarget];
			if (auto* texture = ResolveSlotTexture(target, holder)) {
				src.texture = texture;
				src.srv = REX::W32::AsReal(target.SRV);
				src.needsPreviewCache = true;
				src.description = "an engine target (CS_ORG_SHOT_TARGET)";
				src.engineTarget = shotTarget;
				src.importName = "screenshot.target";
				return src;
			}
		}
		auto& slot = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kFRAMEBUFFER];
		src.texture = ResolveSlotTexture(slot, holder);
		src.srv = REX::W32::AsReal(slot.SRV);
		src.needsPreviewCache = true;
		if (a_engineTarget < 0)
			src.description = "kFRAMEBUFFER";
		src.engineTarget = static_cast<std::int32_t>(RE::RENDER_TARGETS::kFRAMEBUFFER);
		src.importName = "screenshot.framebuffer";
		return src;
	}

	/** @brief A selected source's size and format. False, logged, when there is none. */
	bool DescribeSource(const CaptureSource& a_source, D3D11_TEXTURE2D_DESC& a_desc)
	{
		logger::debug("Capturing from {}", a_source.description);
		const auto* cleanDesc = a_source.graphCleanScene ? ScreenshotPasses::Get().CleanSceneDesc() : nullptr;
		if (cleanDesc) {
			a_desc = *cleanDesc;
		} else if (a_source.texture) {
			a_source.texture->GetDesc(&a_desc);
		} else {
			logger::error("Failed to acquire screenshot source texture ({}).", a_source.description);
			return false;
		}
		return true;
	}

	ScreenshotPasses::Source PassSource(const CaptureSource& a_source)
	{
		return { .texture = a_source.texture,
			.srv = a_source.srv,
			.engineTarget = a_source.engineTarget,
			.importName = a_source.importName,
			.cleanScene = a_source.graphCleanScene,
			.cubeFace = a_source.cubeFace };
	}

	// True when our hotkey is the single PrintScreen key vanilla binds. Anything
	// else (different key, chord, modifier) means the user wants both ours and
	// vanilla independently.
	bool HotkeyCollidesWithVanilla()
	{
		const auto& combo = Menu::GetSingleton()->GetSettings().ScreenshotKey;
		return combo.size() == 1 &&
		       combo[0].GetDevice() == InputDeviceType::Keyboard &&
		       combo[0].GetKey() == VK_SNAPSHOT;
	}

	// Forces BlendEnable=FALSE and opaque alpha for the preview Image draw.
	// Paired with ImDrawCallback_ResetRenderState queued by Subrect::DrawEditor.
	void OpaquePreviewBlendCallback(const ImDrawList*, const ImDrawCmd*)
	{
		const bool writeAlpha = IsFlatHdrScreenshotCapture() && Menu::GetSingleton()->IsOpen();

		static winrt::com_ptr<ID3D11BlendState> rgbBlend;
		static winrt::com_ptr<ID3D11BlendState> rgbaBlend;
		auto& blend = writeAlpha ? rgbaBlend : rgbBlend;
		if (!blend) {
			D3D11_BLEND_DESC desc{};
			desc.RenderTarget[0].BlendEnable = FALSE;
			desc.RenderTarget[0].RenderTargetWriteMask =
				D3D11_COLOR_WRITE_ENABLE_RED |
				D3D11_COLOR_WRITE_ENABLE_GREEN |
				D3D11_COLOR_WRITE_ENABLE_BLUE |
				(writeAlpha ? D3D11_COLOR_WRITE_ENABLE_ALPHA : 0);
			globals::d3d::device->CreateBlendState(&desc, blend.put());
		}
		if (blend) {
			globals::d3d::context->OMSetBlendState(blend.get(), nullptr, 0xFFFFFFFF);
		}
	}

	std::filesystem::path BuildScreenshotPath(const std::string& screenshotPath, const char* extension)
	{
		SYSTEMTIME st;
		GetLocalTime(&st);
		char buf[80];
		snprintf(buf, sizeof(buf), "CS_%04d-%02d-%02d_%02d-%02d-%02d_%03d%s",
			st.wYear, st.wMonth, st.wDay,
			st.wHour, st.wMinute, st.wSecond,
			st.wMilliseconds,
			extension);
		return ResolveToAbsoluteGamePath(std::filesystem::path(screenshotPath) / buf);
	}

	struct HdrFormatInfo
	{
		DXGI_FORMAT dxgi;
		sk_hdr_png::format png;
		size_t bytesPerPixel;
	};

	constexpr HdrFormatInfo kHdrFormats[] = {
		{ DXGI_FORMAT_R10G10B10A2_UNORM, sk_hdr_png::format::r10g10b10a2_unorm, 4 },
		{ DXGI_FORMAT_R16G16B16A16_FLOAT, sk_hdr_png::format::r16g16b16a16_pq, 8 },
	};

	const HdrFormatInfo* LookupHdrFormat(DXGI_FORMAT format)
	{
		for (const auto& info : kHdrFormats) {
			if (info.dxgi == format) {
				return &info;
			}
		}
		return nullptr;
	}

	bool IsHdrCaptureFormat(DXGI_FORMAT format)
	{
		return LookupHdrFormat(format) != nullptr;
	}

	// sk_hdr_png requires 16-byte aligned pixel memory.
	bool CopyToAlignedPixelBuffer(
		const DirectX::Image& image,
		size_t bytesPerPixel,
		void*& outAligned,
		size_t& outByteSize)
	{
		if (bytesPerPixel == 0) {
			return false;
		}

		const size_t tightRowBytes = static_cast<size_t>(image.width) * bytesPerPixel;
		outByteSize = tightRowBytes * image.height;

		outAligned = _aligned_malloc(outByteSize, 16);
		if (!outAligned) {
			return false;
		}

		auto* dest = static_cast<uint8_t*>(outAligned);
		const auto* src = image.pixels;
		for (size_t row = 0; row < image.height; ++row) {
			memcpy(dest + row * tightRowBytes, src + row * image.rowPitch, tightRowBytes);
		}
		return true;
	}

	bool SaveHdrPng(
		const DirectX::ScratchImage& image,
		const std::filesystem::path& outputPath,
		int quantizationBits,
		DXGI_FORMAT format)
	{
		const DirectX::Image* firstImage = image.GetImage(0, 0, 0);
		const HdrFormatInfo* hdrInfo = firstImage ? LookupHdrFormat(format) : nullptr;
		if (!firstImage || !hdrInfo || firstImage->format != format) {
			return false;
		}

		void* alignedPixels = nullptr;
		size_t byteSize = 0;
		if (!CopyToAlignedPixelBuffer(*firstImage, hdrInfo->bytesPerPixel, alignedPixels, byteSize)) {
			return false;
		}

		const bool saved = sk_hdr_png::write_image_to_disk(
			outputPath.wstring().c_str(),
			static_cast<unsigned int>(firstImage->width),
			static_cast<unsigned int>(firstImage->height),
			alignedPixels,
			quantizationBits,
			hdrInfo->png,
			false);

		_aligned_free(alignedPixels);
		return saved;
	}

	/** @brief Removes the cICP chunk from a PNG; Discord misreads it, while the iCCP profile still describes the HDR colour space. */
	bool StripPngCicpChunk(const std::filesystem::path& path)
	{
		constexpr size_t kPngSignatureSize = 8;
		constexpr size_t kChunkTypeOffset = 4;
		constexpr size_t kChunkOverhead = 12;  // length + type + CRC

		std::error_code ec;
		const auto fileSize = std::filesystem::file_size(path, ec);
		if (ec) {
			return false;
		}
		std::string data(fileSize, '\0');
		{
			std::ifstream file(path, std::ios::binary);
			if (!file.read(data.data(), static_cast<std::streamsize>(data.size()))) {
				return false;
			}
		}

		for (size_t offset = kPngSignatureSize; offset + kChunkOverhead <= data.size();) {
			uint32_t length;
			std::memcpy(&length, &data[offset], sizeof(length));
			const size_t chunkSize = kChunkOverhead + _byteswap_ulong(length);
			const auto* type = &data[offset + kChunkTypeOffset];
			// cICP must precede IDAT, so stop there.
			if (offset + chunkSize > data.size() || std::memcmp(type, "IDAT", 4) == 0) {
				return false;
			}
			if (std::memcmp(type, "cICP", 4) == 0) {
				data.erase(offset, chunkSize);
				return Util::FileHelpers::WriteFileAtomically(path, data, "HDR screenshot");
			}
			offset += chunkSize;
		}
		return false;
	}

	bool SaveSdrScreenshot(
		DirectX::ScratchImage& image,
		const std::filesystem::path& outputPath,
		bool saveAsPng)
	{
		DirectX::ScratchImage convertedImage;
		const DirectX::Image* saveImage = PrepareSdrImage(image, convertedImage);
		if (!saveImage) {
			return false;
		}

		const GUID& codec = saveAsPng ?
		                        DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG) :
		                        DirectX::GetWICCodec(DirectX::WIC_CODEC_BMP);
		return SUCCEEDED(DirectX::SaveToWICFile(
			*saveImage,
			DirectX::WIC_FLAGS_FORCE_SRGB,
			codec,
			outputPath.c_str()));
	}

	bool SaveScreenshotToDisk(
		DirectX::ScratchImage& image,
		const std::filesystem::path& outputPath,
		DXGI_FORMAT format,
		int hdrPngBitDepth,
		bool saveAsHdrPng,
		bool saveAsHdrAvif,
		bool saveAsSdrPng)
	{
		if (saveAsHdrAvif) {
			const auto* firstImage = image.GetImage(0, 0, 0);
			return firstImage && Screenshot::SaveHdrAvif(*firstImage, outputPath);
		}
		if (saveAsHdrPng) {
			return SaveHdrPng(image, outputPath, hdrPngBitDepth, format);
		}
		return SaveSdrScreenshot(image, outputPath, saveAsSdrPng);
	}

}

ScreenshotFeature::~ScreenshotFeature() = default;

bool ScreenshotFeature::IsInMenu() const
{
	return true;
}

void ScreenshotFeature::PostPostLoad()
{
	ApplyVanillaScreenshotSetting();
}

void ScreenshotFeature::SetupResources()
{
	ScreenshotPasses::Get().Setup();
}

void ScreenshotFeature::ApplyVanillaScreenshotSetting()
{
	// Toggles the in-memory value only; Skyrim.ini on disk is never rewritten. An INI value is game state: game thread.
	GameThread::Write(GameWrite::kScreenshotIni, [this, disable = disableVanillaScreenshot] {
		auto* setting = CS_ENGINE_READ(Ini, Other, RE::GetINISetting("bAllowScreenShot:Display"));
		if (!setting || setting->GetType() != RE::Setting::Type::kBool)
			return;
		if (!vanillaScreenshotDefault)
			vanillaScreenshotDefault = setting->GetBool();
		const bool allow = disable ? false : *vanillaScreenshotDefault;
		if (setting->GetBool() != allow) {
			setting->data.b = allow;
			logger::info("[Screenshot] Vanilla screenshots {}", allow ? "enabled" : "disabled");
		}
	});
}

void ScreenshotFeature::SuppressVanillaMultiScreenshot() const
{
	// The engine's Multi-Screenshot toggle ignores bAllowScreenShot, so the queued request is cleared directly.
	if (!disableVanillaScreenshot)
		return;
	if (auto* controls = CS_ENGINE_READ(UI, RecordTime, RE::MenuControls::GetSingleton()); controls && controls->screenshotHandler)
		controls->screenshotHandler->multiScreenshotQueued = false;
}

void ScreenshotFeature::LoadSettings(json& a_json)
{
	if (a_json.contains("ScreenshotPath"))
		screenshotPath = a_json["ScreenshotPath"];
	if (a_json.contains("ApplyCropToScreenshot"))
		applyCropToScreenshot = a_json["ApplyCropToScreenshot"];
	if (a_json.contains("HdrPngBitDepth"))
		hdrPngBitDepth = std::clamp<unsigned int>(a_json["HdrPngBitDepth"], 7u, 16u);
	if (a_json.contains("HdrUseAvif") && a_json["HdrUseAvif"].is_boolean())
		hdrUseAvif = a_json["HdrUseAvif"];
	if (a_json.contains("FixDiscordHdr") && a_json["FixDiscordHdr"].is_boolean())
		fixDiscordHdr = a_json["FixDiscordHdr"];
	if (a_json.contains("SdrUsePng"))
		sdrUsePng = a_json["SdrUsePng"];
	if (a_json.contains("CopyToClipboard"))
		copyToClipboard = a_json["CopyToClipboard"];
	if (a_json.contains("DisableVanillaScreenshot") && a_json["DisableVanillaScreenshot"].is_boolean())
		disableVanillaScreenshot = a_json["DisableVanillaScreenshot"];

	subrect.LoadSettings(a_json);
	ApplyVanillaScreenshotSetting();
}

void ScreenshotFeature::SaveSettings(json& a_json)
{
	a_json["ScreenshotPath"] = screenshotPath;
	a_json["ApplyCropToScreenshot"] = applyCropToScreenshot;
	a_json["HdrPngBitDepth"] = hdrPngBitDepth;
	a_json["HdrUseAvif"] = hdrUseAvif;
	a_json["FixDiscordHdr"] = fixDiscordHdr;
	a_json["SdrUsePng"] = sdrUsePng;
	a_json["CopyToClipboard"] = copyToClipboard;
	a_json["DisableVanillaScreenshot"] = disableVanillaScreenshot;
	subrect.SaveSettings(a_json);
}

void ScreenshotFeature::DrawSettings()
{
	ImGui::TextWrapped("%s", T(TKEY("async_note"), "Capture and save run asynchronously without stalling the game."));

	const bool hdrCaptureAvailable = globals::features::hdrDisplay.loaded &&
	                                 globals::features::hdrDisplay.IsHDREnabledForFrame();

	if (hdrCaptureAvailable) {
		int hdrFormat = hdrUseAvif ? 1 : 0;
		ImGui::RadioButton(T(TKEY("hdr_png"), "HDR PNG"), &hdrFormat, 0);
		ImGui::SameLine();
		ImGui::RadioButton(T(TKEY("hdr_avif"), "HDR AVIF"), &hdrFormat, 1);
		hdrUseAvif = hdrFormat != 0;
		if (hdrUseAvif) {
			ImGui::TextWrapped("%s",
				T(TKEY("hdr_avif_note"),
					"Saves PQ/BT.2020 HDR with lossless 4:4:4 encoding. HDR10 pixels retain 10-bit precision; "
					"floating-point pixels are quantized to 12-bit. Encoding runs in the background and may take longer. "
					"Viewing requires HDR AVIF support."));
		} else {
			ImGui::TextWrapped("%s",
				T(TKEY("hdr_note"),
					"HDR enabled: saves the displayed frame as PNG with HDR10 metadata (48 bpp RGB, cICP/cLLi). "
					"Use an HDR-aware viewer such as Windows Photos (HDR on) or Special K SKIF."));
			ImGui::SliderInt(
				T(TKEY("hdr_bit_depth"), "HDR PNG bit depth"),
				reinterpret_cast<int*>(&hdrPngBitDepth),
				7,
				16,
				"%d-bit",
				ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(
					"%s", T(TKEY("hdr_bit_depth_tooltip"),
							  "Quantization for the 48 bpp RGB PNG payload. 11-bit is a good default; "
							  "higher values increase file size with diminishing returns."));
			ImGui::Checkbox(T(TKEY("fix_discord_hdr"), "Fix Discord HDR screenshots"), &fixDiscordHdr);
			if (auto _tt = Util::HoverTooltipWrapper())
				ImGui::Text(
					"%s", T(TKEY("fix_discord_hdr_tooltip"),
							  "Removes the cICP tag from HDR PNGs, which Discord misreads and shows washed out.\n"
							  "The embedded ICC profile still describes the HDR colour space."));
		}
	} else {
		ImGui::TextWrapped("%s",
			T(TKEY("sdr_note"),
				"Enable HDR Display to capture HDR PNG or AVIF screenshots with HDR10 metadata. "
				"SDR captures use the lossless format selected below."));
	}

	if (Util::Button(T(TKEY("take_screenshot"), "Take Screenshot Now"))) {
		captureRequested = true;
	}
	ImGui::SameLine();
	ImGui::Checkbox(T(TKEY("apply_crop"), "Apply crop"), &applyCropToScreenshot);

	ImGui::SeparatorText(T(TKEY("output"), "Output"));

	ImGui::Checkbox(T(TKEY("copy_to_clipboard"), "Copy saved file to clipboard"), &copyToClipboard);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("copy_to_clipboard_tooltip"), "Places the saved screenshot on the clipboard as a file (paste in Explorer or attach in chat apps)."));

	if (!hdrCaptureAvailable) {
		int sdrFormat = sdrUsePng ? 1 : 0;
		ImGui::RadioButton(T(TKEY("format_bmp"), "BMP (lossless)"), &sdrFormat, 0);
		ImGui::SameLine();
		ImGui::RadioButton(T(TKEY("format_png"), "PNG (lossless)"), &sdrFormat, 1);
		sdrUsePng = sdrFormat != 0;
	}

	char buf[260];
	strncpy_s(buf, sizeof(buf), screenshotPath.c_str(), _TRUNCATE);
	ImGui::PushItemWidth(-FLT_MIN - 120.0f);
	if (ImGui::InputText("##ScreenshotFolder", buf, sizeof(buf))) {
		screenshotPath = buf;
	}
	ImGui::PopItemWidth();
	ImGui::SameLine();
	const bool canOpen = !screenshotPath.empty();
	ImGui::BeginDisabled(!canOpen);
	if (Util::Button(T(TKEY("open"), "Open"))) {
		std::error_code ec;
		std::filesystem::create_directories(screenshotPath, ec);
		ShellExecuteA(nullptr, "open", screenshotPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	ImGui::EndDisabled();
	ImGui::SameLine();
	ImGui::Text("%s", T(TKEY("folder"), "Folder"));
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("folder_tooltip"),
							  "Relative paths resolve against the Skyrim install dir.\n"
							  "Absolute paths (e.g. D:\\Captures) save there directly."));
	}

	auto& menuSettings = Menu::GetSingleton()->GetSettings();
	Util::InputComboWidget(
		T(TKEY("hotkey"), "Hotkey"),
		menuSettings.ScreenshotKey,
		Menu::GetSingleton()->settingScreenshotKey,
		"Change##ScreenshotFeature");

	if (ImGui::Checkbox(T(TKEY("disable_vanilla"), "Disable vanilla screenshots"), &disableVanillaScreenshot))
		ApplyVanillaScreenshotSetting();
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("disable_vanilla_tooltip"),
							  "Suppresses Skyrim's built-in PrintScreen capture while the game is running.\n"
							  "Skyrim.ini is not modified; unchecking restores its bAllowScreenShot value."));

	if (!disableVanillaScreenshot && vanillaScreenshotDefault.value_or(false) && HotkeyCollidesWithVanilla()) {
		Util::Text::WrappedWarning(
			T(TKEY("hotkey_collision_vanilla"),
				"This hotkey collides with vanilla PrintScreen; both saves will fire. "
				"Enable \"Disable vanilla screenshots\" above, or pick a different hotkey."));
	}

	ImGui::SeparatorText(T(TKEY("crop"), "Crop"));

	// Preview reflects what Capture() would save; asks next frame's pre-UI hook for a snapshot.
	previewVisible = true;
	winrt::com_ptr<ID3D11Texture2D> previewTextureKeepAlive;
	const auto src = SelectCaptureSource(previewTextureKeepAlive, /*forCapture=*/false);

	ID3D11ShaderResourceView* previewView = src.srv;
	if (src.texture && (src.needsPreviewCache || !previewView)) {
		EnsurePreviewCache(src.texture);
		if (previewCacheSRV && previewCacheTexture) {
			globals::d3d::context->CopySubresourceRegion(
				previewCacheTexture.get(), 0, 0, 0, 0, src.texture, 0, nullptr);
			previewView = previewCacheSRV.get();
		}
	}

	subrect.DrawEditor(previewView, src.texture, 1.0f, 0.0f, OpaquePreviewBlendCallback);
}

void ScreenshotFeature::EnsurePreviewCache(ID3D11Texture2D* sourceTexture)
{
	if (!sourceTexture) {
		return;
	}
	D3D11_TEXTURE2D_DESC srcDesc{};
	sourceTexture->GetDesc(&srcDesc);

	// Reuse the cache when the source dimensions/format haven't changed.
	if (previewCacheTexture) {
		D3D11_TEXTURE2D_DESC cacheDesc{};
		previewCacheTexture->GetDesc(&cacheDesc);
		if (cacheDesc.Width == srcDesc.Width &&
			cacheDesc.Height == srcDesc.Height &&
			cacheDesc.Format == srcDesc.Format) {
			return;
		}
		previewCacheSRV = nullptr;
		previewCacheTexture = nullptr;
	}

	// SRV-readable copy. Match source format for CopySubresourceRegion compatibility.
	D3D11_TEXTURE2D_DESC cacheDesc = srcDesc;
	cacheDesc.MipLevels = 1;
	cacheDesc.ArraySize = 1;
	cacheDesc.SampleDesc.Count = 1;
	cacheDesc.SampleDesc.Quality = 0;
	cacheDesc.Usage = D3D11_USAGE_DEFAULT;
	cacheDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	cacheDesc.CPUAccessFlags = 0;
	cacheDesc.MiscFlags = 0;

	if (FAILED(globals::d3d::device->CreateTexture2D(&cacheDesc, nullptr, previewCacheTexture.put()))) {
		previewCacheTexture = nullptr;
		return;
	}
	Util::SetResourceName(previewCacheTexture.get(), "Screenshot::PreviewCache");
	if (FAILED(globals::d3d::device->CreateShaderResourceView(
			previewCacheTexture.get(), nullptr, previewCacheSRV.put()))) {
		previewCacheSRV = nullptr;
		previewCacheTexture = nullptr;
		return;
	}
	Util::SetResourceName(previewCacheSRV.get(), "Screenshot::PreviewCache SRV");
}

void ScreenshotFeature::Reset()
{
	if (previewCacheTexture && !Menu::GetSingleton()->IsOpen()) {
		previewCacheSRV = nullptr;
		previewCacheTexture = nullptr;
	}
}

void ScreenshotFeature::SnapshotCleanScene()
{
	const bool previewWanted = std::exchange(previewVisible, false);
	// The render graph took this frame's capture snapshot already.
	const bool captureWanted = captureRequested && !ScreenshotPasses::Get().HasFreshCleanScene();
	if (!loaded || !(captureWanted || previewWanted) || IsFlatHdrScreenshotCapture() || !CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)) {
		if (cleanSceneTexture && globals::state->frameCount - cleanSceneFrame > 600)
			cleanSceneTexture.reset();
		return;
	}

	winrt::com_ptr<ID3D11Texture2D> sceneKeepAlive;
	auto* scene = ResolveSlotTexture(CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kFRAMEBUFFER], sceneKeepAlive);
	if (!scene)
		return;

	D3D11_TEXTURE2D_DESC desc{};
	scene->GetDesc(&desc);
	if (!cleanSceneTexture || cleanSceneTexture->desc.Width != desc.Width || cleanSceneTexture->desc.Height != desc.Height || cleanSceneTexture->desc.Format != desc.Format) {
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.SampleDesc.Count = 1;
		desc.SampleDesc.Quality = 0;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = 0;
		desc.CPUAccessFlags = 0;
		desc.MiscFlags = 0;
		cleanSceneTexture = std::make_unique<Texture2D>(desc, "Screenshot::CleanScene");
	}
	globals::d3d::context->CopyResource(cleanSceneTexture->resource.get(), scene);
	cleanSceneFrame = globals::state->frameCount;
}

ID3D11Texture2D* ScreenshotFeature::GetFreshCleanScene() const
{
	return cleanSceneTexture && cleanSceneFrame == globals::state->frameCount ? cleanSceneTexture->resource.get() : nullptr;
}

void ScreenshotFeature::SnapshotCleanSceneOnGraph()
{
	if (!loaded || !captureRequested || IsFlatHdrScreenshotCapture() || !ScreenshotPasses::Get().IsActive())
		return;
	// A frame it does not copy, such as before the copy's first build switches in, falls back to SnapshotCleanScene's copy.
	(void)ScreenshotPasses::Get().SnapshotCleanScene();
}

bool ScreenshotFeature::HasFreshCleanScene() const
{
	return GetFreshCleanScene() || ScreenshotPasses::Get().HasFreshCleanScene();
}

void ScreenshotFeature::ProcessCaptureRequest()
{
	// A deferred or waiting capture keeps the path it was requested with.
	if (!captureDeferred && !captureWaiting) {
		captureOutputPath.clear();
		captureKeep.reset();
		captureEngineTarget = -1;
		std::lock_guard lock(requestedPathsMutex);
		// A request waits for a frame that renders the snapshot it names.
		if (!requestedPaths.empty() &&
			!ScreenshotBurst::Taker::HoldsQueue(*this) &&
			Snapshot::CurrentId() >= requestedPaths.front().minSnapshot) {
			captureOutputPath = std::move(requestedPaths.front().path);
			captureKeep = std::move(requestedPaths.front().keep);
			captureEngineTarget = requestedPaths.front().engineTarget;
			requestedPaths.pop();
			captureRequested = true;
		}
	}
	ScreenshotBurst::Taker::Step(*this);
	if (captureRequested.exchange(false)) {
		// Hotkeys and the button are handled after the UI draws, so the pre-UI snapshot needs a one-frame wait.
		// Scripted captures (RequestCapture) keep the frame they were asked for.
		if (!IsFlatHdrScreenshotCapture() && captureOutputPath.empty() && !HasFreshCleanScene() && !captureDeferred) {
			captureDeferred = true;
			captureRequested = true;
		} else {
			captureDeferred = false;
			captureWaiting = false;
			try {
				Capture();
			} catch (const std::exception& e) {
				logger::error("Screenshot capture failed: {}", e.what());
			} catch (...) {
				logger::error("Screenshot capture failed with an unknown exception.");
			}
			if (captureWaiting)
				captureRequested = true;
			ScreenshotBurst::Taker::LogShot(*this);
		}
	}
	// The render graph's readbacks: finished ones go to the screenshot lane.
	ScreenshotPasses::Get().Poll();
}

void ScreenshotFeature::EnqueueScreenshot(PendingScreenshot&& screenshot)
{
	// An encode is long CPU work; the file write is its tail.
	std::call_once(screenshotLaneMade, [this] {
		screenshotLane = new RenderGraph::Frame::JobLane<PendingScreenshot>({ "screenshot", RenderGraph::Frame::Executor::Background },
			[this](PendingScreenshot& a_screenshot) { ProcessScreenshot(a_screenshot); });
	});
	if (!screenshotLane->Post(std::move(screenshot)))
		throw std::runtime_error("the screenshot lane stopped");
}

void ScreenshotFeature::ProcessScreenshot(PendingScreenshot& a_screenshot)
{
	// WIC needs COM on the thread that encodes. A thread already in another apartment keeps it.
	const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	const struct ComScope
	{
		HRESULT result;
		~ComScope()
		{
			if (SUCCEEDED(result))
				CoUninitialize();
		}
	} comScope{ com };
	auto& screenshot = a_screenshot;
	if (ScreenshotBurst::Taker::Process(*this, screenshot))
		return;

	// A render-graph readback (ScreenshotPasses): its crop into the image here, off the render thread.
	if (!screenshot.readback.data.empty()) {
		// A resize adopted between the request and its copy gives a smaller frame: the copy holds that frame, so the crop shrinks to it.
		if (screenshot.cropX < screenshot.readback.width && screenshot.cropY < screenshot.readback.height &&
			(screenshot.cropX + screenshot.width > screenshot.readback.width || screenshot.cropY + screenshot.height > screenshot.readback.height)) {
			logger::info("Screenshot: the frame was resized before its copy; the {}x{} capture is saved at {}x{}", screenshot.width, screenshot.height,
				(std::min)(screenshot.width, screenshot.readback.width - screenshot.cropX), (std::min)(screenshot.height, screenshot.readback.height - screenshot.cropY));
			screenshot.width = (std::min)(screenshot.width, screenshot.readback.width - screenshot.cropX);
			screenshot.height = (std::min)(screenshot.height, screenshot.readback.height - screenshot.cropY);
		}
		const bool copied = ScreenshotPasses::Crop(screenshot.readback, screenshot.cropX, screenshot.cropY, screenshot.width, screenshot.height,
			screenshot.format, screenshot.image);
		const auto readbackWidth = screenshot.readback.width;
		const auto readbackHeight = screenshot.readback.height;
		screenshot.readback = {};
		if (!copied) {
			logger::error("Screenshot failed: the render graph's readback ({}x{}) does not hold the {}x{} capture at {},{}.",
				readbackWidth, readbackHeight, screenshot.width, screenshot.height, screenshot.cropX, screenshot.cropY);
			ShowInGameNotification("Screenshot failed - see CommunityShaders.log");
			return;
		}
	}

	// A reflection cube face's mean and peak colour, since its PNG clips the half floats.
	if (screenshot.cubeFace >= 0) {
		if (const auto* raw = screenshot.image.GetImage(0, 0, 0); raw && raw->format == DXGI_FORMAT_R16G16B16A16_FLOAT && raw->width && raw->height) {
			std::array<double, 3> sum{};
			std::array<float, 3> peak{};
			for (size_t y = 0; y < raw->height; ++y) {
				const auto* row = reinterpret_cast<const DirectX::PackedVector::HALF*>(raw->pixels + y * raw->rowPitch);
				for (size_t x = 0; x < raw->width; ++x)
					for (size_t c = 0; c < 3; ++c) {
						const float value = DirectX::PackedVector::XMConvertHalfToFloat(row[x * 4 + c]);
						sum[c] += value;
						peak[c] = (std::max)(peak[c], value);
					}
			}
			const double texels = double(raw->width) * raw->height;
			logger::info("[TEST] cube face {} ({}): mean {:.4f} {:.4f} {:.4f}, peak {:.3f} {:.3f} {:.3f}", screenshot.cubeFace, Util::PathHelpers::ToUtf8(screenshot.outputPath.filename()),
				sum[0] / texels, sum[1] / texels, sum[2] / texels, peak[0], peak[1], peak[2]);
		} else {
			logger::info("[TEST] cube face {} ({}): format {} has no mean here", screenshot.cubeFace, Util::PathHelpers::ToUtf8(screenshot.outputPath.filename()),
				raw ? static_cast<int>(raw->format) : -1);
		}
	}
	Util::FileHelpers::EnsureDirectoryExists(screenshot.outputPath.parent_path());

	const bool saveOk = SaveScreenshotToDisk(
		screenshot.image,
		screenshot.outputPath,
		screenshot.format,
		screenshot.hdrPngBitDepth,
		screenshot.saveAsHdrPng,
		screenshot.saveAsHdrAvif,
		screenshot.saveAsSdrPng);
	if (!saveOk) {
		logger::error(
			"Failed to save {} screenshot.",
			screenshot.saveAsHdrAvif ? "HDR AVIF" : (screenshot.saveAsHdrPng ? "HDR PNG" : "SDR"));
	}

	if (saveOk && screenshot.saveAsHdrPng && screenshot.fixDiscordHdr && !StripPngCicpChunk(screenshot.outputPath)) {
		logger::warn("Failed to strip cICP chunk from HDR PNG for Discord.");
	}

	if (saveOk) {
		CopySavedPathToClipboard(screenshot.copyToClipboard, screenshot.outputPath);
	}

	if (!saveOk) {
		ShowInGameNotification("Screenshot failed - see CommunityShaders.log");
	} else {
		logger::info("Saved screenshot to {}", Util::PathHelpers::ToUtf8(screenshot.outputPath));
		// A scripted capture's notification would show in the next one.
		if (screenshot.notify)
			ShowInGameNotification(std::format("Screenshot saved: {}",
				Util::PathHelpers::ToUtf8(screenshot.outputPath.filename())));
	}
	// A scripted capture is done (saved or failed): the file is whole or absent.
	if (!screenshot.notify && scriptedInFlight.load(std::memory_order_acquire) != 0)
		scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
}

void ScreenshotFeature::ShowInGameNotification(std::string message)
{
	// ShowHUDMessage must run on the game's main thread. Third arg dedupes spam-clicks.
	RunOnMainThread([msg = std::move(message)]() {
		RE::SendHUDMessage::ShowHUDMessage(msg.c_str(), nullptr, true);
	});
}

void ScreenshotFeature::Capture()
{
	std::string why;
	if (TakeCapture(why) || captureWaiting || captureOutputPath.empty())
		return;
	// The test runner's exit waits for every scripted capture, so a lost one is counted off.
	logger::error("[TEST] shot {} was lost ({}); it has no file", Util::PathHelpers::ToUtf8(captureOutputPath.filename()), why);
	if (scriptedInFlight.load(std::memory_order_acquire) != 0)
		scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
}

bool ScreenshotFeature::Prepare(PendingScreenshot& a_screenshot, const D3D11_TEXTURE2D_DESC& a_source, const std::filesystem::path& a_outputPath, std::string& a_why)
{
	a_screenshot.width = a_source.Width;
	a_screenshot.height = a_source.Height;
	// The whole source is copied, and the screenshot lane crops it.
	if (applyCropToScreenshot) {
		const auto region = subrect.GetPixelRegion(a_source.Width, a_source.Height);
		a_screenshot.cropX = region.x;
		a_screenshot.cropY = region.y;
		a_screenshot.width = region.w;
		a_screenshot.height = region.h;
	}

	// Match SelectCaptureSource: only the flat HDR back-buffer path uses HDR encoding.
	// Do not key off DXGI format alone — kFRAMEBUFFER can be float/HDR-sized in SDR mode.
	const bool flatHdrCapture = IsFlatHdrScreenshotCapture();
	if (flatHdrCapture && !IsHdrCaptureFormat(a_source.Format)) {
		logger::error("Unsupported HDR screenshot format: {}", static_cast<uint32_t>(a_source.Format));
		a_why = "unsupported HDR format";
		return false;
	}
	a_screenshot.format = a_source.Format;
	a_screenshot.saveAsHdrPng = flatHdrCapture && !hdrUseAvif;
	a_screenshot.saveAsHdrAvif = flatHdrCapture && hdrUseAvif;
	a_screenshot.saveAsSdrPng = !flatHdrCapture && sdrUsePng;
	a_screenshot.hdrPngBitDepth = static_cast<int>(hdrPngBitDepth);
	a_screenshot.fixDiscordHdr = fixDiscordHdr;

	const char* extension = a_screenshot.saveAsHdrAvif ? ".avif" : (a_screenshot.saveAsHdrPng || a_screenshot.saveAsSdrPng ? ".png" : ".bmp");
	a_screenshot.outputPath = a_outputPath.empty() ? BuildScreenshotPath(screenshotPath, extension) :
	                                                 std::filesystem::path(a_outputPath).replace_extension(extension);
	a_screenshot.copyToClipboard = copyToClipboard && a_outputPath.empty();
	a_screenshot.notify = a_outputPath.empty();
	return true;
}

bool ScreenshotFeature::TakeCapture(std::string& a_why)
{
	winrt::com_ptr<ID3D11Texture2D> sourceTextureKeepAlive;
	const auto src = SelectCaptureSource(sourceTextureKeepAlive, /*forCapture=*/true, captureEngineTarget);
	D3D11_TEXTURE2D_DESC srcDesc{};
	if (!DescribeSource(src, srcDesc)) {
		a_why = "no source";
		return false;
	}
	auto shared = std::make_shared<PendingScreenshot>();
	if (!Prepare(*shared, srcDesc, captureOutputPath, a_why))
		return false;
	shared->keep = captureKeep;
	shared->cubeFace = src.cubeFace;
	auto onPixels = [this, shared](ScreenshotPasses::Pixels&& a_pixels) {
		// A lost capture: a scripted one is done, with no file.
		if (a_pixels.data.empty()) {
			if (!shared->notify) {
				logger::error("[TEST] shot {} was lost on the render graph; it has no file", Util::PathHelpers::ToUtf8(shared->outputPath.filename()));
				if (scriptedInFlight.load(std::memory_order_acquire) != 0)
					scriptedInFlight.fetch_sub(1, std::memory_order_acq_rel);
			}
			return;
		}
		shared->readback = std::move(a_pixels);
		try {
			EnqueueScreenshot(std::move(*shared));
		} catch (const std::exception& e) {
			logger::error("Screenshot failed: could not hand off to the screenshot lane: {}", e.what());
		}
	};
	const auto taken = ScreenshotPasses::Get().Capture(PassSource(src), std::move(onPixels));
	if (taken == ScreenshotPasses::Taken::Yes) {
		logger::debug("Screenshot copied on the render graph from {}", src.description);
		return true;
	}
	if (taken == ScreenshotPasses::Taken::Busy) {
		captureWaiting = true;
		a_why = "render graph busy";
		return false;
	}
	logger::error("Screenshot failed: the render graph cannot copy {}.", src.description);
	a_why = "the render graph cannot copy its source";
	return false;
}

void ScreenshotFeature::RequestCapture(std::filesystem::path a_outputPath, std::uint64_t a_minSnapshot, std::int32_t a_engineTarget, std::shared_ptr<const void> a_keep)
{
	std::lock_guard lock(requestedPathsMutex);
	requestedPaths.push({ .path = std::move(a_outputPath), .minSnapshot = a_minSnapshot, .engineTarget = a_engineTarget, .keep = std::move(a_keep) });
	scriptedInFlight.fetch_add(1, std::memory_order_acq_rel);
}

#undef I18N_KEY_PREFIX

#include "Features/Screenshot/BurstTaker.inl"
