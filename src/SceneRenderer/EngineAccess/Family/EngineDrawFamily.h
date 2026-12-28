#pragma once

// What the DCLF families that compute and draw the engine's own draws (the sky, water, precipitation, shadow masks and others) share:
// the reads of a draw's geometry, textures and headers, its viewport, its client's published inputs, and the families' setups.
// Render thread unless a function says otherwise.

#include "EnginePorts/Textures/GpuTextures.h"
#include "RenderGraph/BufferRef.h"
#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/Extensions/FrameBindings.h"

#include "RenderGraph/FrameAnchors.h"
#include "Utils/Logging.h"

#include <ankerl/unordered_dense.h>

#include <ORGModuleServices/Async/PublishedValue.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct ID3D11Buffer;
struct ID3D11ShaderResourceView;

namespace org
{
	class RenderPassBuilder;
}

namespace SceneRenderer::Family
{
	/** @brief Leases and imports a latched draw holds until its run's GPU work is done. */
	using Owners = std::vector<std::shared_ptr<const void>>;

	/** @brief BSGraphics::TriShape's head: the static vertex and index buffers and the VertexDesc. */
	struct TriShape
	{
		ID3D11Buffer* vertexBuffer;
		ID3D11Buffer* indexBuffer;
		std::uint64_t vertexDesc;
	};

	/**
	 * @brief Install time, main thread. Adds a family's setup, which declares its clients. It runs at CS's setup, before the setup's
	 * graph build, so the clients are in their anchors' graphs before any world frame.
	 */
	void AddSetup(std::string_view a_family, std::function<void()> a_setup);

	/** @brief Main thread, once, after every feature's SetupResources. Runs every family's setup. The render graph must be up. */
	void RunSetups();

	/**
	 * @brief Once a render frame, from the first family batch. Lets the render thread's buffer registry drop dead entries, whether or not grass and tree LOD run.
	 */
	void BeginBatch();

	/** @brief Any thread. The render frame (RenderGraph::FrameClock::BeginFrame), which moves at each Renderer::Begin. */
	std::uint32_t RenderFrame();

	/** @brief A latched draw's geometry, read through its buffer view refs while its leases are held. */
	struct Geometry
	{
		RenderGraph::BufferRef vertexRef, indexRef;
		std::uint64_t layout = 0;  // the vertex shader's mask and the geometry's VertexDesc
		std::uint32_t stride = 0, firstIndex = 0, indexCount = 0;
	};

	enum class GeometryResult : std::uint8_t
	{
		Ok,
		Missing,
		Topology,
		Buffers,
		Bounds,  // the index range is past the index buffer, or a vertex is smaller than its position
	};

	const char* ReasonOf(GeometryResult a_result);

	/**
	 * @brief The vertex description of a stage that pulls its vertices: it reads the attributes its own inputs declare and the layout
	 * word places, so the word may carry every attribute the shape has.
	 */
	inline constexpr std::uint64_t kEveryAttribute = ~0ull;

	/** @brief The VertexDesc of the engine's own vertex shader for a descriptor, which its input layouts are keyed on. 0 without one. */
	std::uint64_t VertexDescOf(const RE::BSShader& a_shader, std::uint32_t a_descriptor);

	/**
	 * @brief The draw's geometry with both buffers leased into a_owners. Checks the 16-bit index range against the index buffer, and
	 * the stride against the R32G32B32A32 position the vertex stage pulls. a_detail gets a refusal's numbers for the log.
	 */
	GeometryResult LatchGeometry(const TriShape* a_shape, std::uint32_t a_start, std::uint32_t a_triangles, std::uint64_t a_shaderVertexDesc,
		std::uint32_t a_topology, Geometry& a_out, Owners& a_owners, std::string* a_detail = nullptr);

	/** @brief A draw's viewport and its depth range, the whole one by default. */
	struct Viewport
	{
		std::array<std::uint32_t, 4> rect{};
		std::array<float, 2> depthRange{ 0.0f, 1.0f };
	};

