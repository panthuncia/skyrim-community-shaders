#pragma once

#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

#include "EnginePorts/Tripwire/PluginGaps.h"
#include "EnginePorts/Tripwire/Tripwire.h"

/**
 * @brief Other plugins' draws on the engine's context. docs/development/mod-compatibility.md says what a plugin sees.
 *
 * A call from code outside CS and the game goes to a deferred context of the calling thread, on a side D3D11 device
 * (ForeignDraws/SideDevice.h), with handle arguments unwrapped and the overlay in place of the engine's render targets.
 *
 * A thread's list ends at its frame boundary: its present, or the game update's end on the main thread. It runs again on each present until
 * the next boundary, so a main-thread menu stays on screen while more frames are rendered than game updates run. A boundary without a
 * draw removes it, and so does a second without a boundary. A piece that writes the plugin's own resources runs exactly once, also when a
 * newer frame replaced it before a present. A replaced piece that only draws on the overlay is dropped, unless it holds maps.
 *
 * At the present the lists run into the overlay target, which is copied into one of three ring textures. CS's ImGui frame draws the newest
 * finished one, so overlays show a frame or two late. Draws in a menu's PostDisplay hook become UI layers, each with a ring of its own that
 * the display after them draws under its movie.
 */
namespace RenderGraph::Engine::Tripwire::ForeignDraws
{
	/**
	 * @brief CS code that calls a context handle's method for another caller (a detour on the handle's methods) names that caller for the call's
	 * duration, so the call is judged by it. A detour called by another CS detour keeps the caller that one named. The calling thread only.
	 */
	struct OuterCaller
	{
		explicit OuterCaller(const void* a_caller) noexcept;
		~OuterCaller();
		OuterCaller(const OuterCaller&) = delete;
		OuterCaller& operator=(const OuterCaller&) = delete;

		const void* previous;
	};

	/** @brief Whether a call from a_caller is another plugin's that ForeignDraws records. Any thread. */
	bool IsForeign(const void* a_caller);

	/** @brief The caller to judge a call from a_caller by: the one an OuterCaller names when a_caller is CS's code, else a_caller. */
	const void* JudgedCaller(const void* a_caller);

	/**
	 * @brief The deferred context a call from a_caller goes to, or null for the engine's and CS's calls and with the switch off.
	 * a_draws and a_dispatches make the thread's list worth running. Any thread.
	 */
	ID3D11DeviceContext* For(const void* a_caller, bool a_draws, bool a_dispatches = false);

	/** @brief The deferred context whose binds answer a getter called from a_caller, or null when the engine's do. Any thread. */
	ID3D11DeviceContext* Reader(const void* a_caller);

	/**
	 * @brief Before a plugin's copy, update, map or query on the side device's immediate context: the thread's open list runs there first if it
	 * holds dispatches and no draws, so compute and the copies that read its results back run in order. Other lists run at the present.
	 */
	void RunCompute();

	/** @brief Another plugin's Flush. It ends the open list of a thread that never ends a frame, because nothing else would. */
	void EndWorkerList();

	/** @brief A plugin bound a_buffer as vertices, indices or a drawing stage's constants, so the thread's draws may read it from now on. */
	void NoteDrawBuffer(ID3D11Buffer* a_buffer);

	/**
	 * @brief One copy, update, resolve or mip generation of another plugin, for the call's duration. It runs at once on the side immediate
	 * context, unless it has to follow recorded work: then it goes into the thread's list. That is so while the thread's work on the plugin's own
	 * resources waits for a present, when the source is an engine texture, whose mirror only a present fills, and for an update of a buffer that
	 * the thread's draws read (NoteDrawBuffer), so each draw reads what the plugin wrote before it.
	 */
	class OrderedWork
	{
	public:
		/** @brief Any thread. a_caller is another plugin's code. Without a_source the call only writes a_destination. */
		OrderedWork(const void* a_caller, ID3D11Resource* a_destination, ID3D11Resource* a_source = nullptr);
		~OrderedWork();
		OrderedWork(const OrderedWork&) = delete;
		OrderedWork& operator=(const OrderedWork&) = delete;

