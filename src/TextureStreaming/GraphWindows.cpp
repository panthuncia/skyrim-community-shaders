// volk must precede every Vulkan header in this translation unit.
#include "Snapshot/Holders.h"
#include <rhi_interop_vulkan.h>

#include "TextureStreaming/GraphWindows.h"

#include "Utils/Switches.h"

#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/ImageImport.h"
#include "RenderGraph/ImageRegistry.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/Native/NativeInterop.h"
#include "RenderGraph/Relocation/Holders.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Utils/D3D.h"
#include "Vram/Attribution.h"

#include <OpenRenderGraph/DeviceMemory.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/Relocation.h>
#include <Resources/RelocationRecord.h>
#include <Resources/TextureDescription.h>
#include <rhi_helpers.h>

#include <atomic>
#include <chrono>
#include <format>
#include <mutex>

namespace TextureStreaming::GraphWindows
{
	namespace
	{
		/** @brief Done once its window is installed. */
		class Completion final : public PendingWindow
		{
		public:
			bool Done() const override
			{
				std::scoped_lock lock(mutex);
				return done;
			}

			void Subscribe(std::function<void()> a_wake) override
			{
				{
					std::scoped_lock lock(mutex);
					if (!done) {
						wakes.push_back(std::move(a_wake));
						return;
					}
				}
				a_wake();
			}

			void Finish()
			{
				std::vector<std::function<void()>> woken;
				{
					std::scoped_lock lock(mutex);
					if (done)
						return;
					done = true;
					woken.swap(wakes);
				}
				for (auto& wake : woken)
					wake();
			}

		private:
			mutable std::mutex mutex;
			bool done = false;
			std::vector<std::function<void()>> wakes;
		};

		/** @brief D3D11 objects go first, then the graph texture and memory once D3D11 is past them. */
		struct Retired
		{
			winrt::com_ptr<ID3D11ShaderResourceView> view;
			winrt::com_ptr<ID3D11Resource> d3d11;
			std::shared_ptr<org::ExternalTextureResource> texture;
			std::shared_ptr<org::memory::AllocatedResource> image;
		};

		/** @brief Handed to ReleaseAfterGpu. Members go in reverse, descriptors then memory. */
		struct GpuParts
		{
			std::shared_ptr<org::memory::AllocatedResource> image;
			std::shared_ptr<org::ExternalTextureResource> texture;
		};

		struct Staged
		{
			std::function<void(const std::shared_ptr<Window>&)> install;
			std::shared_ptr<Completion> completion;
			std::shared_ptr<Window> window;
		};

		struct State
		{
			std::mutex mutex;
			std::vector<std::shared_ptr<Staged>> staged;  // the workers'
			std::vector<Retired> retired;                 // any thread's
			std::vector<std::weak_ptr<Window>> live;      // every window made; expired ones pruned when it doubles
			std::size_t livePruneAt = 1024;
			std::atomic<bool> ready{ false };
			std::atomic<std::uint64_t> serial{ 0 };
			std::atomic<std::uint64_t> made{ 0 }, installFrames{ 0 }, installMicros{ 0 }, installMaxMicros{ 0 };
			std::atomic<std::uint64_t> frameTicks{ 0 };
			// Re-versions (Window::PrepareReversion, the relocation mover): prepared, shown in place of their window, refused for a
			// window no texture shows, and the bytes shown.
			std::atomic<std::uint64_t> movesPrepared{ 0 }, movesShown{ 0 }, movesUnshown{ 0 }, movedBytes{ 0 };
		};

		// Never destroyed, since a window let go during process exit still finds it.
		State& S()
		{
			static auto* state = new State;
			return *state;
		}

		[[maybe_unused]] const bool g_windowHolders = ::Snapshot::Holders::Register({ .name = "TextureStreaming.WindowsRetired", .bound = ::Snapshot::Holders::Bound::Frame, .side = ::Snapshot::Holders::Side::Any, .count = [] {
																						 auto& state = S();
																						 std::scoped_lock lock(state.mutex);
																						 return ::Snapshot::Holders::Count{ .items = state.retired.size() + state.staged.size() };
																					 },
			.holds = "a retired window waiting for the frame tick, or a staged one waiting to install" });
		[[maybe_unused]] const bool g_windowLiveHolders = ::Snapshot::Holders::Register({ .name = "TextureStreaming.WindowsLive", .bound = ::Snapshot::Holders::Bound::Record, .side = ::Snapshot::Holders::Side::Any, .count = [] {
																							 auto& state = S();
																							 std::scoped_lock lock(state.mutex);
																							 std::size_t live = 0;
																							 for (const auto& window : state.live)
																								 live += window.expired() ? 0 : 1;
																							 return ::Snapshot::Holders::Count{ .items = live };
																						 },
			.holds = "a live residency window of a streamed texture" });
	}