	/**
	 * @brief FrameViewport of the world point in scope (WorldPass::Current): its targets follow the adopted revision, while the engine's
	 * own viewport takes a new window size before them. Fatal outside a world point.
	 */
	Viewport LatchViewport(std::uint32_t a_depthBias);

	/**
	 * @brief The viewport Renderer::UpdateViewPort gives a draw into engine target a_colour (or, with none, depth target a_depth) in this
	 * frame: the target's shape in the adopted revision, which the frame draws into,
	 * with the main camera's full port. The depth range is the main camera's, inside a depth shift window when a_shifted
	 * (WorldPass::DepthRange), less the depth bias mode's offset.
	 */
	Viewport FrameViewport(std::int32_t a_colour, std::int32_t a_depth, std::uint32_t a_depthBias, bool a_shifted = false);

	/**
	 * @brief A menu scene's viewport: the whole of engine target a_colour (or, with none, depth target a_depth) in the adopted revision,
	 * kMAIN and main depth at the display size of the pair they stand for. Menus draw after the upscaler, so the world's render size
	 * does not apply. The depth range is 0..1, less the depth bias mode's offset.
	 */
	Viewport MenuViewport(std::int32_t a_colour, std::int32_t a_depth, std::uint32_t a_depthBias);

	/** @brief What depth bias mode a_depthBias takes off a viewport's maximum depth (CreateDepthBiasViewportOffsets' table). */
	float DepthBiasViewportOffset(std::uint32_t a_depthBias);

	/** @brief What a texture slot of a latched draw reads. */
	enum class SlotResult : std::uint8_t
	{
		Ok,
		Published,  // only a declared read orders it after its writes
		Failed,
	};

	/** @brief What a slot's draw takes of a streamed texture. */
	enum class SlotWindow : std::uint8_t
	{
		Full,     // pins the texture at full resolution, and fails until that is there
		Current,  // whatever is loaded, for a draw resolved again each time and too small on screen to need more
	};

	/** @brief A draw's texture slot: a_view's import, or the null view of the slot's kind. */
	SlotResult SlotTexture(ID3D11ShaderResourceView* a_view, DCLF::GpuTextures::ViewKind a_kind, std::uint32_t a_tag, std::uint32_t& a_index, Owners& a_owners,
		Util::Outcome* a_failure = nullptr, SlotWindow a_window = SlotWindow::Full);

	/** @brief A set of published ids. */
	using PublishedIds = std::set<std::string, std::less<>>;

	/** @brief The id an engine target is published under, such as "Engine::kSSR". */
	std::string EngineTargetId(RE::RENDER_TARGET a_target);
	/** @brief An engine depth target's id. */
	std::string EngineTargetId(RE::RENDER_TARGET_DEPTHSTENCIL a_target);
	/** @brief An engine cubemap target's id. */
	std::string EngineTargetId(RE::RENDER_TARGET_CUBEMAP a_target);

	/** @brief Any thread, after install. The published ids DCLF's registry lists at a_registers. */
	std::vector<std::string> RegisteredIdsAt(std::span<const std::uint32_t> a_registers);

	/** @brief How a client reads a published export bound at a slot or a header. */
	enum class InputResult : std::uint8_t
	{
		Graph,         // by the id's bindless index, the client's graph declares the id
		NotListed,     // not among the client's inputs, so the family's list should name it
		NotPublished,  // no loaded feature publishes it, an error
		NoView,        // no whole-resource view
	};

	/** @brief InputResult in words, for a log. */
	const char* ReasonOf(InputResult a_result);

	/** @brief What came of one draw. A draw that is not Drawn leaves the rest of its batch as it is. */
	enum class PassResult : std::uint8_t
	{
		Drawn,
		LeftOut,  // its program still builds or a texture still streams in: a later batch draws it
		Failed,   // it cannot be drawn, now or later
	};

