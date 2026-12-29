/** @brief The engine targets' D3D11 objects and tripwire handles, and the handles' retarget when a revision is adopted. */
#include "EnginePorts/Targets/EngineTargetSetInternal.h"
#include "Snapshot/Holders.h"

namespace RenderGraph::Engine::Targets
{
	namespace detail
	{
		static ID3D11Device* Device()
		{
			auto* device = globals::d3d::device;
			if (!device)
				RenderGraph::Fatal("engine targets", "there is no D3D11 device to make the targets' views on");
			return device;
		}

		HRESULT DeviceView(ID3D11Resource* a_resource, const D3D11_RENDER_TARGET_VIEW_DESC& a_desc, winrt::com_ptr<ID3D11RenderTargetView>& a_out)
		{
			return Device()->CreateRenderTargetView(a_resource, &a_desc, a_out.put());
		}
		HRESULT DeviceView(ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC& a_desc, winrt::com_ptr<ID3D11ShaderResourceView>& a_out)
		{
			return Device()->CreateShaderResourceView(a_resource, &a_desc, a_out.put());
		}
		HRESULT DeviceView(ID3D11Resource* a_resource, const D3D11_UNORDERED_ACCESS_VIEW_DESC& a_desc, winrt::com_ptr<ID3D11UnorderedAccessView>& a_out)
		{
			return Device()->CreateUnorderedAccessView(a_resource, &a_desc, a_out.put());
		}
		HRESULT DeviceView(ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC& a_desc, winrt::com_ptr<ID3D11DepthStencilView>& a_out)
		{
			return Device()->CreateDepthStencilView(a_resource, &a_desc, a_out.put());
		}
	}

	namespace
	{
		D3D11_RENDER_TARGET_VIEW_DESC RtvDesc(DXGI_FORMAT a_format, UINT a_mip = 0)
		{
			D3D11_RENDER_TARGET_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
			desc.Texture2D.MipSlice = a_mip;
			return desc;
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC SrvDesc(DXGI_FORMAT a_format, UINT a_mip = 0)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			desc.Texture2D.MostDetailedMip = a_mip;
			desc.Texture2D.MipLevels = 1;
			return desc;
		}

		D3D11_UNORDERED_ACCESS_VIEW_DESC UavDesc(DXGI_FORMAT a_format, UINT a_mip = 0)
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			desc.Texture2D.MipSlice = a_mip;
			return desc;
		}