		void Update(UINT a_subresource, const D3D11_BOX* a_box, const void* a_data, UINT a_rowPitch, UINT a_depthPitch) const;

		ID3D11DeviceContext* context = nullptr;  // where the call goes; null drops it
		ID3D11Resource* source;                  // the source to copy from, an engine texture's mirror for its handle

	private:
		ID3D11Resource* destination;
		bool recorded = false;
	};

	/** @brief A foreign OMSetRenderTargets: handle render targets become the overlay, a handle depth view its mirror's (EngineMirrors). */
	void SetRenderTargets(ID3D11DeviceContext* a_context, UINT a_count, ID3D11RenderTargetView* const* a_views, ID3D11DepthStencilView* a_depth);

	/** @brief SetRenderTargets with UAVs, which are unwrapped already. The targets and depth stay as they are when a_count keeps them. */
	void SetRenderTargetsAndViews(ID3D11DeviceContext* a_context, UINT a_count, ID3D11RenderTargetView* const* a_views, ID3D11DepthStencilView* a_depth,
		UINT a_uavStart, UINT a_uavCount, ID3D11UnorderedAccessView* const* a_uavs, const UINT* a_initialCounts);

	/**
	 * @brief A foreign OMSetBlendState. While the overlay is the target, a blend that layers colour also writes its coverage, since the overlay is
	 * laid over the frame by its alpha.
	 */
	void SetBlendState(ID3D11DeviceContext* a_context, ID3D11BlendState* a_state, const FLOAT a_factor[4], UINT a_sampleMask);

	/** @brief The state the calling thread's plugin bound, not the one SetBlendState put in its place. */
	void GetBlendState(ID3D11BlendState** a_state, FLOAT a_factor[4], UINT* a_sampleMask);

	/** @brief After a foreign ExecuteCommandList that did not restore the state, which leaves D3D11's default state bound. */
	void NoteStateReset();

	/** @brief Before a foreign clear of a_view, which may cut the thread's list. */
	void NoteClear(ID3D11RenderTargetView* a_view);
	void NoteClear(ID3D11UnorderedAccessView* a_view);

	/** @brief The thread's open list holds something the plugin may not do again (a depth clear, a list of its own): it runs even when replaced. */
	void NoteKept();

	/** @brief A foreign SOSetTargets: whether draws write buffers of the plugin's from now on. */
	void NoteStreamOutput(bool a_bound);

	void ClearState(ID3D11DeviceContext* a_context);

	/**
	 * @brief True with a_result set when the map went to the thread's deferred context (a discard or no-overwrite map of a plugin's own dynamic
	 * resource) or read a staging resource (Readbacks.h). False leaves it to the engine's context handle.
	 */
	bool Map(const void* a_caller, ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT a_flags, D3D11_MAPPED_SUBRESOURCE* a_out,
		HRESULT& a_result);

	/** @brief True when it closed a map Map took. */
	bool Unmap(ID3D11Resource* a_resource, UINT a_subresource);

	/** @brief The calling thread's frame boundary: what it recorded since the last one becomes what presents run. */
	void EndThreadFrame();

	/** @brief For the test runner, any thread: the next present saves the overlays as a PNG at a_path. */
	void RequestPresentedShot(std::filesystem::path a_path);

	/** @brief At the present: serves a requested shot, with a GPU wait. It holds the plugins' draws alone, since there is no D3D11 back buffer. */
	void ServePresentedShot();

	/** @brief The view a plugin's bind takes: for an engine view its mirror's, or null without one. The mirror goes with the thread's list. Any thread. */
	ID3D11ShaderResourceView* ShaderResource(ID3D11ShaderResourceView* a_view);

	/** @brief On an engine texture, a view of its mirror. */
	HRESULT CreateSideShaderResourceView(ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC* a_desc, ID3D11ShaderResourceView** a_out);