	/** @brief What a texture that gave no binding does to its draw. */
	PassResult ResultOf(const Util::Outcome& a_failure);

	/**
	 * @brief Why a family left out work it should have drawn. Nothing else draws it, so a report is a tap error (TapError::Refused) that
	 * names the family and the object. Work that is LeftOut is not one: it is logged once, and a load hold waits for it
	 * (LoadHold::NoteLag).
	 */
	class RefusalLog
	{
	public:
		explicit RefusalLog(std::string a_prefix) :
			prefix(a_prefix), later(std::move(a_prefix), spdlog::level::warn) {}

		/** @brief Render thread. Reports work that Failed, with a_detail when given. */
		void Report(std::string_view a_reason, std::string_view a_detail = {}) { Report(PassResult::Failed, a_reason, a_detail); }
		/** @brief Render thread. The same for work that Failed or was LeftOut. */
		void Report(PassResult a_result, std::string_view a_reason, std::string_view a_detail = {});

	private:
		std::string prefix;
		Util::ReasonLog later;
	};

	/** @brief The reason for a draw whose program the program service has not built yet. */
	inline constexpr const char* kProgramBuilding = "its program is still building (a later batch takes it)";

	/**
	 * @brief The published ids a family client's draws can read, fixed when the client is made at setup.
	 * Each graph build declares a read of every listed id that is registered, for ordering.
	 */
	class PublishedInputs
	{
	public:
		/** @brief Lists a_id once. Call before the client registers. */
		void Add(std::string_view a_id);
		/** @brief Lists each of a_ids. */
		void Add(std::span<const std::string> a_ids);
		/** @brief Render thread, at setup. Lists an engine target and imports it now, which publishes it. */
		void AddEngine(RE::RENDER_TARGET a_target);
		void AddEngine(RE::RENDER_TARGET_DEPTHSTENCIL a_target);
		void AddEngine(RE::RENDER_TARGET_CUBEMAP a_target);
		/**
		 * @brief Render thread, at setup. Lists a target's copy texture, which the target set publishes.
		 * The engine binds the copy where a pass reads the target it draws into.
		 */
		void AddEngineCopy(RE::RENDER_TARGET a_target);
		/**
		 * @brief Render thread, at setup. Lists a_target and resolves a read of a_id as one of a_target. A client after the upscale reads
		 * the display pair where the engine binds kMAIN or its depth.
		 */
		void AddAlias(std::string_view a_id, std::string_view a_target);
		/** @brief Render thread, at setup. AddEngine(a_target), or for the main depth, its display pair twin under its id. */
		void AddEngineAfterUpscale(RE::RENDER_TARGET_DEPTHSTENCIL a_target);

		/** @brief Graph build. Declares a read of each registered listed id and returns them for Prepare to check. */
		Extensions::DeclaredReads Declare(org::RenderPassBuilder& a_builder);

		/** @brief Render thread. How the client reads a_id. On Graph, a_index gets the id's bindless index. */
		InputResult Resolve(std::string_view a_id, std::uint32_t& a_index) const;

		/** @brief The listed ids, for the log. */
		std::string Describe() const;

		/** @brief The listed ids no graph registers yet, for the log. */
		std::string Unregistered() const;

	private:
		std::vector<std::string> ids;
		std::vector<std::pair<std::string, std::string>> aliases;  // a read id and the listed id it resolves as
		// Replaced whole and only grows. Atomic because a graph may be built on the host's owner thread.
		org::async::PublishedValue<const PublishedIds> declared;
		std::atomic<std::uint64_t> declaredSerial{ 0 };  // bumped with each replacement of declared
		// Resolve's answers, per listed id. Draws of a frame ask the same ids again and again, and an id's index changes only when a
		// version is adopted, at a frame's Begin, so the index is asked once a frame. Whether the id is declared holds for one declared
		// set. Render thread.
		struct Answer
		{
			std::uint64_t frame = ~0ull;
			bool declared = false;
			InputResult result = InputResult::NotListed;
			std::uint32_t index = 0;
		};
		mutable std::vector<Answer> answers;
		// Each id's position in ids, made again when ids grew. Render thread.
		mutable ankerl::unordered_dense::map<std::string_view, std::uint32_t> positions;
		mutable std::size_t positionsOf = 0;
		mutable std::uint64_t answersSerial = ~0ull;
	};

