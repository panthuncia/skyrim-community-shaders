#pragma once

#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <vector>

#include "EnginePorts/Tripwire/PluginGaps.h"
#include "EnginePorts/Tripwire/Tripwire.h"

/**
 * @brief Other plugins' draws on the engine's context. docs/development/mod-compatibility.md says what a plugin sees.
 *
 * A call from outside CS and the game goes to its thread's deferred context on a side D3D11 device (ForeignDraws/SideDevice.h), with
 * handles unwrapped and the overlay in place of the engine's render targets.
 *
 * A thread's list runs exactly once, on that thread: when its frame ends (its present, or the game update's end on the main thread), or before.
 * A list that reads an engine texture waits for the next present, which copies the texture first, and so does everything after it.
 *
 * What stays on the screen between two frames of a plugin is a picture. Each thread that draws has an overlay of its own. When its frame ends, the
 * overlay is copied into a texture of a ring, and CS's ImGui frame draws the newest finished one. A frame without a draw ends the picture, and so
 * does a second without a frame. Draws in a menu's PostDisplay hook become UI layers instead, which the next display draws under its movie.
 */
namespace RenderGraph::Engine::Tripwire::ForeignDraws
{
	/**
	 * @brief Names the caller by whom a call of a context handle's method is judged, for CS code that detours those methods. Applies to the calling
	 * thread for the object's lifetime. A detour called by another CS detour keeps the caller that one named.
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
	 * @brief The deferred context a call from a_caller goes to. Null for the engine's and CS's calls and with the switch off.
	 * Called before the call is recorded. a_draws and a_dispatches make the thread's list worth running. Any thread.
	 */
	ID3D11DeviceContext* For(const void* a_caller, bool a_draws, bool a_dispatches = false);

	/** @brief The deferred context whose binds answer a getter called from a_caller, or null when the engine's do. a_targets: it asks for the render targets. Any thread. */
	ID3D11DeviceContext* Reader(const void* a_caller, bool a_targets);

	/**
	 * @brief Before a plugin's copy, update, map or query on the side immediate context: runs the thread's open list there if it holds dispatches
	 * and no draws, so compute and the copies that read its results stay in order. Other lists run when the thread's frame ends.
	 */
	void RunCompute();

	/** @brief Another plugin's Flush. It runs the open list of a thread that never ends a frame, because nothing else would. */
	void EndWorkerList();

	/** @brief A plugin bound a_buffer as vertices, indices or a drawing stage's constants, so the thread's draws may read it from now on. */
	void NoteDrawBuffer(ID3D11Buffer* a_buffer);

	/**
	 * @brief One copy, update, resolve or mip generation of another plugin, for the call's duration. It runs at once on the side immediate context,
	 * or goes into the thread's list if it must follow recorded work: while the thread's work on the plugin's own resources has not run,
	 * for an engine texture as source (only a present fills its mirror), and for an update of a buffer the thread's draws read (NoteDrawBuffer).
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

	/** @brief SetRenderTargets with UAVs, already unwrapped. The targets stay as they are when a_count keeps them. */
	void SetRenderTargetsAndViews(ID3D11DeviceContext* a_context, UINT a_count, ID3D11RenderTargetView* const* a_views, ID3D11DepthStencilView* a_depth,
		UINT a_uavStart, UINT a_uavCount, ID3D11UnorderedAccessView* const* a_uavs, const UINT* a_initialCounts);

	/** @brief A foreign OMSetBlendState. On the overlay, a blend that layers colour also writes its coverage: the overlay is blended by its alpha. */
	void SetBlendState(ID3D11DeviceContext* a_context, ID3D11BlendState* a_state, const FLOAT a_factor[4], UINT a_sampleMask);

	/** @brief The state the calling thread's plugin bound, not the one SetBlendState put in its place. */
	void GetBlendState(ID3D11BlendState** a_state, FLOAT a_factor[4], UINT* a_sampleMask);

	/** @brief After a foreign ExecuteCommandList that did not restore the state, which leaves D3D11's default state bound. */
	void NoteStateReset();

	/** @brief Before a foreign clear of a_view: the view to clear, which is the thread's own overlay for a view of any overlay. Null when there is none. */
	ID3D11RenderTargetView* ClearTarget(ID3D11RenderTargetView* a_view);

	/** @brief Before a foreign clear of one of the plugin's unordered access views. */
	void NoteOwnClear();

	/** @brief The open list holds a depth clear or a list of the plugin's, so it is worth running. */
	void NoteKept();

	/** @brief A foreign SOSetTargets: whether draws write buffers of the plugin's from now on. */
	void NoteStreamOutput(bool a_bound);

	void ClearState(ID3D11DeviceContext* a_context);

	/**
	 * @brief True with a_result set for a discard or no-overwrite map of a plugin's own dynamic resource, which goes to the deferred context, and
	 * for a read of a staging resource (Readbacks.h). False leaves the map to the engine's context handle.
	 */
	bool Map(const void* a_caller, ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT a_flags, D3D11_MAPPED_SUBRESOURCE* a_out,
		HRESULT& a_result);