	HRESULT CreateSideDepthStencilView(ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC* a_desc, ID3D11DepthStencilView** a_out);

	/** @brief Whether a_texture is another plugin's on the side device that CS can read (one slice, one sample). Any thread. */
	bool DescribeSideTexture(ID3D11Texture2D* a_texture, D3D11_TEXTURE2D_DESC& a_desc);

	/** @brief A side texture's contents in a mapped staging texture, for one reader. */
	struct SideTextureMapping
	{
		D3D11_TEXTURE2D_DESC desc{};
		std::vector<D3D11_SUBRESOURCE_DATA> levels;  // pointers into the mapping, valid until read is set
		std::atomic<bool> read{ false };             // the reader's last act: a later present unmaps

		std::size_t Bytes() const
		{
			std::size_t bytes = 0;
			for (const auto& level : levels)
				bytes += level.SysMemSlicePitch;
			return bytes;
		}
	};

	/** @brief Called on the render thread at the present, so it should only pass the mapping on. Null: the contents could not be read. */
	using SideMappedCallback = std::function<void(std::shared_ptr<SideTextureMapping>)>;

	/**
	 * @brief Follows a side texture a plugin may keep writing, since native cannot read it. The callback gets what it holds once the lists
	 * recorded so far ran, then the newest contents after later writes, each time once the reader is done with the last. Writes through the side
	 * device's own context, past the engine's handles, are not seen. The render thread never waits for the GPU here.
	 * Returns a token for UnwatchSideTexture, 0 for a texture DescribeSideTexture refuses. Any thread.
	 */
	std::uint64_t WatchSideTexture(ID3D11Texture2D* a_texture, SideMappedCallback a_onMapped);

	/** @brief The callback is not called after this returns. Any thread. */
	void UnwatchSideTexture(std::uint64_t a_token);

	/** @brief A plugin wrote a_resource on the side immediate context. Cheap when nothing is watched. */
	void NoteSideWrite(ID3D11Resource* a_resource);

	/** @brief NoteSideWrite at the end of the scope, after the call that writes. */
	struct SideWrite
	{
		explicit SideWrite(ID3D11Resource* a_resource) noexcept :
			resource(a_resource) {}
		~SideWrite() { NoteSideWrite(resource); }
		SideWrite(const SideWrite&) = delete;
		SideWrite& operator=(const SideWrite&) = delete;

		ID3D11Resource* resource;
	};

	/** @brief A plugin's write through a_view recorded in its thread's open list. */
	void NoteListWrite(ID3D11View* a_view);

	/** @brief The side device a device call from a_caller goes to, or null when the call is not another plugin's. */
	ID3D11Device* NativeDevice(const void* a_caller);

	/** @brief The side immediate context a copy, update, map or query from a_caller goes to, or null. */
	ID3D11DeviceContext* NativeImmediate(const void* a_caller);

	/** @brief The back buffer as another plugin sees it: the overlay target. E_NOINTERFACE for other callers. */
	HRESULT NativeBackBuffer(const void* a_caller, REFIID a_riid, void** a_out);

	/**
	 * @brief Keeps other plugins' render hooks on one thread at a time. a_target is the code about to be called; empty for CS's and the game's.
	 * Native runs menus' PostDisplay on the main thread and, with CS_NATIVE_PRESENT_HOOKS=0, the Present chain on the render thread. The engine
	 * runs both on one, and a plugin that draws ImGui from both (FLICK) breaks when they overlap.
	 * Order: the engine's movie lock and menu stack lock, then this one. The Present side takes this one first, so CS's code under it must take
	 * neither of the other two.
	 */
	std::unique_lock<std::recursive_mutex> SerializeForeignHook(const void* a_target);

	/** @brief An object a plugin may get from the side device answers GetDevice with the engine's device from then on (SideObjects.h). Any thread. */
	void AdoptSideObject(ID3D11DeviceChild* a_object);

