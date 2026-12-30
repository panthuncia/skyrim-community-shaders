#pragma once

#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/RasterProgram.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace org
{
	class Buffer;
	class LatchBlock;
	class RenderPass;
	class Resource;
	class VersionedBuffer;
	class VersionedTexture;
}

namespace GraphResources
{
	class Resource;
}

namespace org::services
{
	struct ComputeProgram;
}
using ComputeProgram = org::services::ComputeProgram;

namespace RenderGraph
{
	class RunGate;
}

/**
* @brief Common passes for frame anchor clients, made from plain descriptions, so that a port lists its steps instead of writing pass
* classes. A pass's revision is its immutable spec, so its recording is kept; per-frame values come through the client's latch and
* run gate. Use a Builder in the client's Setup and register ClientDesc{ .passes = builder.TakeOrFatal("Feature name") }.
*/
namespace RenderGraph::AnchorPasses
{
	/** @brief Every mip of the texture: its default view. */
	inline constexpr std::uint32_t kAllMips = UINT32_MAX;

	/** @brief One entry of a pass's push block, in the shader's resource list order (ShaderBindings.h). Made with the functions below. */
	struct Bind
	{
		enum class Kind : std::uint8_t
		{
			Srv,
			Uav,
			Published,
			Handle,
			Latch,
			Constants,
			Shared,
			Table,
			ConstantTable,
			Step,
			ConstantBuffer,
			PerStep,
		};

		Kind kind = Kind::Handle;
		std::shared_ptr<org::Resource> resource;
		std::uint32_t value = 0;       // Handle: the descriptor index; Latch and Constants: the region's offset
		std::uint32_t mip = kAllMips;  // Srv and Uav: the one mip of the view
		std::string id;
		// Srv and Published: org::SRVViewType; Uav: org::UAVViewType. UINT32_MAX for the default view.
		std::uint32_t variant = UINT32_MAX;
		// A versioned twin's slot, in place of resource.
		std::shared_ptr<org::VersionedTexture> slot;
		std::shared_ptr<org::VersionedBuffer> buffer;  // the same for a buffer
		std::uint32_t stride = 0;                      // Latch and Constants: added to the offset for each of Dispatch::steps
		std::vector<Bind> perStep;                     // PerStep: the entry of each step

		bool operator==(const Bind&) const = default;

		static Bind Srv(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip = kAllMips) { return Of(Kind::Srv, a_texture, a_mip); }
		/** @brief The whole-array view, for a shader that declares Texture2DArray. */
		static Bind SrvArray(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip = kAllMips);
		static Bind Uav(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip = kAllMips) { return Of(Kind::Uav, a_texture, a_mip); }
		/** @brief The whole-array view of an array or cube, for a shader that declares RWTexture2DArray. */
		static Bind UavArray(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip = kAllMips);
		/** @brief For a shader that declares TextureCube. */
		static Bind SrvCube(const FrameAnchors::Texture& a_texture);
		/** @brief Another client's published resource. The graph orders the read after its producer. */
		static Bind Published(std::string_view a_id, std::uint32_t a_variant = UINT32_MAX)
		{
			return { Kind::Published, nullptr, 0, kAllMips, std::string(a_id), a_variant };
		}
		/** @brief A twin's slot when it is versioned, else its graph resource. */
		static Bind Srv(const GraphResources::Resource& a_twin, std::uint32_t a_mip = kAllMips);
		static Bind Uav(const GraphResources::Resource& a_twin, std::uint32_t a_mip = kAllMips);
		/** @brief Each recording reads the version bound for it. */
		static Bind SrvBuffer(std::shared_ptr<org::VersionedBuffer> a_buffer);
		/** @brief A whole buffer, for a CBUFFER entry. */
		static Bind ConstantBuffer(std::shared_ptr<org::Resource> a_buffer) { return { Kind::ConstantBuffer, std::move(a_buffer) }; }
		static Bind Handle(std::uint32_t a_index) { return { Kind::Handle, nullptr, a_index }; }
		static Bind Unused() { return Handle(0); }
		static Bind Latch(std::uint32_t a_offset, std::uint32_t a_stride = 0) { return Stepped(Kind::Latch, a_offset, a_stride); }
		/**
		* @brief A struct at a_offset (as a_stride, a multiple of 256) of the latch, for a CBUFFER entry. Reads cost less than a Latch entry's. Check the
		* struct with CS_ASSERT_CONSTANT_LAYOUT.
		*/
		static Bind Constants(std::uint32_t a_offset, std::uint32_t a_stride = 0) { return Stepped(Kind::Constants, a_offset, a_stride); }
		static Bind Shared() { return { Kind::Shared, nullptr, 0 }; }
		/** @brief The pass's handle table (Dispatch::table), as a LATCH entry (two words). */
		static Bind Table() { return { Kind::Table, nullptr, 0 }; }
		/** @brief The same as a CBUFFER entry (one word). Faster for many full-screen passes on NVIDIA with D3D12, but not for all: measure. */
		static Bind ConstantTable() { return { Kind::ConstantTable, nullptr, 0 }; }
		/** @brief The dispatch's number among Dispatch::steps, as a PUSH entry. */
		static Bind Step() { return { Kind::Step, nullptr, 0 }; }
		/** @brief One Srv, Uav or Handle for each of Dispatch::steps, such as the views of a texture's mips. */
		static Bind PerStep(std::vector<Bind> a_steps)
		{
			Bind bind{ Kind::PerStep };
			bind.perStep = std::move(a_steps);
			return bind;
		}

