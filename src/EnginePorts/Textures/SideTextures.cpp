#include "EnginePorts/Textures/SideTextures.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "EnginePorts/Tripwire/ForeignDraws.h"
#include "EnginePorts/Tripwire/ForeignDraws/EngineMirrors.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "RenderGraph/Async/Lanes.h"
#include "RenderGraph/Native/Native.h"
#include "Utils/D3D.h"
#include "Utils/Switches.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <utility>
#include <vector>

namespace RenderGraph::Engine::SideTextures
{
	namespace
	{
		namespace ForeignDraws = Tripwire::ForeignDraws;

		/** @brief One view's copy. */
		struct SideCopy
		{
			const ID3D11ShaderResourceView* view = nullptr;  // an identity
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			D3D11_TEXTURE2D_DESC texture{};
			std::uint64_t watch = 0;
			const std::chrono::steady_clock::time_point asked = std::chrono::steady_clock::now();

			std::mutex lock;
			std::shared_ptr<const Textures::Texture> current;
			bool settled = false;
			std::vector<std::function<void()>> waiters;

			~SideCopy() { ForeignDraws::UnwatchSideTexture(watch); }
		};

		RenderGraph::Frame::JobLane<std::function<void()>>& Lane()
		{
			// Never destroyed: a view may end while the process does.
			static auto* s_lane = new RenderGraph::Frame::JobLane<std::function<void()>>({ "plugin texture copies", RenderGraph::Frame::Executor::Preparation },
				[](std::function<void()>& a_job) { a_job(); });
			return *s_lane;
		}

		// {5C0E7B1D-93A4-4F6E-8D27-61B0F2C9A35E} is a followed view's SideCopy (CopyToken).
		constexpr GUID kCopyTag{ 0x5c0e7b1d, 0x93a4, 0x4f6e, { 0x8d, 0x27, 0x61, 0xb0, 0xf2, 0xc9, 0xa3, 0x5e } };

		/**
		 * @brief A followed view's private data, which holds its copy until the view dies. The copy then ends on the lane: the view may die
		 * under the side device's lock, and the end of a watch takes a lock under which that device is used.
		 */
		struct CopyToken final : IUnknown
		{
			std::atomic<ULONG> references{ 1 };
			std::shared_ptr<SideCopy> copy;

			HRESULT STDMETHODCALLTYPE QueryInterface(REFIID a_iid, void** a_out) override
			{
				if (!a_out)
					return E_POINTER;
				if (a_iid != __uuidof(IUnknown)) {
					*a_out = nullptr;
					return E_NOINTERFACE;
				}
				AddRef();
				*a_out = static_cast<IUnknown*>(this);
				return S_OK;
			}
			ULONG STDMETHODCALLTYPE AddRef() override { return references.fetch_add(1, std::memory_order_relaxed) + 1; }
			ULONG STDMETHODCALLTYPE Release() override
			{
				const ULONG left = references.fetch_sub(1, std::memory_order_acq_rel) - 1;
				if (!left) {
					(void)Lane().Post([ended = std::move(copy)] {});
					delete this;
				}
				return left;
			}
		};

		/**
		 * @brief The native texture for a_contents, which keeps its D3D11 handles too. Create copies the mapped bytes before it returns. Null
		 * when it cannot be made (logged by Create).
		 */
		std::shared_ptr<const Textures::Texture> Make(const ForeignDraws::SideTextureMapping& a_contents, const D3D11_SHADER_RESOURCE_VIEW_DESC& a_view)
		{
			Textures::CreateInfo info;
			info.width = a_contents.desc.Width;
			info.height = a_contents.desc.Height;
			info.mips = a_contents.desc.MipLevels;
			// The view's own format: a typeless texture has the same bytes in it.
			info.format = a_view.Format;
			info.initialData = a_contents.levels.data();
			info.srv = a_view;
			info.name = fmt::format("Plugin texture {}x{}", info.width, info.height);
			info.writtenOnce = true;
			struct Kept
			{
				Textures::Created created;
				std::shared_ptr<const Textures::Texture> texture;
			};
			auto kept = std::make_shared<Kept>();
			if (!Textures::Create(info, kept->created))
				return nullptr;
			kept->texture = Textures::Find(kept->created.view.get());
			auto* const texture = kept->texture.get();
			return texture ? std::shared_ptr<const Textures::Texture>(std::move(kept), texture) : nullptr;
		}