		/** @brief The field gets the tripwire's unbacked handle (MakeHandle). */
		template <class T, class D>
		void MakeUnbacked(FieldObject<T, D>& a_field, const D& a_desc)
		{
			a_field.used = true;
			a_field.desc = a_desc;
			a_field.object = nullptr;
		}
	}

	namespace detail
	{
		void BuildColour(std::uint32_t a_index, const Shape& a_shape)
		{
			auto& state = Set();
			auto& record = state.colours[a_index];
			const auto name = ColourName(a_index);
			const bool rtv = (a_shape.bindFlags & D3D11_BIND_RENDER_TARGET) != 0;
			const bool uav = (a_shape.bindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0;
			if (record.mode == Mode::Backed) {
				TakeObject(record.texture, record.main->D3D11(), name);
				TakeObject(record.srv, record.main->SRV(), name + " SRV");
				if (rtv)
					TakeObject(record.rtv, record.main->RTV(), name + " RTV");
				if (uav)
					TakeObject(record.uav, record.main->UAV(), name + " UAV");
				if (record.copy) {
					TakeObject(record.textureCopy, record.copy->D3D11(), name + " Copy");
					TakeObject(record.srvCopy, record.copy->SRV(), name + " Copy SRV");
				}
				return;
			}
			if (record.mode == Mode::Unbacked) {
				MakeUnbacked(record.texture, Desc2D(a_shape));
				MakeView(record.srv, nullptr, SrvDesc(a_shape.format), name + " SRV");
				if (rtv)
					MakeView(record.rtv, nullptr, RtvDesc(a_shape.format), name + " RTV");
				if (uav)
					MakeView(record.uav, nullptr, UavDesc(a_shape.format), name + " UAV");
				if (a_shape.copy) {
					const auto copyShape = CopyShape(a_shape, record.copyFormat);
					MakeUnbacked(record.textureCopy, Desc2D(copyShape));
					MakeView(record.srvCopy, nullptr, SrvDesc(copyShape.format), name + " Copy SRV");
				}
				return;
			}
			if (record.mode == Mode::MipView) {
				// Views of the source's mip, over its current version's object.
				const auto source = record.props.textureTarget;
				const auto& from = state.colours[source];
				const auto format = from.texture.desc.Format;
				const auto mip = static_cast<UINT>(record.props.mipLevel);
				// A level past the source's mips (kNativeCameraZLevels) gets no views.
				auto* texture = mip < from.texture.desc.MipLevels ? from.texture.object.get() : nullptr;
				const auto viewName = [&](const char* a_view) { return fmt::format("{} {} (mip {} of {})", name, a_view, mip, ColourName(source)); };
				MakeView(record.rtv, texture, RtvDesc(format, mip), viewName("RTV"));
				MakeView(record.srv, texture, SrvDesc(format, mip), viewName("SRV"));
				if (record.props.supportUnorderedAccess && (from.texture.desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS))
					MakeView(record.uav, texture, UavDesc(format, mip), viewName("UAV"));
			}
		}

		void BuildDepth(std::uint32_t a_index)
		{
			auto& record = Set().depths[a_index];
			const auto name = DepthName(a_index);
			const auto formats = FormatsOf(record.props);
			TakeObject(record.texture, record.main->D3D11(), name);
			TakeObject(record.depthSrv, record.main->SRV(), name + " SRV");
			auto* texture = record.texture.object.get();
			const UINT slices = record.texture.desc.ArraySize;
			// The views fill fixed arrays.
			CheckDepthSlices(a_index, slices);
			const bool array = slices > 1;
			for (UINT slice = 0; slice < slices; ++slice) {
				D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
				dsv.Format = formats.dsv;
				if (array) {
					dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
					dsv.Texture2DArray.FirstArraySlice = slice;
					dsv.Texture2DArray.ArraySize = 1;
				} else {
					dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
				}
				MakeView(record.views[slice], texture, dsv, fmt::format("{} DSV {}", name, slice));
				dsv.Flags = D3D11_DSV_READ_ONLY_DEPTH | (record.props.stencil ? static_cast<UINT>(D3D11_DSV_READ_ONLY_STENCIL) : 0u);
				MakeView(record.readOnlyViews[slice], texture, dsv, fmt::format("{} read-only DSV {}", name, slice));
			}
			if (record.props.stencil) {
				D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
				srv.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
				if (array) {
					srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
					srv.Texture2DArray.MipLevels = 1;
					srv.Texture2DArray.ArraySize = slices;
				} else {
					srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
					srv.Texture2D.MipLevels = 1;
				}
				MakeView(record.stencilSrv, texture, srv, name + " stencil SRV");
			}
		}

		void BuildCube(std::uint32_t a_index)
		{
			auto& record = Set().cubes[a_index];
			const auto name = CubeName(a_index);
			TakeObject(record.texture, record.main->D3D11(), name);
			TakeObject(record.srv, record.main->SRV(), name + " SRV");
			for (UINT face = 0; face < 6; ++face) {
				D3D11_RENDER_TARGET_VIEW_DESC rtv{};
				rtv.Format = record.texture.desc.Format;
				rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
				rtv.Texture2DArray.FirstArraySlice = face;
				rtv.Texture2DArray.ArraySize = 1;
				MakeView(record.faces[face], record.texture.object.get(), rtv, fmt::format("{} RTV {}", name, face));
			}
		}

		Tripwire::Options HandleOptions(std::string a_name, std::shared_ptr<org::Resource> a_graph)
		{
			Tripwire::Options options;
			options.name = std::move(a_name);
			options.graph = std::move(a_graph);
			return options;
		}

		winrt::com_ptr<ID3D11RenderTargetView> TripwireView(ID3D11Resource* a_resource, const D3D11_RENDER_TARGET_VIEW_DESC& a_desc, Tripwire::Options a_options,
			ID3D11RenderTargetView* a_wrap)
		{
			return Tripwire::CreateRenderTargetView(a_resource, a_desc, std::move(a_options), a_wrap);
		}
		winrt::com_ptr<ID3D11ShaderResourceView> TripwireView(ID3D11Resource* a_resource, const D3D11_SHADER_RESOURCE_VIEW_DESC& a_desc, Tripwire::Options a_options,
			ID3D11ShaderResourceView* a_wrap)
		{
			return Tripwire::CreateShaderResourceView(a_resource, a_desc, std::move(a_options), a_wrap);
		}
		winrt::com_ptr<ID3D11UnorderedAccessView> TripwireView(ID3D11Resource* a_resource, const D3D11_UNORDERED_ACCESS_VIEW_DESC& a_desc, Tripwire::Options a_options,
			ID3D11UnorderedAccessView* a_wrap)
		{
			return Tripwire::CreateUnorderedAccessView(a_resource, a_desc, std::move(a_options), a_wrap);
		}
		winrt::com_ptr<ID3D11DepthStencilView> TripwireView(ID3D11Resource* a_resource, const D3D11_DEPTH_STENCIL_VIEW_DESC& a_desc, Tripwire::Options a_options,
			ID3D11DepthStencilView* a_wrap)
		{
			return Tripwire::CreateDepthStencilView(a_resource, a_desc, std::move(a_options), a_wrap);
		}

		void MakeHandle(TextureField& a_field, const std::string& a_name, const std::shared_ptr<org::Resource>& a_graph)
		{
			if (!a_field.used || a_field.handle)
				return;
			a_field.handle = a_field.object ? Tripwire::CreateTexture2D(a_field.desc, HandleOptions(a_name, a_graph), a_field.object.get()) :
			                                  Tripwire::CreateUnbackedTexture2D(a_field.desc, HandleOptions(a_name, a_graph));
		}

		void MakeHandle(VolumeField& a_field, const std::string& a_name, const std::shared_ptr<org::Resource>& a_graph)
		{
			if (!a_field.used || a_field.handle)
				return;
			a_field.handle = a_field.object ? Tripwire::CreateTexture3D(a_field.desc, HandleOptions(a_name, a_graph), a_field.object.get()) :
			                                  Tripwire::CreateUnbackedTexture3D(a_field.desc, HandleOptions(a_name, a_graph));
		}
	}

	namespace
	{
		template <class T, class D>
		void Retarget(FieldObject<T, D>& a_field, const std::shared_ptr<org::Resource>& a_graph)
		{
			if (!a_field.handle)
				return;
			Tripwire::Retarget(a_field.handle.get(), Tripwire::Target<D>{ a_field.object.get(), a_field.desc, a_graph, nullptr });
		}

		/** @brief The field moves from the version's object to the handle. */
		template <class T, class D>
		void InstallField(T*& a_field, FieldObject<T, D>& a_object, std::string_view a_name)
		{
			if (!a_object.handle || a_field == a_object.handle.get())
				return;
			if (a_field && a_field != a_object.object.get())
				RenderGraph::Fatal("engine targets", fmt::format("{}'s field holds an object the set did not put there", a_name));
			ReleaseField(a_field);
			PutField(a_field, a_object.handle.get());
		}

		template <class W, class T, class D>
			requires(!std::is_base_of_v<IUnknown, W>)
		void InstallField(W*& a_field, FieldObject<T, D>& a_object, std::string_view a_name)
		{
			InstallField(reinterpret_cast<T*&>(a_field), a_object, a_name);
		}

		/** @brief Makes a field's handle, puts it in the field and notes its target. Does nothing for a field its target does not have. */
		template <class W, class T, class D>
		void FieldHandle(W*& a_field, FieldObject<T, D>& a_object, ID3D11Resource* a_texture, const std::string& a_name, std::string_view a_view,
			const std::shared_ptr<org::Resource>& a_graph, TargetRef a_ref)
		{
			MakeHandle(a_object, a_texture, fmt::format("{} {}", a_name, a_view), a_graph);
			InstallField(a_field, a_object, a_name);
			Note(a_object.handle.get(), a_ref);
		}
		template <class W>
		void FieldHandle(W*& a_field, TextureField& a_object, const std::string& a_name, const std::shared_ptr<org::Resource>& a_graph, TargetRef a_ref)
		{
			MakeHandle(a_object, a_name, a_graph);
			InstallField(a_field, a_object, a_name);
			Note(a_object.handle.get(), a_ref);
		}
	}

	namespace detail
	{
		void Note(const void* a_handle, TargetRef a_ref)
		{
			if (a_handle)
				Set().identify.emplace(a_handle, a_ref);
		}

		std::shared_ptr<org::Resource> GraphOf(const Frame::DeclaredTexture2D& a_twin) { return a_twin ? a_twin->Graph() : nullptr; }
		std::shared_ptr<org::Resource> GraphOf(const Frame::DeclaredTexture3D& a_twin) { return a_twin ? a_twin->Graph() : nullptr; }

		void ColourHandles(std::uint32_t a_index)
		{
			auto& state = Set();
			auto& record = state.colours[a_index];
			const auto name = ColourName(a_index);
			auto& data = ColourData(a_index);
			const bool mipView = record.mode == Mode::MipView;
			const auto source = mipView ? record.props.textureTarget : a_index;
			const auto graph = GraphOf(state.colours[source].main);
			const auto copyGraph = GraphOf(record.copy);
			const auto ref = [&](View a_view) {
				return TargetRef{ Kind::Colour, static_cast<std::uint16_t>(source), a_view, 0, static_cast<std::uint8_t>(mipView ? record.props.mipLevel : 0) };
			};
			FieldHandle(data.texture, record.texture, name, graph, ref(View::Texture));
			auto* texture = state.colours[source].texture.handle.get();
			FieldHandle(data.RTV, record.rtv, texture, name, "RTV", graph, ref(View::Rtv));
			FieldHandle(data.SRV, record.srv, texture, name, "SRV", graph, ref(View::Srv));
			FieldHandle(data.UAV, record.uav, texture, name, "UAV", graph, ref(View::Uav));
			FieldHandle(data.textureCopy, record.textureCopy, name + " Copy", copyGraph, ColourCopy(a_index));
			FieldHandle(data.SRVCopy, record.srvCopy, record.textureCopy.handle.get(), name, "Copy SRV", copyGraph, ColourCopy(a_index, View::Srv));
		}

		void DepthHandles(std::uint32_t a_index)
		{
			auto& record = Set().depths[a_index];
			const auto name = DepthName(a_index);
			const auto graph = GraphOf(record.main);
			auto& data = DepthData(a_index);
			FieldHandle(data.texture, record.texture, name, graph, Depth(a_index));
			auto* texture = record.texture.handle.get();
			for (std::uint32_t slice = 0; slice < kMaxDepthSlices; ++slice) {
				FieldHandle(data.views[slice], record.views[slice], texture, name, fmt::format("DSV {}", slice), graph, Depth(a_index, View::Dsv, slice));
				FieldHandle(data.readOnlyViews[slice], record.readOnlyViews[slice], texture, name, fmt::format("read-only DSV {}", slice), graph, Depth(a_index, View::ReadOnlyDsv, slice));
			}
			FieldHandle(data.depthSRV, record.depthSrv, texture, name, "SRV", graph, Depth(a_index, View::Srv));
			FieldHandle(data.stencilSRV, record.stencilSrv, texture, name, "stencil SRV", graph, Depth(a_index, View::StencilSrv));
		}

		void CubeHandles(std::uint32_t a_index)
		{
			auto& record = Set().cubes[a_index];
			const auto name = CubeName(a_index);
			const auto graph = GraphOf(record.main);
			auto& data = CubeData(a_index);
			FieldHandle(data.texture, record.texture, name, graph, Cubemap(a_index));
			auto* texture = record.texture.handle.get();
			for (std::uint32_t face = 0; face < 6; ++face)
				FieldHandle(data.cubeSideRTV[face], record.faces[face], texture, name, fmt::format("RTV {}", face), graph, Cubemap(a_index, View::CubeFace, face));
			FieldHandle(data.SRV, record.srv, texture, name, "SRV", graph, Cubemap(a_index, View::Srv));
		}
	}

	namespace
	{
		void RetargetColour(std::uint32_t a_index)
		{
			auto& state = Set();
			auto& record = state.colours[a_index];
			const auto graph = GraphOf(record.mode == Mode::MipView ? state.colours[record.props.textureTarget].main : record.main);
			const auto copyGraph = GraphOf(record.copy);
			Retarget(record.texture, graph);
			Retarget(record.rtv, graph);
			Retarget(record.srv, graph);
			Retarget(record.uav, graph);
			Retarget(record.textureCopy, copyGraph);
			Retarget(record.srvCopy, copyGraph);
		}

		void RetargetDepth(std::uint32_t a_index)
		{
			auto& record = Set().depths[a_index];
			const auto graph = GraphOf(record.main);
			Retarget(record.texture, graph);
			for (std::uint32_t slice = 0; slice < kMaxDepthSlices; ++slice) {
				Retarget(record.views[slice], graph);
				Retarget(record.readOnlyViews[slice], graph);
			}
			Retarget(record.depthSrv, graph);
			Retarget(record.stencilSrv, graph);
		}

		void RetargetCube(std::uint32_t a_index)
		{
			auto& record = Set().cubes[a_index];
			const auto graph = GraphOf(record.main);
			Retarget(record.texture, graph);
			for (auto& face : record.faces)
				Retarget(face, graph);
			Retarget(record.srv, graph);
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC VolumeSrvDesc(DXGI_FORMAT a_format)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
			desc.Texture3D.MipLevels = 1;
			return desc;
		}

		D3D11_UNORDERED_ACCESS_VIEW_DESC VolumeUavDesc(DXGI_FORMAT a_format, UINT a_depth)
		{
			D3D11_UNORDERED_ACCESS_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
			desc.Texture3D.WSize = a_depth;
			return desc;
		}
	}

	namespace detail
	{
		/** @brief An accumulation volume, when the engine first asks for it. */
		void MakeUnbackedVolume(std::uint32_t a_index, const Shape& a_shape)
		{
			auto& record = Set().volumes[a_index];
			const auto name = VolumeName(a_index);
			record.shape = a_shape;
			MakeUnbacked(record.texture, Desc3D(a_shape));
			MakeView(record.srv, nullptr, VolumeSrvDesc(a_shape.format), name + " SRV");
			MakeView(record.uav, nullptr, VolumeUavDesc(a_shape.format, a_shape.depthOrSlices), name + " UAV");
			MakeHandle(record.texture, name, nullptr);
			MakeHandle(record.srv, record.texture.handle.get(), name + " SRV", nullptr);
			MakeHandle(record.uav, record.texture.handle.get(), name + " UAV", nullptr);
			record.known = true;
		}

		void FillVolume(std::uint32_t a_index)
		{
			auto& record = Set().volumes[a_index];
			auto& data = VolumeFieldsOf(a_index);
			const auto name = VolumeName(a_index);
			RefillField(data.texture, record.texture, name);
			RefillField(data.srv, record.srv, name);
			RefillField(data.uav, record.uav, name);
			data.created = 1;
		}

		/**
		 * @brief After each revision's versions are adopted: points the handles of every target with a new version at it. A frame placement's layout
		 * replaces a texture at the same shape, so the twins' objects are compared too.
		 */
		void OnVersionsAdopted()
		{
			auto& state = Set();
			if (!g_handles.load(std::memory_order_acquire))
				return;
			const auto table = Frame::Vars::Adopted(Frame::Vars::EngineTargetShapes());
			const bool shapes = table != state.adopted;
			const auto replaced = [](const auto& a_field, const auto& a_twin) { return a_twin && a_field.object.get() != a_twin->D3D11(); };
			std::uint32_t retargeted = 0;
			std::array<bool, kColourSlots> colours{};
			for (std::uint32_t i = 0; i < kColourSlots; ++i) {
				auto& record = state.colours[i];
				colours[i] = table.colours[i] != state.adopted.colours[i] ||
				             (record.mode == Mode::Backed && (replaced(record.texture, record.main) || replaced(record.textureCopy, record.copy)));
				if (colours[i] && (record.mode == Mode::Backed || record.mode == Mode::Unbacked)) {
					BuildColour(i, table.colours[i]);
					++retargeted;
				}
			}
			for (std::uint32_t i = 0; i < kColourSlots; ++i) {
				auto& record = state.colours[i];
				const bool view = record.mode == Mode::MipView;
				if (record.mode == Mode::Unknown || !(colours[i] || (view && colours[record.props.textureTarget])))
					continue;
				if (view)
					BuildColour(i, table.colours[i]);
				RetargetColour(i);
			}
			for (std::uint32_t i = 0; i < kDepthSlots; ++i) {
				if (!state.depths[i].main || (table.depths[i] == state.adopted.depths[i] && !replaced(state.depths[i].texture, state.depths[i].main)))
					continue;
				BuildDepth(i);
				RetargetDepth(i);
				++retargeted;
			}
			for (std::uint32_t i = 0; i < kCubeSlots; ++i) {
				if (!state.cubes[i].main || (table.cubes[i] == state.adopted.cubes[i] && !replaced(state.cubes[i].texture, state.cubes[i].main)))
					continue;
				BuildCube(i);
				RetargetCube(i);
				++retargeted;
			}
			if (!shapes) {
				if (retargeted)
					logger::info("[ORG] engine target set: {} targets pointed at new versions of the same shape", retargeted);
				return;
			}
			state.adopted = table;
			// The engine draws at the size of the targets it has from now on.
			const auto display = Frame::Vars::Adopted(Frame::Vars::DisplaySize());
			EngineSize size = state.wanted;
			if (size.width != display.width || size.height != display.height)
				size = { display.width, display.height, { display.width, display.height } };
			// Game code reads the size (Scaleform's movie layout, the menu cursor's bounds). The render side has the adopted variables.
			GameThread::Write(GameWrite::kScreenSizeAfterResize, [size] { WriteGameScreenSize(size); });
			logger::info("[ORG] engine target set: adopted {}x{} ({} targets pointed at new versions)", display.width, display.height, retargeted);
		}
	}

	namespace
	{
		[[maybe_unused]] const bool g_engineTargetHolders = ::Snapshot::Holders::Register({ .name = "EngineTargets.Identify", .bound = ::Snapshot::Holders::Bound::Process, .side = ::Snapshot::Holders::Side::Render, .count = [] { return ::Snapshot::Holders::Count{ .items = detail::Set().identify.size() }; }, .limit = "fixed in practice: one per engine render target handle", .holds = "an engine target handle's target (keyed by its raw pointer)" });
	}
}
