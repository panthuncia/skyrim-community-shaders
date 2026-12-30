#pragma once

#include "SceneRenderer/Api/FrameBindings.h"
#include "SceneRenderer/Gpu/Pipelines/DrawPipelines.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

struct ID3D11ShaderResourceView;

namespace org
{
	struct FramePreparationContext;
	class RenderPassBuilder;
	class VersionedBuffer;
	namespace services
	{
		class NamedVersions;
	}
}

namespace SceneRenderer::Draws
{
	struct SceneBuffers;
}

namespace SceneRenderer::Api
{
	// The binding answers with buffer, or with index when called on the render thread.
	class FrameBindingSelect
	{
	public:
		const Draws::SceneBuffers& scene;
		std::uint32_t frame;
		bool renderThread = false;                                      // only then may index answer
		const std::shared_ptr<org::VersionedBuffer>* buffer = nullptr;  // null means no answer
		std::uint32_t index = ~0u;                                      // a descriptor index instead, render thread only
		const org::services::NamedVersions* adopted = nullptr;          // the versions the frame names
	};
}

namespace SceneRenderer::Extensions
{
	// Grow this before registering more. A build embeds the bindings' values.
	inline constexpr std::size_t kFrameBindingSlots = 12;
	// Select gave nothing, so the register keeps what the record set.
	inline constexpr std::uint32_t kNoFrameBinding = ~0u;
	// One frame's, in registration order.
	using FrameBindingValues = std::array<std::uint32_t, kFrameBindingSlots>;

	// Whether Core keeps a_register for the material rows' pixel textures or the frame record's own resources. Nothing else may take one.
	inline constexpr bool CoreFrameRegister(std::uint32_t a_register)
	{
		return a_register < kPixelTextureSlots || a_register == kObjectBufferRegister || a_register == kExtrasBufferRegister ||
		       a_register == kCharacterLightRegister || a_register == kPlacementBufferRegister || a_register == kPaletteBufferRegister ||
		       a_register == kShadingBufferRegister;
	}

	// Index answers are only taken on the render thread.
	void FrameBindingValuesOf(const org::services::NamedVersions& a_sealed, const Draws::SceneBuffers& a_scene, std::uint32_t a_frame, FrameBindingValues& a_out,
		bool a_renderThread);
	void WriteFrameBindings(const FrameBindingValues& a_values, std::span<std::uint32_t> a_textures);
	// A build counts a binding's register as a buffer, not a frame texture.
	bool FrameBindingRegister(std::uint32_t a_register);
	// Whether the frame record's own textures give a_register, not a draw's rows or a buffer.
	bool FrameTextureRegister(std::uint32_t a_register);
	// The same for a depth commit's frame record, which has only the textures the depth stages may read.
	bool DepthFrameTextureRegister(std::uint32_t a_register);

	// One per frame register from t16 to t127, since no two share a register.
	inline constexpr std::size_t kFrameTextureSlots = kTextureRegisters - kPixelTextureSlots;
	inline constexpr std::uint8_t kNoFrameTexture = 0xFF;
	static_assert(kFrameTextureSlots < kNoFrameTexture, "a frame texture's index (FrameTextureIndices) would reach kNoFrameTexture");
	// Each texture register's frame texture index, or kNoFrameTexture.
	std::span<const std::uint8_t> FrameTextureIndices();
	// The null descriptor a_register reads when it has nothing: of the dimension its registration declares.
	org::runtime::NullViewKind FrameNullKind(std::uint32_t a_register);

	// Each reader logs its own path changes.
	enum class GraphTextureReader : std::uint8_t
	{
		Colour,  // a colour commit's frame textures
		Depth,   // a depth commit's frame textures
		Faces,   // the reflection faces' frame textures
		Grass,   // grass's collision texture
		Count,
	};

	// Every frame texture's graph ids, once each, for the colour passes to declare.
	std::span<const std::string_view> ColourGraphTextureIds();
	// Of the frame textures the Z-prepass reads (Api::FrameTexture::depth).
	std::span<const std::string_view> DepthGraphTextureIds();
	// Whether the main layouts' vertex stages map a_register for a registered texture (Api::FrameTexture::depth).
	bool VertexFrameTexture(std::uint32_t a_register);
	// Each frame texture's own faces ids if it has them (per-epoch views), else its graph ids if Api::FrameTexture::faces is set.
	std::span<const std::string_view> FacesGraphTextureIds();

	// Published-id reads a pass declared, with the bindless index each had at graph build, which the commit latches. CheckDeclaredReads
	// verifies in Prepare that it still matches the declared view's index. Cheap to copy.
	struct DeclaredReads
	{
		struct Entry;
		std::shared_ptr<std::vector<Entry>> entries;
	};

	// Graph build. Uses the view whose index the commit latches. Check PublishedResources::IsRegistered first.
	void DeclarePublishedRead(org::RenderPassBuilder& a_builder, std::string_view a_id, DeclaredReads& a_out);

	// Logs "[ORG] declared view mismatch" once per declared read whose build-time index no longer matches its view. A versioned slot's reads
	// are not compared: their index follows the version a frame revision records them against.
	void CheckDeclaredReads(const DeclaredReads& a_reads, const org::FramePreparationContext& a_preparation, std::string_view a_site);