	template <class T>
	HRESULT Adopted(HRESULT a_result, T** a_out)
	{
		if (SUCCEEDED(a_result) && a_out && *a_out)
			AdoptSideObject(*a_out);
		return a_result;
	}

	/** @brief The ID3D10Multithread of the engine's context or device for a plugin. It locks the side immediate context, where the plugin's work ends up. */
	HRESULT QueryMultithread(IUnknown* a_handle, void** a_out);

	/** @brief Whether any of a_objects is an engine handle, which the side device cannot use. */
	bool AnyHandle(std::initializer_list<const void*> a_objects);

	/** @brief At the present, render thread: the thread's boundary, then the lists into a ring texture when they changed. */
	void ComposeNative();

	/** @brief For a frame that is rendered and not presented: the boundary, then what has to run whatever is shown. Render thread. */
	void RunHeldPresent();

	bool HasNativeOverlay();

	/**
	 * @brief A plugin's GetDesc of an engine texture handle. A target whose memory is made on demand reports its full shape, as plugins read a
	 * description once and keep it. Does nothing for other callers and textures. Any thread.
	 */
	void DescribeForPlugin(const void* a_caller, const ID3D11Texture2D* a_texture, D3D11_TEXTURE2D_DESC& a_desc);

	/** @brief Inside CS's ImGui frame, render thread: the newest overlay texture on the background draw list. */
	void DrawNativeOverlay();

	/** @brief The descriptor of a texture DrawNativeOverlay drew. False for any other texture. */
	bool ResolveNativeOverlay(std::uint64_t a_texture, std::uint32_t& a_index, std::shared_ptr<const void>& a_owner);

	inline constexpr int kMaxUiLayers = 4;

	/** @brief The calling thread starts recording a UI stream. Its draws in the scope become UI layers (CutUiLayer). Scopes nest; the outer one counts. */
	void BeginUiLayers();

	/**
	 * @brief Where a display starts: the thread's draws since the last cut become the next UI layer, which that display draws under its movie.
	 * Returns the layer's index. -1 without such draws, with a map open on the list or with kMaxUiLayers cut; draws then stay in the top overlay.
	 */
	int CutUiLayer();

	/** @brief The layers cut in the scope replace the ones shown. Draws after the last cut stay in the top overlay. */
	void EndUiLayers();

	struct UiLayerScope
	{
		UiLayerScope() { BeginUiLayers(); }
		~UiLayerScope() { EndUiLayers(); }
		UiLayerScope(const UiLayerScope&) = delete;
		UiLayerScope& operator=(const UiLayerScope&) = delete;
	};

	/**
	 * @brief Render owner, where a display starts: a view of layer a_index's newest finished texture, premultiplied, or null when it has none.
	 * ResolveNativeUiLayer turns it into native's descriptor.
	 */
	winrt::com_ptr<ID3D11ShaderResourceView> UiLayerView(int a_index);

	bool ResolveNativeUiLayer(const ID3D11ShaderResourceView* a_view, std::uint32_t& a_index, std::shared_ptr<const void>& a_owner);

	/** @brief Registers the main thread's boundary at the game update's end. */
	void Install();

	/** @brief Whether a context method asks for bound state. */
	constexpr bool Reads(std::string_view a_name)
	{
		return a_name == "GetPredication" || (a_name.size() > 2 && a_name.substr(2).starts_with("Get"));
	}

	constexpr bool Forwards(std::string_view a_name)
	{
		return !a_name.starts_with("Get") && !Reads(a_name) && a_name.find("PrivateData") == std::string_view::npos && a_name != "FinishCommandList";
	}

	/** @brief Whether a context method draws, so its list runs at the present. */
	constexpr bool Draws(std::string_view a_name)
	{
		return a_name.starts_with("Draw") || a_name == "ExecuteCommandList";
	}

	constexpr bool Dispatches(std::string_view a_name)
	{
		return a_name.starts_with("Dispatch");
	}