	/**
	* @brief One window: its memory, D3D11's wrap and view of it, and its graph texture with its bindless index. Immutable once shown.
	* The relocation mover moves it by a re-version (org::relocation::IReversion): a new window in new memory, copied on the GPU in the
	* frame boundary's relocation batch and then shown by the shell in place of this one, which goes once its imports let go of it, as a
	* window the streamer replaced does.
	*/
	class Window final : public org::relocation::IReversion, public std::enable_shared_from_this<Window>
	{
	public:
		std::shared_ptr<org::memory::AllocatedResource> image;
		winrt::com_ptr<ID3D11Resource> d3d11;
		winrt::com_ptr<ID3D11ShaderResourceView> view;
		std::shared_ptr<org::ExternalTextureResource> texture;
		// The texture's bindless index. The texture never moves in place, so it holds for the window's life.
		std::uint32_t index = 0;
		// What a re-version makes again: the window's description, path and owner label, and the streamer's shell.
		D3D11_TEXTURE2D_DESC desc{};
		std::string path;
		Shell shell;
		// When its shell stopped showing it (steady clock, ms), or 0.
		mutable std::atomic<std::int64_t> hiddenAtMs{ 0 };

		/** @brief The mover's worker. See IReversion: a copy of this window in new memory, shown at the commit if the shell still shows this one. */
		std::unique_ptr<org::relocation::Relocation> PrepareReversion(org::relocation::IgnoreReason& a_why) override;

		/** @brief Render thread, once nothing writes it any more: shown, or copied into. The mover may move it from now on. */
		void Seal()
		{
			texture->SetContentLifetime(rhi::ContentLifetime::Static);
			if (auto* record = image->Record())
				record->SetClass(org::relocation::Class::ReadOnly);
		}

		// Any thread. The render thread releases it in FrameTick.
		~Window()
		{
			// No import may find the texture after this.
			RenderGraph::ImageRegistry::Retire(texture.get());
			auto& state = S();
			std::scoped_lock lock(state.mutex);
			state.retired.push_back({ std::move(view), std::move(d3d11), std::move(texture), std::move(image) });
		}
	};

	namespace
	{
		std::string GraphName(std::uint64_t a_serial)
		{
			return std::format("cs.texstream.window-{}", a_serial);
		}

		/** @brief The window's memory from ORG's allocator, with an owner record so the mover sees it. Any thread. */
		std::shared_ptr<org::memory::AllocatedResource> AllocateWindow(const D3D11_TEXTURE2D_DESC& a_desc, const std::string& a_path, bool a_compact)
		{
			const auto format = rhi::helpers::ToRHI(a_desc.Format);
			if (format == rhi::Format::Unknown)
				return nullptr;
			rhi::ResourceDesc desc{};
			desc.contentLifetime = rhi::ContentLifetime::Persistent;
			desc.type = rhi::ResourceType::Texture2D;
			desc.heapType = rhi::HeapType::DeviceLocal;
			desc.resourceFlags = rhi::ResourceFlags::RF_None;
			desc.debugName = a_path.c_str();
			desc.texture.format = format;
			desc.texture.width = a_desc.Width;
			desc.texture.height = a_desc.Height;
			desc.texture.depthOrLayers = 1;
			desc.texture.mipLevels = static_cast<std::uint16_t>(a_desc.MipLevels);
			desc.texture.sampleCount = 1;
			rhi::ma::AllocationDesc allocation{};
			allocation.heapType = rhi::HeapType::DeviceLocal;
			// The spill pool first, system memory past the budget. A copy out of a draining block goes only where it stays.
			allocation.flags = rhi::ma::AllocationFlagSpillable;
			if (a_compact)
				allocation.flags |= rhi::ma::AllocationFlagCompaction;
			allocation.owner = Vram::GameTextureOwner(a_path);
			std::shared_ptr<org::memory::AllocatedResource> image;
			if (org::memory::CreateAllocatedResource(desc, allocation, image, true) != rhi::Result::Ok || !image)
				return nullptr;
			return image;
		}