	// Graph build. Declares a read of every declarable id in a_ids. Ids stay registered once published, and the set only grows on a first
	// Publish, which rebuilds every graph anyway.
	DeclaredReads DeclareGraphTextures(org::RenderPassBuilder& a_builder, std::span<const std::string_view> a_ids);

	void DeclareGraphTextures(org::RenderPassBuilder& a_builder, std::span<const std::string_view> a_ids, DeclaredReads& a_out);

	// Render thread. The one rule for reading a published texture: if a_view is the export of a declared id, writes its bindless index and
	// returns true. Otherwise the caller imports a_view.
	bool GraphTextureIndex(GraphTextureReader a_reader, std::uint32_t a_register, std::string_view a_name, const ID3D11ShaderResourceView* a_view,
		std::span<const std::string_view> a_ids, std::uint32_t& a_index);

	// Render thread. What the main view's draws read of a_texture now, or null.
	ID3D11ShaderResourceView* MainViewOf(const Api::FrameTexture& a_texture);
	// Render thread. a_texture's graphId, or its standingGraphId when that is empty.
	std::string_view MainGraphIdOf(const Api::FrameTexture& a_texture);
	// Render thread. GraphTextureIndex for a registered frame texture. With Api::FrameTexture::graphId, reads the id it names if a graph build
	// declared it and it is published, matching no view, so the producer needs no D3D11 export. An empty id reads no graph resource.
	bool FrameTextureIndex(GraphTextureReader a_reader, std::uint32_t a_register, const Api::FrameTexture& a_texture, const ID3D11ShaderResourceView* a_view,
		std::uint32_t& a_index);

	// Render thread. For a per-epoch view (Api::FrameTexture::facesGraphResources): the index of the first of a_ids a graph build declared
	// and that is published. False when none is, and the reader reads the null texture.
	bool DeclaredTextureIndex(GraphTextureReader a_reader, std::uint32_t a_register, std::string_view a_name, std::span<const std::string_view> a_ids,
		std::uint32_t& a_index);

	// Render thread, for a reader that declares the id itself. False when it is not published.
	bool PublishedIndex(std::string_view a_id, std::uint32_t& a_index);
	// False when one is not published.
	bool PublishedIndices(std::span<const std::string_view> a_ids, std::span<std::uint32_t> a_out);

	// What the character light's noise can read: the post chain's adapted luminance pair, which it writes in turn.
	std::span<const std::string_view> CharacterLightGraphTextureIds();

	// Render thread. The adapted luminance the post chain wrote last. False before the first one, and while no graph build declared it.
	bool AdaptedLuminanceTextureIndex(GraphTextureReader a_reader, std::uint32_t a_register, std::uint32_t& a_index);

	// The engine's shadow mask, which grass reads from its draw row.
	std::span<const std::string_view> ShadowMaskGraphTextureIds();

	// GraphTextureIndex for a view of an engine render target. The view may be a tripwire handle, so it is matched as the wrapped D3D11 view.
	bool EngineTargetTextureIndex(GraphTextureReader a_reader, std::uint32_t a_register, std::string_view a_name, ID3D11ShaderResourceView* a_view,
		std::span<const std::string_view> a_ids, std::uint32_t& a_index);

	// Whether a feature registered a frame texture, frame graph buffers or frame data at a_register, or it is the character light's.
	bool FrameRegisterProvided(std::uint32_t a_register);
	// Render thread. Stops the game: a_reader reads a_register and nothing registers it.
	[[noreturn]] void UnprovidedFrameRegister(std::string_view a_reader, std::uint32_t a_register);
	// A view's shape and its resource's debug name, for a message.
	std::string DescribeView(ID3D11ShaderResourceView* a_view);

	// Grow this before registering more. A commit keeps the indices in a fixed array.
	inline constexpr std::size_t kFrameGraphBufferSlots = 2;
	inline constexpr std::size_t kFrameGraphBufferRegisters = std::tuple_size_v<decltype(Api::FrameGraphBuffers::resources)>;
	// One commit's indices, by registration then register.
	using FrameGraphBufferValues = std::array<std::array<std::uint32_t, kFrameGraphBufferRegisters>, kFrameGraphBufferSlots>;
	// Covers registers [firstRegister, firstRegister + count).
	struct FrameGraphBuffersEntry
	{
		std::string name;
		std::uint32_t firstRegister = ~0u;
		std::uint32_t count = 0;                                        // leading non-empty resources
		std::array<std::string, kFrameGraphBufferRegisters> resources;  // owned so c_str can feed ORG's ResourceIdentifier
		decltype(Api::FrameGraphBuffers::indices) indices = nullptr;
	};
	std::span<const FrameGraphBuffersEntry> RegisteredFrameGraphBuffers();
	// Render thread. Returns whether the registration's buffers are on the graph.
	bool FrameGraphBufferIndices(std::size_t a_buffers, std::span<std::uint32_t, kFrameGraphBufferRegisters> a_out);

	// Constant buffers Core treats as bound per draw.
	inline constexpr std::uint32_t kCorePerDrawVS = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 4) | (1u << 9) | (1u << 10);
	inline constexpr std::uint32_t kCorePerDrawPS = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 4) | (1u << 11);
	inline constexpr std::uint32_t CorePerDrawMask(Api::ShaderStage a_stage) { return a_stage == Api::ShaderStage::Vertex ? kCorePerDrawVS : kCorePerDrawPS; }
}