	private:
		static Bind Of(Kind a_kind, const FrameAnchors::Texture& a_texture, std::uint32_t a_mip)
		{
			Bind bind{ a_kind, a_texture.Plain(), 0, a_mip };
			bind.slot = a_texture.Slot();
			return bind;
		}

		static Bind Stepped(Kind a_kind, std::uint32_t a_offset, std::uint32_t a_stride)
		{
			Bind bind{ a_kind, nullptr, a_offset };
			bind.stride = a_stride;
			return bind;
		}
	};

	/** @brief A fullscreen raster pass into one target or mip, or into the depth alone when no target is given. */
	struct Draw
	{
		std::string name;  // the pass is "<prefix>.<name>"
		std::shared_ptr<const RasterProgram> program;
		std::vector<Bind> bindings;
		FrameAnchors::Texture target;
		std::uint32_t mip = kAllMips;
		std::optional<std::uint32_t> slice;  // the one slice of an array target (its first mip)
		// SV_Target1 and up: whole textures, with the same load op.
		std::vector<FrameAnchors::Texture> extraTargets;
		// The render area. With width and height 0, the whole target, mip or depth of the version each preparation binds.
		RasterProgram::Viewport viewport;
		rhi::LoadOp load = rhi::LoadOp::Load;
		std::array<float, 4> clear{};       // with LoadOp::Clear
		std::optional<std::uint32_t> gate;  // the draw happens only on runs whose commit opened this entry of the builder's run gate
		// Gated apart from the passes that read what it writes, so its writes are not guaranteed in a run (org MayNotWrite). The alias
		// planners then keep a resource it writes first out of shared memory. Leave it off when the readers are gated with it.
		bool mayNotWrite = false;
		// Stored after the draw. Read-only unless the program's depth state writes depth or stencil.
		FrameAnchors::Texture depth;
		bool depthReadOnly = true;
		rhi::LoadOp depthLoad = rhi::LoadOp::Load;
		bool clearStencil = false;           // with a depthLoad of Clear
		std::uint32_t stencilReference = 0;  // for the stencil test and REPLACE
		// The four indirect words, in a buffer a GPU pass wrote. The gate can't close such a draw, since a kept recording draws again
		// with the counts it finds. So write zero counts on a run without it.
		std::shared_ptr<org::Resource> arguments;
		std::uint32_t argumentsOffset = 0;
		// Read through the Bind::Table entry of bindings (see Dispatch::table).
		std::vector<Bind> table;
		// Another count than the fullscreen triangle's is for a draw with no gate and no arguments.
		std::uint32_t vertexCount = 3;
		std::optional<std::array<float, 4>> blendFactor;  // for a blend state that reads it
	};

	struct Dispatch
	{
		std::string name;
		std::shared_ptr<const ComputeProgram> program;
		std::vector<Bind> bindings;
		std::array<std::uint32_t, 3> groups{ 1, 1, 1 };
		std::optional<std::uint32_t> gate;  // the builder's run gate entry, whose counts replace groups
		// The group counts, in a buffer a GPU pass wrote. As for Draw::arguments, write zeros on a run without the dispatch.
		std::shared_ptr<org::Resource> arguments;
		std::uint32_t argumentsOffset = 0;
		// Dispatches with consecutive gate entries, numbered in Bind::Step. There is no barrier between them, so none may read or write
		// what another writes.
		std::uint32_t steps = 1;
		bool mayNotWrite = false;  // as Draw::mayNotWrite
		// For a shader that reads more resources than the push block holds: one uint per entry, in the order of the shader's table
		// struct. Srv, Uav and Published entries hold their views' indices, Handle entries their value. The pass writes the table when it
		// is recorded. The bindings pass it as Bind::Table.
		std::vector<Bind> table;
	};