	static_assert(Reads("PSGetShaderResources") && Reads("OMGetRenderTargets") && Reads("GetPredication"));
	static_assert(!Reads("GetData") && !Reads("GetDevice") && !Reads("PSSetShaderResources"));
	static_assert(Forwards("DrawIndexed") && Forwards("ClearState") && Forwards("ExecuteCommandList") && Forwards("SetPredication"));
	static_assert(!Forwards("FinishCommandList") && !Forwards("GetData") && !Forwards("GetPredication") && !Forwards("SetPrivateData"));
	static_assert(Draws("DrawInstancedIndirect") && Draws("ExecuteCommandList") && !Draws("DispatchIndirect"));
	static_assert(Dispatches("DispatchIndirect") && !Dispatches("Draw"));

	/** @brief An object as the side device takes it: what a handle wraps, null for a native handle. */
	template <class T>
	T* Plain(T* a_object)
	{
		if (!a_object || !IsHandle(a_object))
			return a_object;
		return static_cast<T*>(WrappedObject(const_cast<IUnknown*>(static_cast<const IUnknown*>(a_object))));
	}

	/** @brief The calling thread's open list binds a null shader, input layout or geometry buffer and must not run. */
	void PoisonList();

	/** @brief Plain for an object whose draws could hang the GPU without it. One that becomes null (made on the engine's device) poisons the list. */
	template <class T>
	T* Essential(T* a_object)
	{
		T* const plain = Plain(a_object);
		if (a_object && !plain)
			PoisonList();
		return plain;
	}

	/** @brief One foreign bind's arguments, unwrapped. An engine object that becomes null is noted for the plugin (PluginGaps). */
	struct Unwrapper
	{
		const void* caller = nullptr;
		const char* method = "";
		// The largest slot count of any bind in D3D11. A larger count is an invalid call.
		std::array<void*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> items{};

		template <class T>
		T* Noted(T* a_given, T* a_taken) const
		{
			if (a_given && !a_taken)
				PluginGaps::Note(caller, "ID3D11DeviceContext", method, "an engine object that the plugin's device cannot use, so it is bound as null");
			return a_taken;
		}

		template <class T>
		T* Plain(T* a_object) const
		{
			return Noted(a_object, ForeignDraws::Plain(a_object));
		}

		ID3D11ShaderResourceView* Plain(ID3D11ShaderResourceView* a_view) const { return Noted(a_view, ShaderResource(a_view)); }

		/** @brief A compute shader's constants aren't noted for draws: RunCompute keeps compute's order. */
		ID3D11Buffer* Plain(ID3D11Buffer* a_buffer) const
		{
			auto* const taken = Noted(a_buffer, ForeignDraws::Plain(a_buffer));
			const std::string_view bind = method;
			if (!bind.starts_with("CS") && !bind.starts_with("SO"))
				NoteDrawBuffer(taken);
			return taken;
		}

		template <class T>
		T* Essential(T* a_object) const
		{
			return Noted(a_object, ForeignDraws::Essential(a_object));
		}

		ID3D11Buffer* Essential(ID3D11Buffer* a_buffer) const
		{
			auto* const taken = Noted(a_buffer, ForeignDraws::Essential(a_buffer));
			NoteDrawBuffer(taken);
			return taken;
		}

		template <class T>
		T* const* Array(T* const* a_items, UINT a_count)
		{
			return Fill(a_items, a_count, [this](T* a_item) { return Plain(a_item); });
		}

		template <class T>
		T* const* Essentials(T* const* a_items, UINT a_count)
		{
			return Fill(a_items, a_count, [this](T* a_item) { return Essential(a_item); });
		}

	private:
		template <class T, class F>
		T* const* Fill(T* const* a_items, UINT a_count, F&& a_take)
		{
			if (!a_items)
				return nullptr;
			const UINT count = (std::min)(a_count, static_cast<UINT>(items.size()));
			for (UINT i = 0; i < count; ++i)
				items[i] = a_take(a_items[i]);
			return reinterpret_cast<T* const*>(items.data());
		}
	};
}