		/**
		* @brief The wrap submits the mips' upload, so no graph pass copies them and the graph never rebuilds. Without mips
		* (a re-version) the image is left Undefined for the relocation batch's copy to discard. Any thread. The import is safe off the render thread, the same path
		* engine textures take.
		*/
		std::shared_ptr<Window> MakeWindow(const std::string& a_path, const D3D11_TEXTURE2D_DESC& a_desc, std::shared_ptr<org::memory::AllocatedResource> a_image,
			const std::vector<D3D11_SUBRESOURCE_DATA>* a_mips, Shell a_shell)
		{
			auto& runtime = RenderGraphRuntime::Get();
			auto* host = runtime.Host();
			if (!host)
				return nullptr;
			const auto name = GraphName(S().serial.fetch_add(1, std::memory_order_relaxed));
			NativeTextureWrap wrap{};
			wrap.dimension = D3D11_RESOURCE_DIMENSION_TEXTURE2D;
			wrap.width = a_desc.Width;
			wrap.height = a_desc.Height;
			wrap.depthOrArraySize = 1;
			wrap.mipLevels = a_desc.MipLevels;
			wrap.format = static_cast<std::uint32_t>(a_desc.Format);
			wrap.sampleCount = 1;
			wrap.bindFlags = D3D11_BIND_SHADER_RESOURCE;
			NativeResourceInfo info{};
			auto window = std::make_shared<Window>();
			window->desc = a_desc;
			window->path = a_path;
			window->shell = std::move(a_shell);
			// From here on the wrap's work may touch the image, so it goes only through the window's release.
			window->image = std::move(a_image);
			// A wrap without data would zero the image; the copy gives it its contents instead. With mips, FrameTick shows the window once
			// they are in.
			const auto flags = !a_mips ? RenderGraph::Engine::Native::WrapFlags::DeferInitialize : RenderGraph::Engine::Native::WrapFlags::ReadyLater;
			window->d3d11 = runtime.WrapTexture(window->image->Resource(), wrap, info, a_path.c_str(), a_mips ? a_mips->data() : nullptr, flags);
			if (!window->d3d11)
				return nullptr;
			if (FAILED(globals::d3d::device->CreateShaderResourceView(window->d3d11.get(), nullptr, window->view.put())))
				return nullptr;
			Util::SetResourceName(window->view.get(), "TextureStreaming::%s", a_path.c_str());

			const auto format = rhi::helpers::ToRHI(a_desc.Format);
			org::TextureDescription desc{};
			desc.contentLifetime = rhi::ContentLifetime::Persistent;
			desc.type = rhi::ResourceType::Texture2D;
			desc.format = format;
			desc.hasSRV = true;
			desc.srvFormat = format;
			// Read by its index alone, which names the whole chain. One descriptor slot a window, where a device may have only 65,535.
			desc.wholeChainSrvOnly = true;
			for (UINT mip = 0; mip < a_desc.MipLevels; ++mip)
				desc.imageDimensions.push_back({ (std::max)(a_desc.Width >> mip, 1u), (std::max)(a_desc.Height >> mip, 1u), 0, 0 });
			// No graph pass names it, so the graph never moves it out of its resting layout.
			window->texture = RenderGraph::ImportGraphTexture(org::host::Device(*host), info.image, desc, name.c_str());
			// Without a view its index would be another texture's.
			if (!window->texture || !window->texture->HasSRV())
				return nullptr;
			// A deferred wrap left the image Undefined, so the copy into it discards rather than reads a layout it never had.
			if (flags == RenderGraph::Engine::Native::WrapFlags::DeferInitialize)
				window->texture->SeedInitialLayout(rhi::ResourceLayout::Undefined);
			window->index = window->texture->GetSRVInfo(0).slot.index;
			// An import of the window's texture returns this one.
			RenderGraph::ImageRegistry::Register(reinterpret_cast<std::uint64_t>(info.image.image), { window->texture, nullptr,
																										std::make_shared<const org::TextureDescription>(desc), "ORGWindows", name, RenderGraph::ImageRegistry::Kind::Made });
			// The mover finds the window through its memory's record: the texture is the owner, and the window re-versions it.
			if (auto* record = window->image->Record()) {
				record->SetResourceID(window->texture->GetGlobalResourceID());
				record->SetOwner(window->texture);
				record->SetReversion(std::static_pointer_cast<org::relocation::IReversion>(window));
			}
			{
				auto& state = S();
				std::scoped_lock lock(state.mutex);
				if (state.live.size() >= state.livePruneAt) {
					std::erase_if(state.live, [](const std::weak_ptr<Window>& a_live) { return a_live.expired(); });
					state.livePruneAt = std::max<std::size_t>(1024, state.live.size() * 2);
				}
				state.live.push_back(window);
			}
			return window;
		}

