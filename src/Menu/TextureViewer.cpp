// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Menu/TextureViewer.h"

#include "I18n/I18n.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "Util.h"

#include <Render/LatchBlock.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/PixelBuffer.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <vector>

#define I18N_KEY_PREFIX "common.texture_preview."

namespace TextureViewer
{
	namespace
	{
		namespace RF = RenderGraph::Frame;

		constexpr auto kAnchor = FrameAnchors::Anchor::Overlay;
		// The viewer, and the weather maps the Physical Sky page and the CS Editor may show at once.
		constexpr std::size_t kMaxImages = 4;
		constexpr std::uint32_t kTile = 2048;
		constexpr std::string_view kImageName = "TextureViewer::Image";

		/** @brief What a texture is, which decides its program and view. */
		enum class Kind : std::uint8_t
		{
			Flat,
			Array,
			Volume,
			Cube,
		};

		struct Shape
		{
			Kind kind = Kind::Flat;
			bool integer = false;
			std::uint32_t width = 0, height = 0, slices = 1, mips = 1;
		};

		/** @brief One tile's source, for the client's key. */
		struct Source
		{
			FrameAnchors::Texture texture;
			Kind kind = Kind::Flat;
			bool integer = false;
			bool operator==(const Source&) const = default;
		};

		/** @brief ViewConstants in TextureViewer.cs.hlsl. */
		struct ViewConstants
		{
			std::uint32_t tile[4];
			std::uint32_t source[4];
			float range[4];
		};

		struct Block
		{
			ShaderBindings::Handle source, output, linear;
			ShaderBindings::Latch view;
		};

		struct Request
		{
			Source source;
			ViewConstants constants;
		};

		/** @brief One registration's sources, latch and gate, an entry of each per tile. */
		struct Registration
		{
			std::vector<Source> sources;
			std::shared_ptr<org::LatchBlock> latch;
			std::shared_ptr<RenderGraph::RunGate> gate;
			org::OwnedDescriptorBinding linear;
		};

		struct State
		{
			RF::Observed<std::vector<Source>> sources{ "TextureViewer" };
			RF::DeclaredTexture2D output;
			RF::DeclaredClientOf<const Registration> client;
			std::map<std::pair<Kind, bool>, RenderGraph::Programs::Fixed<ComputeProgram>> programs;
			std::vector<Request> requests;  // this frame's
		};

		State* s_state = nullptr;

		bool IsUnsigned(rhi::Format a_format)
		{
			using F = rhi::Format;
			switch (a_format) {
			case F::R32G32B32A32_UInt:
			case F::R32G32B32_UInt:
			case F::R16G16B16A16_UInt:
			case F::R32G32_UInt:
			case F::R10G10B10A2_UInt:
			case F::R8G8B8A8_UInt:
			case F::R16G16_UInt:
			case F::R32_UInt:
			case F::R8G8_UInt:
			case F::R16_UInt:
			case F::R8_UInt:
				return true;
			default:
				return false;
			}
		}

		bool IsSigned(rhi::Format a_format)
		{
			using F = rhi::Format;
			switch (a_format) {
			case F::R32G32B32A32_SInt:
			case F::R32G32B32_SInt:
			case F::R16G16B16A16_SInt:
			case F::R32G32_SInt:
			case F::R8G8B8A8_SInt:
			case F::R16G16_SInt:
			case F::R32_SInt:
			case F::R8G8_SInt:
			case F::R16_SInt:
			case F::R8_SInt:
				return true;
			default:
				return false;
			}
		}