		/** @brief The lane: makes the copy of a_contents (null: they could not be read), then answers who waited for the first one. */
		void Update(SideCopy& a_copy, const ForeignDraws::SideTextureMapping* a_contents)
		{
			auto made = a_contents ? Make(*a_contents, a_copy.desc) : nullptr;
			const bool copied = made != nullptr;
			bool first = false;
			std::vector<std::function<void()>> waiters;
			{
				std::scoped_lock lock(a_copy.lock);
				first = !a_copy.settled;
				if (copied)
					a_copy.current.swap(made);
				a_copy.settled = true;
				waiters.swap(a_copy.waiters);
			}
			static std::atomic<std::uint32_t> s_logged{ 0 };
			if (first && s_logged.fetch_add(1, std::memory_order_relaxed) < 16)
				logger::info("[ORG] side textures: another plugin's texture ({}x{}, {} mips, {}) is on a material; {} after {:.1f} ms", a_copy.texture.Width, a_copy.texture.Height,
					a_copy.texture.MipLevels, Util::FormatName(a_copy.desc.Format), copied ? "native made its copy" : "it could not be copied",
					std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - a_copy.asked).count());
			if (copied)
				DCLF::GpuTextures::Get().NoteViewChanged(a_copy.view);
			for (auto& run : waiters)
				run();
		}

		std::shared_ptr<SideCopy> Tagged(ID3D11ShaderResourceView* a_view)
		{
			winrt::com_ptr<IUnknown> stored;
			UINT size = sizeof(IUnknown*);
			if (FAILED(a_view->GetPrivateData(kCopyTag, &size, stored.put_void())) || size != sizeof(IUnknown*) || !stored)
				return nullptr;
			return static_cast<CopyToken*>(stored.get())->copy;
		}

		/** @brief A view's copy if it is followed. Engine views are handles, so this costs them one check. */
		std::shared_ptr<SideCopy> Existing(ID3D11ShaderResourceView* a_view)
		{
			return a_view && Native::Active() && !Tripwire::IsHandle(a_view) ? Tagged(a_view) : nullptr;
		}

		std::shared_ptr<SideCopy> CopyOf(ID3D11ShaderResourceView* a_view)
		{
			static const bool s_off = Switches::Off("CS_SIDE_TEXTURES");
			if (s_off || !a_view || !Native::Active() || Tripwire::IsHandle(a_view))
				return nullptr;
			if (auto copy = Tagged(a_view))
				return copy;
			winrt::com_ptr<ID3D11Resource> resource;
			a_view->GetResource(resource.put());
			// A mirror's contents are native's own, and only current in a present that draws with it.
			if (!resource || Tripwire::IsHandle(resource.get()) || ForeignDraws::EngineMirrors::OfTexture(resource.get()))
				return nullptr;
			const auto texture = resource.try_as<ID3D11Texture2D>();
			if (!texture)
				return nullptr;
			// Two threads may ask for a new view at once.
			static std::mutex s_making;
			std::scoped_lock lock(s_making);
			if (auto copy = Tagged(a_view))
				return copy;
			auto copy = std::make_shared<SideCopy>();
			copy->view = a_view;
			a_view->GetDesc(&copy->desc);
			texture->GetDesc(&copy->texture);
			copy->watch = ForeignDraws::WatchSideTextureMapped(texture.get(), [weak = std::weak_ptr(copy)](std::shared_ptr<ForeignDraws::SideTextureMapping> a_contents) {
				(void)Lane().Post([weak, contents = std::move(a_contents)] {
					if (const auto held = weak.lock())
						Update(*held, contents.get());
					if (contents)
						contents->read.store(true, std::memory_order_release);
				});
			});
			if (!copy->watch)
				return nullptr;
			auto* const token = new CopyToken();
			token->copy = copy;
			a_view->SetPrivateDataInterface(kCopyTag, token);
			token->Release();
			return copy;
		}
	}

	bool Follow(ID3D11ShaderResourceView* a_view)
	{
		return CopyOf(a_view) != nullptr;
	}

	bool Waiting(ID3D11ShaderResourceView* a_view)
	{
		const auto copy = CopyOf(a_view);
		if (!copy)
			return false;
		std::scoped_lock lock(copy->lock);
		return !copy->settled;
	}

	bool WhenSettled(ID3D11ShaderResourceView* a_view, std::function<void()> a_run)
	{
		const auto copy = CopyOf(a_view);
		if (!copy)
			return false;
		std::scoped_lock lock(copy->lock);
		if (copy->settled)
			return false;
		copy->waiters.push_back(std::move(a_run));
		return true;
	}

	std::shared_ptr<const Textures::Texture> Current(ID3D11ShaderResourceView* a_view)
	{
		const auto copy = Existing(a_view);
		if (!copy)
			return nullptr;
		std::scoped_lock lock(copy->lock);
		return copy->current;
	}
}