		void ServiceRetired()
		{
			std::vector<Retired> retired;
			{
				auto& state = S();
				std::scoped_lock lock(state.mutex);
				retired.swap(state.retired);
			}
			auto& runtime = RenderGraphRuntime::Get();
			for (auto& parts : retired) {
				// The D3D11 objects go first, so ReleaseAfterGpu counts from after their last use.
				parts.view = nullptr;
				parts.d3d11 = nullptr;
				runtime.ReleaseAfterGpu(std::make_shared<GpuParts>(GpuParts{ std::move(parts.image), std::move(parts.texture) }));
			}
		}
	}

	std::unique_ptr<org::relocation::Relocation> Window::PrepareReversion(org::relocation::IgnoreReason& a_why)
	{
		using org::relocation::IgnoreReason;
		auto& state = S();
		if (!Available()) {
			a_why = IgnoreReason::Unsupported;
			return nullptr;
		}
		// Only a window a shell shows can be shown again elsewhere. One the streamer replaced waits for its imports to let it go.
		if (!shell.shows || !shell.replace || !shell.shows(*this)) {
			state.movesUnshown.fetch_add(1, std::memory_order_relaxed);
			a_why = IgnoreReason::Stale;
			return nullptr;
		}
		std::shared_ptr<Window> next;
		try {
			auto memory = AllocateWindow(desc, path, true);
			if (!memory) {
				a_why = IgnoreReason::NoRoom;
				return nullptr;
			}
			next = MakeWindow(path, desc, std::move(memory), nullptr, shell);
		} catch (const std::exception& e) {
			// A full descriptor heap. The window stays where it is.
			static std::atomic_flag logged;
			if (!logged.test_and_set())
				logger::warn("[TextureStreaming] {}: could not be moved: {} (logged once)", path, e.what());
			a_why = IgnoreReason::NoRoom;
			return nullptr;
		}
		if (!next) {
			a_why = IgnoreReason::Failed;
			return nullptr;
		}
		auto relocation = std::make_unique<org::relocation::Relocation>();
		relocation->resource = texture;
		relocation->copyTarget = next->texture;
		// The copy is queued behind this commit's work and runs later. The texture doesn't keep its memory, so a window let go meanwhile
		// must not take it along.
		relocation->retired = image;
		relocation->sizeBytes = image->Size();
		// Render thread, at a commit after the one that queued the copy: the shell shows the copy if it still shows this window, and DCLF re-imports it
		// as it does any new window. This window goes once its imports let go of it.
		relocation->adopt = [from = weak_from_this(), to = next]() {
			const auto self = from.lock();
			if (!self || !self->shell.replace(self, to))
				return false;
			to->Seal();
			if (auto* record = self->image->Record())
				record->MarkMovedAway();
			auto& moved = S();
			moved.movesShown.fetch_add(1, std::memory_order_relaxed);
			moved.movedBytes.fetch_add(self->image->Size(), std::memory_order_relaxed);
			return true;
		};
		state.movesPrepared.fetch_add(1, std::memory_order_relaxed);
		return relocation;
	}

	void FrameTick()
	{
		// Off the render thread, made windows wait for the main thread's next frame. The loading loop runs this too.
		if (!FrameAnchors::IsRenderOwner())
			return;
		auto& state = S();
		state.frameTicks.fetch_add(1, std::memory_order_relaxed);
		ServiceRetired();
		auto& runtime = RenderGraphRuntime::Get();
		const bool up = TextureStreaming::Enabled() && !TextureStreaming::FullMode() && runtime.IsActive();
		if (up != state.ready.load(std::memory_order_acquire)) {
			state.ready.store(up, std::memory_order_release);
			if (up)
				logger::info("[TextureStreaming] windows are made on the render graph: created with their mips in the native device's uploads, read by index");
		}
		std::vector<std::shared_ptr<Staged>> staged;
		{
			// The others stay for a later tick: a window is read by its index on any queue, so its mips must be in.
			std::scoped_lock lock(state.mutex);
			const auto waiting = std::ranges::stable_partition(state.staged,
				[](const auto& a_item) { return !a_item->window || !RenderGraph::Engine::Native::ContentsReady(a_item->window->d3d11.get()); });
			staged.assign(std::make_move_iterator(waiting.begin()), std::make_move_iterator(waiting.end()));
			state.staged.erase(waiting.begin(), waiting.end());
		}
		if (staged.empty())
			return;
		const auto start = std::chrono::steady_clock::now();
		// Their mips are in, so the shells may name them now.
		for (const auto& item : staged) {
			if (item->install)
				item->install(item->window);
			// Nothing writes it again.
			if (item->window)
				item->window->Seal();
			item->completion->Finish();
		}
		state.made.fetch_add(staged.size(), std::memory_order_relaxed);
		state.installFrames.fetch_add(1, std::memory_order_relaxed);
		const auto micros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
		state.installMicros.fetch_add(micros, std::memory_order_relaxed);
		if (micros > state.installMaxMicros.load(std::memory_order_relaxed))
			state.installMaxMicros.store(micros, std::memory_order_relaxed);
	}