		/** @brief The current version's shape. Nothing for a texture the shader has no variant for, or that has no shader view. */
		std::optional<Shape> ShapeOf(const FrameAnchors::Texture& a_texture)
		{
			const auto resource = a_texture.Current();
			const org::TextureDescription* desc = nullptr;
			if (const auto* image = dynamic_cast<const org::PixelBuffer*>(resource.get()))
				desc = &image->GetDescription();
			else if (const auto* import = dynamic_cast<const org::ExternalTextureResource*>(resource.get()))
				desc = &import->GetDescription();
			if (!desc || !desc->hasSRV || desc->sampleCount > 1 || desc->imageDimensions.empty())
				return std::nullopt;
			const auto format = desc->srvFormat == rhi::Format::Unknown ? desc->format : desc->srvFormat;
			Shape shape{ .integer = IsUnsigned(format),
				.width = static_cast<std::uint32_t>(desc->imageDimensions[0].width),
				.height = static_cast<std::uint32_t>(desc->imageDimensions[0].height),
				.mips = (std::max)(resource->GetMipLevels(), 1u) };
			if (IsSigned(format) || (desc->isCubemap && (desc->isArray || shape.integer)))
				return std::nullopt;
			if (desc->type == rhi::ResourceType::Texture3D) {
				shape.kind = Kind::Volume;
				shape.slices = (std::max)(desc->depth, 1u);
			} else if (desc->isCubemap) {
				shape.kind = Kind::Cube;
				shape.slices = 6;
			} else if (desc->isArray) {
				shape.kind = Kind::Array;
				shape.slices = (std::max)(desc->arraySize, 1u);
			}
			return shape;
		}

		/** @brief Queues the program for a source on its first use. The next revision waits for its build. */
		void QueueProgram(const Source& a_source)
		{
			auto& program = s_state->programs[{ a_source.kind, a_source.integer }];
			if (program)
				return;
			ComputeProgram::Desc desc{ .source = "TextureViewer.cs.hlsl", .constantWords = ShaderBindings::Words<Block>() };
			std::vector<std::pair<std::string, std::string>> defines;
			if (a_source.kind == Kind::Array)
				defines.emplace_back("ARRAY", "1");
			else if (a_source.kind == Kind::Volume)
				defines.emplace_back("VOLUME", "1");
			else if (a_source.kind == Kind::Cube)
				defines.emplace_back("CUBE", "1");
			if (a_source.integer)
				defines.emplace_back("INTEGER", "1");
			desc.defines = RenderGraph::AnchorPasses::Defines(defines);
			program = RenderGraph::Programs::Queue("TextureViewer", std::move(desc));
		}

		std::uint32_t LatchOffset(std::size_t a_tile) { return static_cast<std::uint32_t>(a_tile * sizeof(ViewConstants)); }

		/** @brief Opens the tiles the frame's UI asked for and the registration holds. */
		void Commit()
		{
			const auto held = s_state->client.Held(kAnchor);
			if (!held)
				return;
			const auto run = RenderGraph::RunGate::Current();
			const auto count = (std::min)(held->sources.size(), s_state->requests.size());
			for (std::size_t i = 0; i < count; ++i) {
				const auto& request = s_state->requests[i];
				if (!(request.source == held->sources[i]))
					continue;
				held->latch->WriteValue(run, LatchOffset(i), request.constants);
				held->gate->OpenDispatch(static_cast<std::uint32_t>(i), (request.constants.tile[1] + 7) / 8, (request.constants.tile[2] + 7) / 8);
			}
		}

		std::shared_ptr<const Registration> Make(const std::vector<Source>& a_sources, FrameAnchors::ClientDesc& a_client)
		{
			using RenderGraph::AnchorPasses::Bind;
			const auto count = static_cast<std::uint32_t>(a_sources.size());
			auto made = std::make_shared<Registration>();
			made->sources = a_sources;
			made->latch = RenderGraph::MakeLatch("TextureViewer::Latch", LatchOffset(count));
			made->gate = RenderGraph::RunGate::Create("TextureViewer::Gate", count);
			made->linear = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
			RenderGraph::AnchorPasses::Builder builder(kAnchor, std::string(kClientId), 100, made->latch, made->gate);
			for (std::uint32_t i = 0; i < count; ++i) {
				const auto& source = a_sources[i];
				builder.Add(RenderGraph::AnchorPasses::Dispatch{ .name = fmt::format("tile{}", i),
					.program = s_state->programs.at({ source.kind, source.integer }).Get(),
					.bindings = { source.kind == Kind::Array ? Bind::SrvArray(source.texture) :
								  source.kind == Kind::Cube  ? Bind::SrvCube(source.texture) :
															   Bind::Srv(source.texture),
						Bind::Uav(*s_state->output), Bind::Handle(made->linear.Index()), Bind::Latch(LatchOffset(i)) },
					.gate = i });
			}
			a_client.id = kClientId;
			a_client.passes = builder.TakeOrFatal("TextureViewer");
			a_client.gates = { made->gate };
			a_client.active = [] { return !s_state->requests.empty(); };
			a_client.commit = [](const FrameAnchors::Point&) { Commit(); };
			return made;
		}
	}

