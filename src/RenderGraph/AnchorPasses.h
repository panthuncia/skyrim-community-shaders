#pragma once

#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/PassRuns.h"
#include "RenderGraph/RasterProgram.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <utility>
#include <vector>

namespace org
{
	class Buffer;
	class LatchBlock;
	class RecordingContext;
	class RenderPass;
	class RenderPassBuilder;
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
* @brief Passes for frame anchor clients, made from plain descriptions, so that a port lists its steps instead of writing pass classes.
* Fill a Builder in the client's make, and call its Finish last:
*
*     Builder builder(FrameAnchors::Anchor::PostComposite, "cs.my-feature");
*     builder.Add(Dispatch{ .name = "blur",
*         .program = program.Get(),
*         .bindings = { Bind::Srv(input), Bind::Uav(*output), Bind::Constants<BlurConstants>() },  // in the order of the shader's list
*         .prepare = [](Run<BlurConstants>& a_run) { a_run.Dispatch({ .Radius = Radius() }, Util::RenderDispatchCount()); } });
*     builder.Finish(a_client);
*
* A pass's commands are recorded once and submitted again every frame. What its prepare gives reaches them through a latch and a run gate
* that the builder owns. A client can own these itself instead, with Bind::Latch(offset), the gate fields and a commit, and end with
* TakeOrFatal. One client may mix both, one form per pass.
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
		const std::type_info* constants = nullptr;     // Latch and Constants: the pass's own, whose offset Builder::Finish sets
		std::string twin = {};                         // the name to register the resource under (FrameAnchors::Texture::Twin)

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
		/** @brief The constants that the pass's prepare gives with each dispatch or draw, for a CBUFFER entry. */
		template <class T>
		static Bind Constants()
		{
			return Own(Kind::Constants, typeid(T));
		}
		/** @brief The same, for a LATCH entry. */
		template <class T>
		static Bind Latch()
		{
			return Own(Kind::Latch, typeid(T));
		}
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
			bind.twin = a_texture.Twin();
			return bind;
		}

		static Bind Own(Kind a_kind, const std::type_info& a_type)
		{
			Bind bind{ a_kind };
			bind.constants = &a_type;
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
		// In place of gate. Without either, a finished builder draws on every run of an active client. A load of Clear, or a depthLoad of
		// Clear, clears on every run of the stage all the same.
		Prepare<DrawRun> prepare{};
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
		// The dispatches of the pass, numbered in Bind::Step: consecutive gate entries, or the most that prepare makes. There is no barrier
		// between them, so none may read or write what another writes.
		std::uint32_t steps = 1;
		bool mayNotWrite = false;  // as Draw::mayNotWrite
		// For a shader that reads more resources than the push block holds: one uint per entry, in the order of the shader's table
		// struct. Srv, Uav and Published entries hold their views' indices, Handle entries their value. The pass writes the table when it
		// is recorded. The bindings pass it as Bind::Table.
		std::vector<Bind> table;
		// In place of groups or gate. Without any of the two functions, a finished builder dispatches groups on every run of an active client.
		Prepare<Run> prepare{};
	};

	/**
	* @brief Copies a texture's first mips into another of the same size and format. A copy with a gate or a prepare is recorded at execution.
	* One without copies on every run of its stage, also while its client is inactive.
	*/
	struct Copy
	{
		std::string name;
		FrameAnchors::Texture source, target;
		std::uint32_t width = 0, height = 0;  // both 0: the smaller of the two versions each preparation binds
		std::optional<std::uint32_t> gate;
		// The gate entry that leaves the copy out, for one that runs unless its run says otherwise.
		std::optional<std::uint32_t> skipGate;
		bool mayNotWrite = false;
		std::uint32_t depth = 1;                  // 0, with width and height 0: all of a volume, whose two versions then have one size
		std::uint32_t slices = 1;                 // of an array or cube, each copied in turn
		std::uint32_t mips = 1;                   // from the first, whose size is width and height
		std::function<void(CopyRun&)> prepare{};  // in place of gate
	};

	/**
	* @brief Clears a whole texture through its UAV. As a Copy, it is recorded at execution with a gate or a prepare. Use it for per-run
	* behaviour, such as a reset a user asked for; a version's first contents are its Birth (Frame/Birth.h).
	*/
	struct Clear
	{
		std::string name;
		FrameAnchors::Texture target;
		std::array<float, 4> value{};
		std::optional<std::array<std::uint32_t, 4>> uintValue;  // for integer formats, in place of value
		std::optional<std::uint32_t> gate;
		std::function<void(ClearRun&)> prepare{};  // in place of gate
	};

	/**
	* @brief Work the other kinds don't cover, from three functions:
	*
	*     .declare = [texture](org::PassBuilder& a_pass) { return a_pass.UnorderedAccess(texture).View(); },
	*     .prepare = [](RecordRun<Data>& a_run) { if (HasWork()) a_run.Record(Data{ ... }); },
	*     .record = [](const org::DeclaredViewToken& a_view, const Data& a_data, org::PassRecordContext& a_recording) { ... },
	*
	* declare names every access and returns what record needs of it. prepare decides about the run. record makes the commands from its arguments
	* and from captures that never change, since it runs on a worker; with RecordRun<> it takes no data. The pass is recorded after the commit
	* on each run whose prepare asks for it.
	*
	* A record that opens a render pass on textures that can be resized takes their size too, after the data, as a
	* const FrameAnchors::Texture::Size&. sized names them.
	*/
	template <class Declare, class Prepare, class Record>
	struct Custom
	{
		std::string name;
		FrameAnchors::PassKind kind = FrameAnchors::PassKind::Compute;
		Declare declare;
		Prepare prepare;
		Record record;
		// Later runs submit the same commands again, so record may not depend on the run at all. Not for a pass with data.
		bool kept = false;
		// Of one size, else it is fatal. record gets the size of the versions it is recorded with.
		std::vector<FrameAnchors::Texture> sized{};
	};

	namespace Detail
	{
		/** @brief A Custom without its types. */
		struct CustomPass
		{
			std::string name;
			FrameAnchors::PassKind kind = FrameAnchors::PassKind::Compute;
			std::function<std::shared_ptr<const void>(org::RenderPassBuilder&)> declare;
			std::function<void(const PassState&)> prepare;
			std::function<void(const void* a_bindings, const void* a_data, const FrameAnchors::Texture::Size&, org::RecordingContext&)> record;
			bool hasData = false;
			bool kept = false;
			std::vector<FrameAnchors::Texture> sized;
		};

		template <class T>
		inline constexpr bool kIsOptional = false;
		template <class T>
		inline constexpr bool kIsOptional<std::optional<T>> = true;

		struct Prepared;
	}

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
		/** @brief a_prefix is the client's id. a_latch and a_gate are for passes that a commit of the client's own feeds. */
		Builder(FrameAnchors::Anchor a_anchor, std::string a_prefix, std::int32_t a_orderBase = 0, std::shared_ptr<const org::LatchBlock> a_latch = {},
			std::shared_ptr<const RunGate> a_gate = {});
		~Builder();
		Builder(const Builder&) = delete;
		Builder& operator=(const Builder&) = delete;

		void Add(Draw a_draw);
		void Add(Dispatch a_dispatch);
		void Add(Copy a_copy);

		void Add(Clear a_clear);

		template <class Declare, class Prepare, class Record>
		void Add(Custom<Declare, Prepare, Record> a_pass);

		/**
		* @brief A value that several prepares of the client share. a_make runs once per run, before the first prepare. If it returns an empty
		* optional, no pass of this builder has work on that run.
		*/
		template <class Make>
		auto EachRun(Make a_make);

		/**
		* @brief Hands the passes to the client. Call it last: it adds to the commit and registerResources that the client has. It fills in id,
		* passes and sharedConstants, and registers the graph resources that the passes name. Register others yourself, such as those only a
		* Custom declares. The prepares run after the client's own commit, in the order of the passes. A failed builder is fatal.
		*/
		void Finish(FrameAnchors::ClientDesc& a_client);

		/** @brief A custom pass. a_atExecution records it after the run's commit. */
		void Add(std::string_view a_name, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution = false);

		/** @brief Keeps the first reason. */
		void Fail(std::string_view a_reason);

		bool Failed() const { return !failure.empty(); }
		const std::string& Failure() const { return failure; }

		/** @brief Whether the client has to set ClientDesc::sharedConstants. */
		bool ReadsSharedConstants() const { return sharedConstants; }

		/** @brief For a caller that handles Failed(). Others use TakeOrFatal. A pass with a prepare needs Finish, and is fatal here. */
		std::vector<FrameAnchors::PassDesc> Take();

		/** @brief For the ClientDesc::passes of a client with a commit of its own. A failed builder is fatal. */
		std::vector<FrameAnchors::PassDesc> TakeOrFatal(std::string_view a_area);

	private:
		bool Check(std::string_view a_name, const std::vector<Bind>& a_bindings, std::uint32_t a_programWords, std::optional<std::uint32_t> a_gate,
			const std::vector<Bind>& a_table = {}, std::uint32_t a_steps = 1, const std::type_info* a_constants = nullptr);
		void Add(Detail::CustomPass a_pass);
		void AddEachRun(std::function<bool()> a_make);
		void Name(const FrameAnchors::Texture& a_texture);
		void Name(const std::vector<Bind>& a_bindings);
		void Push(std::string_view a_step, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution = false);

		FrameAnchors::Anchor anchor;
		std::string prefix;
		std::int32_t orderBase = 0;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RunGate> gate;
		std::vector<FrameAnchors::PassDesc> passes;
		std::string failure;
		bool sharedConstants = false;
		std::unique_ptr<Detail::Prepared> prepared;  // what Finish makes the latch, the gate and the commit from
	};

	template <class Declare, class Prepare, class Record>
	void Builder::Add(Custom<Declare, Prepare, Record> a_pass)
	{
		static_assert(std::is_invocable_v<Declare&, org::RenderPassBuilder&>, "declare takes an org::PassBuilder&");
		static_assert(Detail::TakesRun<Prepare, RecordRun>, "prepare takes a RecordRun<Data>&, or a RecordRun<>&");
		using Bindings = std::invoke_result_t<Declare&, org::RenderPassBuilder&>;
		using Data = Detail::RunType<RecordRun, Prepare>;
		using Size = FrameAnchors::Texture::Size;
		constexpr bool hasData = !std::is_same_v<Data, NoConstants>;
		constexpr bool takesSize = hasData ? std::is_invocable_v<const Record&, const Bindings&, const Data&, const Size&, org::RecordingContext&> :
		                                     std::is_invocable_v<const Record&, const Bindings&, const Size&, org::RecordingContext&>;
		if constexpr (hasData)
			static_assert(takesSize || std::is_invocable_v<const Record&, const Bindings&, const Data&, org::RecordingContext&>,
				"record takes what declare returned, the data, the size if it asks for one and an org::PassRecordContext&, and changes none of its captures");
		else
			static_assert(takesSize || std::is_invocable_v<const Record&, const Bindings&, org::RecordingContext&>,
				"record takes what declare returned, the size if it asks for one and an org::PassRecordContext&, and changes none of its captures");
		Detail::CustomPass pass{ .name = std::move(a_pass.name), .kind = a_pass.kind, .hasData = hasData, .kept = a_pass.kept, .sized = std::move(a_pass.sized) };
		if (takesSize == pass.sized.empty())
			return Fail(pass.name + ": record takes a size, and sized names the textures it is of: give both or neither");
		if (pass.kept && hasData)
			return Fail(pass.name + ": a kept pass takes no data, since later runs submit its first commands");
		pass.declare = [declare = std::move(a_pass.declare)](org::RenderPassBuilder& a_builder) mutable -> std::shared_ptr<const void> {
			return std::make_shared<const Bindings>(declare(a_builder));
		};
		pass.record = [record = std::move(a_pass.record)](const void* a_bindings, [[maybe_unused]] const void* a_data, [[maybe_unused]] const Size& a_size, org::RecordingContext& a_recording) {
			const auto& bindings = *static_cast<const Bindings*>(a_bindings);
			if constexpr (hasData && takesSize)
				record(bindings, *static_cast<const Data*>(a_data), a_size, a_recording);
			else if constexpr (hasData)
				record(bindings, *static_cast<const Data*>(a_data), a_recording);
			else if constexpr (takesSize)
				record(bindings, a_size, a_recording);
			else
				record(bindings, a_recording);
		};
		pass.prepare = [prepare = std::move(a_pass.prepare)](const Detail::PassState& a_state) mutable {
			RecordRun<Data> run(a_state);
			prepare(run);
		};
		Add(std::move(pass));
	}

	template <class Make>
	auto Builder::EachRun(Make a_make)
	{
		using Result = std::invoke_result_t<Make&>;
		if constexpr (Detail::kIsOptional<Result>) {
			auto value = std::make_shared<Result>();
			AddEachRun([value, make = std::move(a_make)]() mutable {
				*value = make();
				return value->has_value();
			});
			return PerRun<typename Result::value_type>(std::move(value));
		} else {
			auto value = std::make_shared<std::optional<Result>>();
			AddEachRun([value, make = std::move(a_make)]() mutable {
				value->emplace(make());
				return true;
			});
			return PerRun<Result>(std::move(value));
		}
	}

	/** @brief The words a_bindings take, for a program's constantWords. */
	std::uint32_t WordCount(const std::vector<Bind>& a_bindings);

	/** @brief Defines as programs take them. ASCII only. */
	std::vector<std::pair<std::wstring, std::wstring>> Defines(const std::vector<std::pair<std::string, std::string>>& a_defines);

	/** @brief Render thread, at CS's setup, before any client adds a copy. Queues the depth copy programs. */
	void QueuePrograms();
}
