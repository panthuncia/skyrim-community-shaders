#pragma once

// The D3D11 device for other plugins (ForeignDraws), one implementation per native backend. Each makes the device, the overlay ring's
// textures (the side device writes them, native reads them) and the engine mirrors (native copies an engine texture into one, the side
// device reads it). ForeignDraws does the rest the same way for both.

#include <d3d10.h>
#include <d3d11.h>
#include <rhi.h>
#include <winrt/base.h>

#include <atomic>
#include <memory>

namespace RenderGraph::Engine::Tripwire::ForeignDraws::SideDevice
{
	/** @brief A texture both devices use, which rests in one state between their uses. */
	struct RingTexture
	{
		virtual ~RingTexture() = default;

		winrt::com_ptr<ID3D11Texture2D> texture;
		rhi::ResourcePtr image;
		// Common (Vulkan's GENERAL, D3D12's common state) or CopyDest.
		rhi::ResourceLayout rest = rhi::ResourceLayout::Common;
		// Whether what the side device does to it when making it is on the queue. Native writes it only after that.
		std::atomic<bool> made{ true };
	};

	/** @brief Made on the first foreign call; lives to the process's end. */
	class Backend
	{
	public:
		virtual ~Backend() = default;

		winrt::com_ptr<ID3D11Device> device;
		winrt::com_ptr<ID3D11DeviceContext> immediate;  // ID3D10Multithread protected

		/** @brief Null on failure (logged). */
		virtual std::shared_ptr<RingTexture> MakeRingTexture(const char* a_name, UINT a_width, UINT a_height) = 0;

		/**
		 * @brief An engine mirror at the size and format of a_source, the native image the engine texture is copied from, with a_desc's kind of
		 * binding. The format must match exactly, as the copy reinterprets nothing. a_sizeOfDesc takes the size from a_desc, for an engine
		 * texture whose image is one texel until its memory is wanted. Holds zeros at first. Null when it cannot be made (logged).
		 */
		virtual std::shared_ptr<RingTexture> MakeMirror(const char* a_name, const D3D11_TEXTURE2D_DESC& a_desc, rhi::Resource a_source, bool a_sizeOfDesc) = 0;

		/** @brief Around the side device's use on its immediate context. The caller flushes after EndUse. */
		virtual void BeginUse(RingTexture&) {}
		virtual void EndUse(RingTexture&) {}

		/** @brief Before the flush after a present's lists: gives the GPU work even when the lists hold none. */
		virtual void EnsureWork() {}
	};

	/**
	 * @brief The side immediate context's own lock (ID3D10Multithread). A plugin may hold it around its calls, and those take CS's locks. So
	 * code that uses the immediate context, or the device where that may use it, under a lock of CS's takes this first.
	 */
	class ContextLock
	{
	public:
		explicit ContextLock(Backend& a_side)
		{
			if (SUCCEEDED(a_side.immediate->QueryInterface(IID_PPV_ARGS(multithread.put()))))
				multithread->Enter();
		}
		~ContextLock()
		{
			if (multithread)
				multithread->Leave();
		}
		ContextLock(const ContextLock&) = delete;
		ContextLock& operator=(const ContextLock&) = delete;

	private:
		winrt::com_ptr<ID3D10Multithread> multithread;
	};

	/** @brief DXVK on the native Vulkan device. Null when it cannot be made (logged). */
	std::unique_ptr<Backend> MakeVulkan();

	/** @brief D3D11On12 on the native D3D12 device. Null when it cannot be made (logged). */
	std::unique_ptr<Backend> MakeD3D12();
}