	/** @brief True for a map that Map took. */
	bool Unmap(ID3D11Resource* a_resource, UINT a_subresource);

	/** @brief The calling thread's frame boundary: what it recorded since the last one runs, and its picture is shown. */
	void EndThreadFrame();

	/** @brief The view a plugin's bind takes: for an engine view its mirror's, or null without one. The thread's list holds the mirror. Any thread. */
	ID3D11ShaderResourceView* ShaderResource(ID3D11ShaderResourceView* a_view);

	/** @brief On an engine texture, a view of its mirror. */
	HRESULT CreateSideShaderResourceView(ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC* a_desc, ID3D11ShaderResourceView** a_out);

	HRESULT CreateSideDepthStencilView(ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC* a_desc, ID3D11DepthStencilView** a_out);

	/** @brief Whether a_texture is another plugin's on the side device that CS can read (one sample). Any thread. */
	bool DescribeSideTexture(ID3D11Texture2D* a_texture, D3D11_TEXTURE2D_DESC& a_desc);

	/** @brief A side texture's contents in a mapped staging texture, for one reader. */
	struct SideTextureMapping
	{
		D3D11_TEXTURE2D_DESC desc{};
		std::vector<D3D11_SUBRESOURCE_DATA> levels;  // every mip of the first slice, then of the next. Pointers into the mapping, valid until read is set
		bool again = false;                          // the reader sets it before read, for the same contents again: it had no memory for them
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
	 * @brief Follows a side texture that a plugin may keep writing. The callback gets its contents once the lists recorded so far ran, and again
	 * after later writes, each time once the reader is done with the last. Contents that can't be read for lack of memory come at a later
	 * present; null means they never can. Writes past the engine's handles are not seen. Never waits for
	 * the GPU. Returns a token for UnwatchSideTexture, 0 for a texture DescribeSideTexture refuses. Any thread.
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

	/** @brief The back buffer as another plugin sees it: the calling thread's overlay. E_NOINTERFACE for other callers. */
	HRESULT NativeBackBuffer(const void* a_caller, REFIID a_riid, void** a_out);

	/**
	 * @brief Lets one thread at a time run other plugins' render hooks. a_target is the code about to be called; empty for CS's and the game's.
	 * Menus' PostDisplay runs on the main thread and, with CS_NATIVE_PRESENT_HOOKS=0, the Present chain on the render thread. A plugin that
	 * draws ImGui from both (FLICK) breaks when they overlap.
	 * Order: the engine's movie lock and menu stack lock, then this one. Code under it must take neither of the other two.
	 */
	std::unique_lock<std::recursive_mutex> SerializeForeignHook(const void* a_target);

	/** @brief Patches the object's class so that GetDevice gives plugins the engine's device (SideObjects.h). Any thread. */
	void AdoptSideObject(ID3D11DeviceChild* a_object);

	template <class T>
	HRESULT Adopted(HRESULT a_result, T** a_out)
	{
		if (SUCCEEDED(a_result) && a_out && *a_out)
			AdoptSideObject(*a_out);
		return a_result;
	}

	/** @brief The ID3D10Multithread of the engine's context or device for a plugin. It locks the side immediate context. */
	HRESULT QueryMultithread(IUnknown* a_handle, void** a_out);

	/** @brief Whether any of a_objects is an engine handle, which the side device cannot use. */
	bool AnyHandle(std::initializer_list<const void*> a_objects);

	/**
	 * @brief At each present, and for a frame that is rendered and not presented: the render owner's own boundary, the work that waits for a present, and
	 * the textures of pictures that are gone.
	 */
	void AtPresent();

	/** @brief Whether DrawNativeOverlay would draw. Any thread. */
	bool HasNativeOverlay();

	/**
	 * @brief A plugin's GetDesc of an engine texture handle. A target made on demand reports its full shape, since plugins keep a description they
	 * read once. Does nothing for other callers and textures. Any thread.
	 */
	void DescribeForPlugin(const void* a_caller, const ID3D11Texture2D* a_texture, D3D11_TEXTURE2D_DESC& a_desc);

	/** @brief Inside CS's ImGui frame, render owner: each thread's newest finished picture on the background draw list. */
	void DrawNativeOverlay();

	/** @brief The descriptor of a view that DrawNativeOverlay drew or UiLayerView returned. False for any other view, which is only compared. */
	bool ResolvePicture(const ID3D11ShaderResourceView* a_view, std::uint32_t& a_index, std::shared_ptr<const void>& a_owner);

	inline constexpr int kMaxUiLayers = 4;

	/** @brief The calling thread starts recording a UI stream. Its draws in the scope become UI layers (CutUiLayer). Scopes nest; the outer one counts. */
	void BeginUiLayers();