	/** @brief The engine sampler for a slot's address and filter modes, or kInvalid. */
	std::uint32_t SlotSampler(std::uint32_t a_addressMode, std::uint32_t a_filterMode, Owners& a_owners);

	/** @brief What a header register holds for a batch. */
	struct Header
	{
		std::string publishedId;                            // read by its index
		std::uint32_t index = DCLF::GpuTextures::kInvalid;  // otherwise a D3D11 view's import or the null view
	};

	/**
	 * @brief Render thread. Resolves PS t<a_register> from the frame texture or frame graph buffers registered there
	 * (Api/FrameBindings.h), as the main view's colour draws read it. Fatal when nothing is registered. False when a texture
	 * could not be imported or the device has no null view. a_view gets the view it imports, for a failure's message.
	 */
	bool ResolveHeader(std::uint32_t a_register, DCLF::GpuTextures::ViewKind a_kind, std::uint32_t a_tag, Header& a_out, Owners& a_owners,
		Util::Outcome* a_failure = nullptr, ID3D11ShaderResourceView** a_view = nullptr);

	/** @brief Resolves a_view as a header would read it: a published id, an import, or the null view of a_kind when a_view is null. */
	bool ResolveHeaderView(ID3D11ShaderResourceView* a_view, DCLF::GpuTextures::ViewKind a_kind, std::uint32_t a_tag, Header& a_out, Owners& a_owners,
		Util::Outcome* a_failure = nullptr);

	/**
	 * @brief The leases and imports of every family's batches in this render frame and the one before. The registries hold them weakly,
	 * so without this each frame would import the same buffers and textures again. It says nothing about the GPU: what a run reads is
	 * held by the run's submission (FrameAnchors::HoldForRun). A batch's owners can name the whole scene it drew, so they age at the
	 * frame's end and not at the family's next batch: a family that stops drawing, as water does in a place without any, would
	 * otherwise keep its last scene and every texture window in it. Render thread.
	 */
	class RecentOwners
	{
	public:
		static void Add(std::shared_ptr<const Owners> a_owners);
		/** @brief At the end of each render frame (FrameDriver::EndFrame): lets go of the frame before the one that ends. */
		static void EndFrame();
		/**
		 * @brief When the world ended (FrameDriver::LeaveWorld). All kept owners go: no frame draws their batches until the next
		 * world, and they hold the last world's scene. Each submission holds its own until the GPU is done.
		 */
		static void ReleaseAll();
		/** @brief The kept owner lists, for the holder table. */
		static std::size_t Held();
	};

	/**
	 * @brief Runs a_anchor for a client whose latched draws are ready. True when the run was submitted. Anything else is a tap error, and
	 * nothing is retried.
	 */
	bool RunClient(std::string_view a_family, std::string_view a_client, FrameAnchors::Anchor a_anchor, bool& a_pending);

	/**
	 * @brief Whether the graph draws a client's batch now: a revision registered it (a_registered), an open stage holds it, and the
	 * stage's schedule has it on. Anything else is a tap error that names the family and the client, and nothing draws the batch.
	 */
	bool HeldForBatch(std::string_view a_family, std::string_view a_client, bool a_registered, std::uint32_t a_segment, FrameAnchors::Anchor a_anchor);

	/**
	 * @brief Render thread. Sets the flags FUN_1414b4860 sets once refraction normals are drawn, so ISRefraction runs. The effect
	 * clears both when it renders.
	 */
	void MarkRefractionNormals();
}