	/** @brief Copies a texture's first mips into another of the same size and format. A gated copy is recorded at execution. */
	struct Copy
	{
		std::string name;
		FrameAnchors::Texture source, target;
		std::uint32_t width = 0, height = 0;  // both 0: the smaller of the two versions each preparation binds
		std::optional<std::uint32_t> gate;
		// The gate entry that leaves the copy out, for one that runs unless its run says otherwise.
		std::optional<std::uint32_t> skipGate;
		bool mayNotWrite = false;
		std::uint32_t depth = 1;   // 0, with width and height 0: all of a volume, whose two versions then have one size
		std::uint32_t slices = 1;  // of an array or cube, each copied in turn
		std::uint32_t mips = 1;    // from the first, whose size is width and height
	};

	/**
	* @brief Clears a whole texture through its UAV. A gated clear is recorded at execution. Use it for per-run behaviour, such as a reset a
	* user asked for; a version's first contents are its Birth (Frame/Birth.h).
	*/
	struct Clear
	{
		std::string name;
		FrameAnchors::Texture target;
		std::array<float, 4> value{};
		std::optional<std::array<std::uint32_t, 4>> uintValue;  // for integer formats, in place of value
		std::optional<std::uint32_t> gate;
	};

	/** @brief A part of the run's latch region, copied to the start of a buffer. */
	struct LatchPart
	{
		std::shared_ptr<org::Resource> target;
		std::uint32_t offset = 0, bytes = 0;
	};

	/**
	* @brief Copies parts of the latch into buffers, which many readers read faster. Runs that left a_gate's entry closed need no copy,
	* though a kept recording may still make it.
	*/
	std::shared_ptr<org::RenderPass> MakeLatchCopy(std::vector<LatchPart> a_parts, std::shared_ptr<const org::LatchBlock> a_latch,
		std::shared_ptr<const RunGate> a_gate = {}, std::uint32_t a_entry = 0);

	/** @brief A twin's slot when it is versioned, else its graph resource. */
	FrameAnchors::Texture TextureOf(const GraphResources::Resource& a_twin);

	Clear ClearOf(std::string a_name, const GraphResources::Resource& a_twin, std::array<float, 4> a_value = {}, std::optional<std::uint32_t> a_gate = {});

	/** @brief For a client that lists its passes by hand. a_gate is needed when a_clear.gate is set. Record a gated one at execution. */
	std::shared_ptr<org::RenderPass> MakeClear(const Clear& a_clear, std::shared_ptr<const RunGate> a_gate = {});

	/** @brief The size is baked in, so a resize needs a new registration. */
	Copy CopyOf(std::string a_name, const GraphResources::Resource& a_source, const GraphResources::Resource& a_target, std::uint32_t a_width,
		std::uint32_t a_height);

	/** @brief Collects one client's passes for one anchor, with rising order keys. A step that cannot be made fails the builder and is left out. */
	class Builder
	{
	public:
		Builder(FrameAnchors::Anchor a_anchor, std::string a_prefix, std::int32_t a_orderBase, std::shared_ptr<const org::LatchBlock> a_latch = {},
			std::shared_ptr<const RunGate> a_gate = {});

		void Add(Draw a_draw);
		void Add(Dispatch a_dispatch);
		void Add(Copy a_copy);

		void Add(Clear a_clear);

		/** @brief A custom pass. a_atExecution records it after the run's commit. */
		void Add(std::string_view a_name, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution = false);

		/** @brief Keeps the first reason. */
		void Fail(std::string_view a_reason);

		bool Failed() const { return !failure.empty(); }
		const std::string& Failure() const { return failure; }

		/** @brief Whether the client has to set ClientDesc::sharedConstants. */
		bool ReadsSharedConstants() const { return sharedConstants; }

		/** @brief For a caller that handles Failed(). Others use TakeOrFatal. */
		std::vector<FrameAnchors::PassDesc> Take() { return std::move(passes); }

		/** @brief For ClientDesc::passes. A failed builder is fatal. */
		std::vector<FrameAnchors::PassDesc> TakeOrFatal(std::string_view a_area);

	private:
		bool Check(std::string_view a_name, const std::vector<Bind>& a_bindings, std::uint32_t a_programWords, std::optional<std::uint32_t> a_gate,
			const std::vector<Bind>& a_table = {}, std::uint32_t a_steps = 1);
		void Push(std::string_view a_step, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution = false);

		FrameAnchors::Anchor anchor;
		std::string prefix;
		std::int32_t orderBase = 0;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RunGate> gate;
		std::vector<FrameAnchors::PassDesc> passes;
		std::string failure;
		bool sharedConstants = false;
	};

	/** @brief The words a_bindings take, for a program's constantWords. */
	std::uint32_t WordCount(const std::vector<Bind>& a_bindings);

	/** @brief Defines as programs take them. ASCII only. */
	std::vector<std::pair<std::wstring, std::wstring>> Defines(const std::vector<std::pair<std::string, std::string>>& a_defines);

	/** @brief Render thread, at CS's setup, before any client adds a copy. Queues the depth copy programs. */
	void QueuePrograms();
}