	/**
	 * @brief Where a display starts: the thread's draws since the last cut become the next UI layer, drawn under that display's movie. Returns its
	 * index, or -1 without such draws, with a map open or with kMaxUiLayers cut. The draws then stay in the top overlay.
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

	/** @brief Where a display starts: layer a_index's newest finished texture, premultiplied, or null without one. Render owner. */
	winrt::com_ptr<ID3D11ShaderResourceView> UiLayerView(int a_index);

	/** @brief Registers the main thread's boundary at the game update's end. */
	void Install();

	/** @brief Whether a context method asks for bound state. */
	constexpr bool Reads(std::string_view a_name)
	{
		return a_name == "GetPredication" || (a_name.size() > 2 && a_name.substr(2).starts_with("Get"));
	}

	/** @brief Whether a context method asks for the render targets, so the overlay has to be bound (Reader). */
	constexpr bool ReadsTargets(std::string_view a_name) { return a_name.starts_with("OMGetRenderTargets"); }

	/** @brief Whether a context method sets or asks for a stage's binds. */
	constexpr bool Binds(std::string_view a_name)
	{
		return a_name.size() > 2 && (a_name.substr(2).starts_with("Set") || a_name.substr(2).starts_with("Get"));
	}

	/** @brief Whether a draw could hang the GPU when an object of this bind is null: a shader, an input layout, vertices or indices. */
	constexpr bool BindsEssentials(std::string_view a_name) { return Binds(a_name) && (a_name.starts_with("IA") || a_name.ends_with("SetShader")); }

	/** @brief Whether draws read the buffers of this bind. RunCompute keeps compute's order, so its constants don't count. */
	constexpr bool BindsForDraws(std::string_view a_name) { return Binds(a_name) && !a_name.starts_with("CS") && !a_name.starts_with("SO"); }

	constexpr bool Forwards(std::string_view a_name)
	{
		return !a_name.starts_with("Get") && !Reads(a_name) && a_name.find("PrivateData") == std::string_view::npos && a_name != "FinishCommandList";
	}

	/** @brief Whether a context method draws. */
	constexpr bool Draws(std::string_view a_name) { return a_name.starts_with("Draw") || a_name == "ExecuteCommandList"; }

	constexpr bool Dispatches(std::string_view a_name) { return a_name.starts_with("Dispatch"); }

	static_assert(Reads("PSGetShaderResources") && Reads("OMGetRenderTargets") && Reads("GetPredication"));
	static_assert(ReadsTargets("OMGetRenderTargets") && ReadsTargets("OMGetRenderTargetsAndUnorderedAccessViews") && !ReadsTargets("RSGetViewports"));
	static_assert(!Reads("GetData") && !Reads("GetDevice") && !Reads("PSSetShaderResources"));
	static_assert(Forwards("DrawIndexed") && Forwards("ClearState") && Forwards("ExecuteCommandList") && Forwards("SetPredication"));
	static_assert(!Forwards("FinishCommandList") && !Forwards("GetData") && !Forwards("GetPredication") && !Forwards("SetPrivateData"));
	static_assert(Draws("DrawInstancedIndirect") && Draws("ExecuteCommandList") && !Draws("DispatchIndirect"));
	static_assert(Binds("PSSetShaderResources") && Binds("IAGetInputLayout") && !Binds("SetPredication") && !Binds("DrawInstanced"));
	static_assert(BindsEssentials("CSSetShader") && BindsEssentials("IASetIndexBuffer") && !BindsEssentials("PSSetShaderResources"));
	static_assert(BindsForDraws("IASetVertexBuffers") && !BindsForDraws("CSSetConstantBuffers") && !BindsForDraws("DispatchIndirect"));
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

	/** @brief The arguments of one foreign call, unwrapped. An engine object that becomes null is noted for the plugin (PluginGaps). */
	class Unwrapper
	{
	public:
		/** @brief a_method is a string literal. */
		Unwrapper(const void* a_caller, const char* a_method) :
			caller(a_caller), method(a_method) {}

		template <class T>
		T* Object(T* a_object) const
		{
			T* taken;
			if constexpr (std::is_same_v<T, ID3D11ShaderResourceView>)
				taken = ShaderResource(a_object);
			else
				taken = Plain(a_object);
			if (a_object && !taken) {
				PluginGaps::Note(caller, "ID3D11DeviceContext", method, "an engine object that the plugin's device cannot use, so it is passed as null");
				if (BindsEssentials(method))
					PoisonList();
			}
			if constexpr (std::is_same_v<T, ID3D11Buffer>)
				if (BindsForDraws(method))
					NoteDrawBuffer(taken);
			return taken;
		}

		/** @brief One array for each Unwrapper. */
		template <class T>
		T* const* Array(T* const* a_items, UINT a_count)
		{
			if (!a_items)
				return nullptr;
			const UINT count = (std::min)(a_count, static_cast<UINT>(items.size()));
			for (UINT i = 0; i < count; ++i)
				items[i] = Object(a_items[i]);
			return reinterpret_cast<T* const*>(items.data());
		}

	private:
		const void* caller;
		const char* method;
		// The largest slot count of any bind in D3D11. A larger count is an invalid call.
		std::array<void*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> items;
	};
}