	std::uint64_t FrameTicks()
	{
		return S().frameTicks.load(std::memory_order_relaxed);
	}

	bool Available()
	{
		return S().ready.load(std::memory_order_acquire);
	}

	ID3D11ShaderResourceView* ViewOf(const Window& a_window)
	{
		return a_window.view.get();
	}

	std::uint32_t IndexOf(const Window& a_window)
	{
		return a_window.index;
	}

	namespace
	{
		std::int64_t NowMs()
		{
			return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
		}
	}

	void NoteHidden(const Window& a_window)
	{
		a_window.hiddenAtMs.store(NowMs(), std::memory_order_relaxed);
	}

	std::vector<LiveWindow> LiveWindows()
	{
		std::vector<std::shared_ptr<Window>> held;
		{
			auto& state = S();
			std::scoped_lock lock(state.mutex);
			held.reserve(state.live.size());
			for (const auto& window : state.live)
				if (auto live = window.lock())
					held.push_back(std::move(live));
		}
		// Out of the lock: shows takes the texture's, and a window this list held last takes the state's as it goes.
		const auto now = NowMs();
		std::vector<LiveWindow> out;
		out.reserve(held.size());
		for (const auto& window : held) {
			const auto hidden = window->hiddenAtMs.load(std::memory_order_relaxed);
			out.push_back({ window->path, window->image ? window->image->Size() : 0, window->shell.shows && window->shell.shows(*window),
				hidden ? static_cast<double>(now - hidden) / 1000.0 : -1.0, window.use_count() - 1 });
		}
		return out;
	}

	Waiting WaitingForRelease()
	{
		auto& state = S();
		std::scoped_lock lock(state.mutex);
		Waiting waiting;
		for (const auto& parts : state.retired) {
			++waiting.count;
			waiting.bytes += parts.image ? parts.image->Size() : 0;
		}
		return waiting;
	}

	std::shared_ptr<PendingWindow> Queue(Upload a_upload, std::string& a_why)
	{
		// Gone only while the game exits.
		if (!RenderGraphRuntime::Get().Host())
			return nullptr;
		const auto shape = [&] {
			return std::format("{}x{}, {} mips, format {}", a_upload.desc.Width, a_upload.desc.Height, a_upload.desc.MipLevels, static_cast<std::uint32_t>(a_upload.desc.Format));
		};
		if (a_upload.mips.size() != a_upload.desc.MipLevels || a_upload.mips.empty())
			RenderGraph::Fatal("texture streaming", std::format("{}: a window with {} mips read ({})", a_upload.path, a_upload.mips.size(), shape()));
		auto image = AllocateWindow(a_upload.desc, a_upload.path, false);
		if (!image) {
			a_why = std::format("no memory for a window ({})", shape());
			return nullptr;
		}

		auto item = std::make_shared<Staged>();
		// The image goes with the window.
		item->window = MakeWindow(a_upload.path, a_upload.desc, std::move(image), &a_upload.mips, std::move(a_upload.shell));
		if (!item->window) {
			a_why = std::format("a window could not be shared with D3D11 and the render graph ({})", shape());
			return nullptr;
		}
		item->install = std::move(a_upload.install);
		item->completion = std::make_shared<Completion>();
		auto completion = item->completion;
		{
			auto& state = S();
			std::scoped_lock lock(state.mutex);
			state.staged.push_back(std::move(item));
		}
		return completion;
	}

	Counters GetCounters()
	{
		const auto& state = S();
		return { state.made.load(std::memory_order_relaxed), state.installFrames.load(std::memory_order_relaxed),
			state.installMicros.load(std::memory_order_relaxed), state.installMaxMicros.load(std::memory_order_relaxed),
			state.movesPrepared.load(std::memory_order_relaxed), state.movesShown.load(std::memory_order_relaxed),
			state.movesUnshown.load(std::memory_order_relaxed), state.movedBytes.load(std::memory_order_relaxed) };
	}
}