	void Setup()
	{
		if (s_state)
			return;
		// Never destroyed, since its variable is bound for the session.
		s_state = new State;
		auto& state = *s_state;
		state.sources.Observe({});
		const auto depends = RF::DependsOn(state.sources.Var());
		const auto desc = [](const RF::Inputs& a_in) {
			const auto* sources = s_state->sources.Get(a_in);
			const auto count = sources ? static_cast<UINT>(sources->size()) : 0u;
			D3D11_TEXTURE2D_DESC image{};
			image.Width = count ? kTile * count : 1;
			image.Height = count ? kTile : 1;
			image.MipLevels = image.ArraySize = image.SampleDesc.Count = 1;
			image.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			image.Usage = D3D11_USAGE_DEFAULT;
			image.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
			return image;
		};
		// Persistent, since the ImGui pass declares it on frames that write no tile too.
		state.output = RF::DeclareTexture2D(std::string(kImageName), depends, desc, GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });
		state.client = RF::DeclareClient<std::vector<Source>, const Registration>(
			std::string(kClientId), depends,
			[](const RF::Inputs& a_in) -> std::optional<std::vector<Source>> {
				const auto* sources = s_state->sources.Get(a_in);
				if (!sources || sources->empty())
					return std::nullopt;
				return *sources;
			},
			Make);
	}

	void BeginFrame()
	{
		if (!s_state)
			return;
		std::vector<Source> sources;
		for (const auto& request : s_state->requests)
			sources.push_back(request.source);
		s_state->requests.clear();
		s_state->sources.Observe(sources);
	}

	FrameAnchors::Texture Output() { return RenderGraph::AnchorPasses::TextureOf(*s_state->output); }

	bool IsOutput(std::uint64_t a_texture) { return a_texture == reinterpret_cast<std::uintptr_t>(&s_state); }

	void Image(const FrameAnchors::Texture& a_texture, const View& a_view, float a_width)
	{
		if (!s_state || !a_texture) {
			Util::Text::WrappedSecondary("%s", T(TKEY("debug_texture_unavailable"), "Not loaded or not generated yet."));
			return;
		}
		const auto shape = ShapeOf(a_texture);
		const auto tile = s_state->requests.size();
		if (!shape || tile >= kMaxImages) {
			Util::Text::WrappedSecondary("%s", T(TKEY("unsupported"), "This texture can't be shown."));
			return;
		}
		const std::uint32_t mip = (std::min)(a_view.mip, shape->mips - 1);
		const std::uint32_t width = (std::max)(shape->width >> mip, 1u), height = (std::max)(shape->height >> mip, 1u);
		// A tile holds the mip's texels, or as many as fit.
		const float fit = (std::min)(static_cast<float>(kTile) / static_cast<float>((std::max)(width, height)), 1.0f);
		const auto tileWidth = (std::max)(static_cast<std::uint32_t>(static_cast<float>(width) * fit), 1u);
		const auto tileHeight = (std::max)(static_cast<std::uint32_t>(static_cast<float>(height) * fit), 1u);
		const float low = std::isfinite(a_view.range[0]) ? a_view.range[0] : 0.0f;
		const float high = std::isfinite(a_view.range[1]) ? a_view.range[1] : low + 1.0f;
		const Request request{ .source = { a_texture, shape->kind, shape->integer },
			.constants = { .tile = { static_cast<std::uint32_t>(tile) * kTile, tileWidth, tileHeight, 0 },
				.source = { mip, (std::min)(a_view.slice, shape->slices - 1), a_view.channel, a_view.densityWeighted ? 1u : 0u },
				.range = { low, high, 0.0f, 0.0f } } };
		QueueProgram(request.source);
		s_state->requests.push_back(request);

		const ImVec2 size{ a_width, a_width * static_cast<float>(height) / static_cast<float>(width) };
		const auto held = s_state->client.Held(kAnchor);
		if (!held || !held.Draws() || tile >= held->sources.size() || !(held->sources[tile] == request.source)) {
			ImGui::Dummy(size);
			return;
		}
		// From the centre of the tile's first texel to the centre of its last, so the filter reads nothing outside the tile.
		const float across = static_cast<float>(held->sources.size() * kTile);
		const float left = static_cast<float>(request.constants.tile[0]);
		const ImVec2 from{ (left + 0.5f) / across, 0.5f / kTile };
		const ImVec2 to{ (left + static_cast<float>(tileWidth) - 0.5f) / across, (static_cast<float>(tileHeight) - 0.5f) / kTile };
		ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(&s_state)), size, from, to);
	}

	void DrawPanel()
	{
		static std::string selected;
		static ImGuiTextFilter filter;
		static View view;

		if (!s_state) {
			ImGui::TextDisabled("%s", T(TKEY("native_only"), "Needs the native renderer."));
			return;
		}
		const auto twins = GraphResources::LiveTextures();
		if (ImGui::BeginCombo(T(TKEY("texture"), "Texture"), selected.empty() ? T(TKEY("none"), "None") : selected.c_str(), ImGuiComboFlags_HeightLargest)) {
			filter.Draw(T(TKEY("filter"), "Filter"));
			if (Util::Selectable(T(TKEY("none"), "None"), selected.empty()))
				selected.clear();
			for (const auto& [name, twin] : twins) {
				// The viewer's own image is what its passes write, so they can't read it.
				if (name == kImageName || !filter.PassFilter(name.c_str()))
					continue;
				// Its bytes belong to other textures once its own stage has used it, so the interface stage can't read it.
				const Util::DisableGuard disable(twin->Aliasable());
				if (Util::Selectable(name.c_str(), name == selected)) {
					selected = name;
					view = {};
				}
			}
			ImGui::EndCombo();
		}
		Util::SettingHint(T(TKEY("texture_hint"),
			"Every texture of the renderer, by feature. Greyed out textures share their memory with others within a frame and can't be shown."));
		if (selected.empty())
			return;

		const auto found = twins.find(selected);
		const auto texture = found == twins.end() || found->second->Aliasable() ? FrameAnchors::Texture{} : RenderGraph::AnchorPasses::TextureOf(*found->second);
		const auto shape = texture ? ShapeOf(texture) : std::nullopt;
		if (shape) {
			const auto slider = [](const char* a_label, std::uint32_t& a_value, std::uint32_t a_count) {
				int value = static_cast<int>((std::min)(a_value, a_count - 1));
				if (a_count > 1)
					ImGui::SliderInt(a_label, &value, 0, static_cast<int>(a_count) - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
				a_value = static_cast<std::uint32_t>(value);
			};
			slider(T(TKEY("debug_texture_mip"), "Mip level"), view.mip, shape->mips);
			const std::uint32_t slices = shape->kind == Kind::Volume ? (std::max)(shape->slices >> view.mip, 1u) : shape->slices;
			slider(T(TKEY("slice"), "Slice"), view.slice, slices);
			const char* channels[] = { "RGB", "R", "G", "B", "A" };
			int channel = static_cast<int>(view.channel);
			ImGui::Combo(T(TKEY("debug_texture_channel"), "Channel"), &channel, channels, IM_ARRAYSIZE(channels));
			view.channel = static_cast<std::uint32_t>(channel);
			ImGui::DragFloat2(T(TKEY("debug_texture_range"), "Display range"), view.range.data(), 0.01f);
			if (Util::Button(T(TKEY("debug_texture_reset_range"), "Reset display range")))
				view.range = { 0.0f, 1.0f };
			ImGui::Text(T(TKEY("debug_texture_dimensions"), "%u x %u x %u"), (std::max)(shape->width >> view.mip, 1u), (std::max)(shape->height >> view.mip, 1u), slices);
		}
		Image(texture, view, (std::max)(ImGui::GetContentRegionAvail().x, 1.0f));
	}
}

#undef I18N_KEY_PREFIX
