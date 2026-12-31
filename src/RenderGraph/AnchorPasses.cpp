
#include "RenderGraph/AnchorPasses.h"

#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/DxgiFormats.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RasterProgram.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"

#include <ORGModuleServices/Passes/UavClearPass.h>
#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <Render/RunSlots.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/Buffers/VersionedBuffer.h>
#include <Resources/GloballyIndexedResource.h>
#include <Resources/ResourceIdentifier.h>
#include <Resources/VersionedTexture.h>
#include <rhi_helpers.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <span>
#include <tuple>

namespace RenderGraph::AnchorPasses
{
	namespace Detail
	{
		struct PassState
		{
			std::string name;                              // "<prefix>.<pass>"
			std::shared_ptr<const org::LatchBlock> latch;  // null when no pass of the builder takes constants
			std::shared_ptr<const RunGate> gate;
			std::shared_ptr<const org::RunSlots<void>> data;  // a Custom's with data
			std::uint32_t offset = 0, stride = 0, bytes = 0;  // of the constants of each dispatch
			std::uint32_t entry = 0, entries = 1;             // in the gate
			std::uint32_t vertexCount = 3;
		};

		/** @brief A pass that Finish gives its place in the latch and the gate. */
		struct PreparedPass
		{
			PassState state;
			bool constantBuffer = false;  // the constants need a constant buffer's alignment
			bool finishOnly = true;       // has a prepare. A pass of fixed size also works without Finish
			std::function<void(const PassState&)> prepare;
			std::function<void(const PassState&)> place;  // tells the pass's spec, before any graph makes the pass
		};

		struct Twin
		{
			std::string name;
			std::shared_ptr<org::VersionedTexture> slot;
			std::shared_ptr<org::VersionedBuffer> buffer;
			std::shared_ptr<org::Resource> resource;
		};

		struct Prepared
		{
			std::vector<std::function<bool()>> eachRun;
			std::vector<PreparedPass> passes;
			std::vector<Twin> twins;
		};

		void RunBase::AfterSubmit(std::function<void()> a_done) const { FrameAnchors::AfterSubmit(std::move(a_done)); }

		std::uint32_t RunBase::Next(const void* a_constants, std::uint32_t a_bytes)
		{
			if (used >= state.entries)
				RenderGraph::Fatal(state.name, std::format("prepare asked for more work than the pass has room for ({}, Dispatch::steps)", state.entries));
			const std::uint32_t index = used++;
			if (a_constants)
				state.latch->Write(RunGate::Current(), state.offset + index * state.stride, { static_cast<const std::byte*>(a_constants), a_bytes });
			return state.entry + index;
		}

		void RunBase::OpenDispatch(const Groups& a_groups, const void* a_constants, std::uint32_t a_bytes)
		{
			state.gate->OpenDispatch(Next(a_constants, a_bytes), a_groups.x, a_groups.y, a_groups.z);
		}

		void RunBase::OpenDraw(const void* a_constants, std::uint32_t a_bytes)
		{
			state.gate->OpenDraw(Next(a_constants, a_bytes), state.vertexCount);
		}

		void RunBase::OpenOnce(std::shared_ptr<const void> a_data)
		{
			const auto entry = Next(nullptr, 0);
			if (a_data)
				state.data->Store(RunGate::Current(), std::move(a_data));
			state.gate->OpenDispatch(entry, 1);
		}
	}

	namespace
	{
		// What Packed accepts and refuses.
		struct PackedSample
		{
			float3 a;
			float b;
			float4 rows[2];
			float2 c;
			uint d;
		};
		struct CrossesRow
		{
			float3 a;
			float2 b;
		};
		struct SmallArray
		{
			float a[4];
		};
		struct NestedOffRow
		{
			float a[1];
			PackedSample b;
		};
		struct WithBool
		{
			bool a;
		};
		static_assert(ConstantFields::Packed<PackedSample>() && !ConstantFields::Packed<CrossesRow>() && !ConstantFields::Packed<SmallArray>() &&
					  !ConstantFields::Packed<NestedOffRow>() && !ConstantFields::Packed<WithBool>());

		struct PushWords
		{
			std::array<std::uint32_t, ShaderBindings::kMaxPushWords> data{};
			std::uint32_t count = 0;

			std::span<const std::uint32_t> Span() const { return { data.data(), count }; }
		};

		bool ReadsShared(const std::vector<Bind>& a_bindings)
		{
			return std::ranges::any_of(a_bindings, [](const Bind& a_bind) { return a_bind.kind == Bind::Kind::Shared; });
		}

		org::ResourcePtrAndRange MipOf(const std::shared_ptr<org::Resource>& a_texture, std::uint32_t a_mip)
		{
			return org::Subresources(a_texture, org::Mip(a_mip, 1));
		}

		org::ResourceResolverAndRange SlotOf(const org::VersionedTexture& a_slot, std::uint32_t a_mip)
		{
			org::ResourceResolverAndRange declared(a_slot);
			if (a_mip != kAllMips) {
				declared.range.mipLower = { org::BoundType::Exact, a_mip };
				declared.range.mipUpper = { org::BoundType::Exact, a_mip };
			}
			return declared;
		}

		struct DeclaredBindings
		{
			// One view per entry and one per step of a PerStep entry. Empty for the kinds that declare none.
			std::vector<org::DeclaredViewToken> views;
			std::vector<org::DeclaredViewToken> table;
			SharedConstants::Bindings shared;
		};

		org::DeclaredViewToken DeclareOne(org::PassBuilder& a_builder, const Bind& a_bind)
		{
			if (a_bind.kind == Bind::Kind::ConstantBuffer)
				return a_builder.ConstantBuffer(a_bind.resource).View();
			const bool whole = a_bind.mip == kAllMips;
			const std::uint32_t mip = whole ? 0u : a_bind.mip;
			const auto view = [&](const auto& a_resource) {
				return a_bind.kind == Bind::Kind::Uav ? a_builder.UnorderedAccess(a_resource, org::UavView{ .variant = a_bind.variant, .mip = mip }).View() :
				                                        a_builder.ShaderResource(a_resource, org::SrvView{ .variant = a_bind.variant, .mip = mip }).View();
			};
			if (a_bind.buffer)
				return view(org::ResourceResolverAndRange(*a_bind.buffer));
			if (a_bind.kind == Bind::Kind::Published)
				return view(org::ResourceIdentifier(a_bind.id));
			if (a_bind.kind != Bind::Kind::Srv && a_bind.kind != Bind::Kind::Uav)
				return {};
			if (a_bind.slot)
				return view(SlotOf(*a_bind.slot, a_bind.mip));
			return whole ? view(a_bind.resource) : view(MipOf(a_bind.resource, a_bind.mip));
		}

		DeclaredBindings DeclareBindings(org::PassBuilder& a_builder, const std::vector<Bind>& a_bindings, const std::vector<Bind>& a_table = {})
		{
			DeclaredBindings declared;
			declared.views.reserve(a_bindings.size());
			for (const auto& bind : a_bindings) {
				if (bind.kind == Bind::Kind::PerStep)
					for (const auto& step : bind.perStep)
						declared.views.push_back(DeclareOne(a_builder, step));
				else
					declared.views.push_back(DeclareOne(a_builder, bind));
			}
			declared.table.reserve(a_table.size());
			for (const auto& bind : a_table)
				declared.table.push_back(DeclareOne(a_builder, bind));
			if (ReadsShared(a_bindings))
				declared.shared = SharedConstants::Declare(a_builder);
			return declared;
		}

		/** @brief A pass's handle table: made when a recording first needs it, and again only when its indices change. */
		struct TableCache
		{
			std::mutex mutex;
			std::vector<std::uint32_t> words;
			std::shared_ptr<org::LatchBlock> block;
		};

		/** @brief A new block for new indices, never a write into the old one, which replayed recordings still read. */
		const org::LatchBlock& TableOf(const std::vector<Bind>& a_table, const DeclaredBindings& a_declared, TableCache& a_cache, std::string_view a_name,
			org::PassRecordContext& a_recording)
		{
			std::vector<std::uint32_t> words(a_table.size());
			for (std::size_t i = 0; i < a_table.size(); ++i)
				words[i] = a_table[i].kind == Bind::Kind::Handle ? a_table[i].value : a_recording.Index(a_declared.table[i]);
			std::scoped_lock lock(a_cache.mutex);
			if (!a_cache.block || a_cache.words != words) {
				auto block = org::LatchBlock::CreateDedicated(std::format("{}.table", a_name), static_cast<std::uint32_t>(words.size() * sizeof(std::uint32_t)));
				std::memcpy(block->Bytes().data(), words.data(), words.size() * sizeof(std::uint32_t));
				a_cache.block = std::move(block);
				a_cache.words = std::move(words);
			}
			a_recording.Retain(std::shared_ptr<const void>(a_cache.block));
			return *a_cache.block;
		}

		/** @brief a_own holds the entries that the pass's prepare gives, a_latch the others. */
		PushWords FillWords(const std::vector<Bind>& a_bindings, const DeclaredBindings& a_declared, const org::LatchBlock* a_latch,
			const org::LatchBlock* a_own, org::PassRecordContext& a_recording, const org::LatchBlock* a_table = nullptr, std::uint32_t a_step = 0)
		{
			PushWords words;
			std::size_t firstView = 0;
			for (const auto& entry : a_bindings) {
				const bool perStep = entry.kind == Bind::Kind::PerStep;
				const auto& bind = perStep ? entry.perStep[a_step] : entry;
				const auto view = firstView + (perStep ? a_step : 0);
				firstView += perStep ? entry.perStep.size() : 1;
				const auto* latchBlock = bind.constants ? a_own : a_latch;
				switch (bind.kind) {
				case Bind::Kind::Srv:
				case Bind::Kind::Uav:
				case Bind::Kind::Published:
				case Bind::Kind::ConstantBuffer:
					words.data[words.count++] = a_recording.Index(a_declared.views[view]);
					break;
				case Bind::Kind::Handle:
					words.data[words.count++] = bind.value;
					break;
				case Bind::Kind::Latch:
					{
						// Builder::Check refuses these entries without a latch, and a Table entry without a table.
						const auto latch = ShaderBindings::LatchOf(*latchBlock, a_recording.Run(), bind.value + a_step * bind.stride);
						words.data[words.count++] = latch.handle;
						words.data[words.count++] = latch.offset;
						break;
					}
				case Bind::Kind::Constants:
					words.data[words.count++] = ShaderBindings::ConstantsOf(*latchBlock, a_recording.Run(), bind.value + a_step * bind.stride);
					break;
				case Bind::Kind::Shared:
					{
						const auto shared = SharedConstants::Index(a_recording, a_declared.shared);
						for (const auto handle : { shared.frameBuffer, shared.sharedData, shared.featureData })
							words.data[words.count++] = handle;
						break;
					}
				case Bind::Kind::Table:
					words.data[words.count++] = a_table->SrvIndex();
					words.data[words.count++] = 0;
					break;
				case Bind::Kind::ConstantTable:
					words.data[words.count++] = ShaderBindings::ConstantsOf(*a_table, a_recording.Run());
					break;
				case Bind::Kind::Step:
					words.data[words.count++] = a_step;
					break;
				case Bind::Kind::PerStep:  // Builder::Check refuses one inside another
					break;
				}
			}
			return words;
		}

		/** @brief What a pass is made from at a build. Only its table's buffer comes later. */
		template <class Step>
		struct Spec
		{
			Step step;
			std::shared_ptr<const org::LatchBlock> latch;
			std::shared_ptr<const RunGate> gate;
			std::shared_ptr<const org::LatchBlock> own = {};  // what the pass's prepare writes
			std::shared_ptr<TableCache> table = std::make_shared<TableCache>();
		};

		template <class Step>
		struct SpecFrame
		{
			std::shared_ptr<const Spec<Step>> spec;
		};

		struct DrawBindings
		{
			std::vector<org::DeclaredViewToken> targets;  // the draw's target, then its extra ones; none for the depth alone
			DeclaredBindings declared;
			std::optional<org::DeclaredViewToken> depth;
			std::optional<org::ResourceBindingToken> arguments;
		};

		struct DrawFrame
		{
			std::shared_ptr<const Spec<Draw>> spec;
			RasterProgram::Viewport viewport;
			std::optional<rhi::Viewport> clippedViewport;
		};

		/**
		* @brief The render area as given, or the whole target, mip or depth that the preparation binds. It ends where the smallest target ends, since a
		* render-sized target can stand beside a screen-sized one. The viewport then stays unclipped, so the geometry lands where it would.
		*/
		DrawFrame DrawFrameOf(const std::shared_ptr<const Spec<Draw>>& a_spec, const org::PassPrepareContext& a_context)
		{
			const auto& draw = a_spec->step;
			auto area = draw.viewport;
			if (!area.width && !area.height) {
				const auto size = (draw.target ? draw.target : draw.depth).PreparedSize(a_context);
				const std::uint32_t mip = draw.mip == kAllMips ? 0u : draw.mip;
				area.width = (std::max)(size.width >> mip, 1u);
				area.height = (std::max)(size.height >> mip, 1u);
			}
			DrawFrame frame{ .spec = a_spec, .viewport = area };
			for (const auto& extra : draw.extraTargets) {
				const auto size = extra.PreparedSize(a_context);
				frame.viewport.width = (std::min)(frame.viewport.width, size.width > area.x ? size.width - area.x : 0u);
				frame.viewport.height = (std::min)(frame.viewport.height, size.height > area.y ? size.height - area.y : 0u);
			}
			if (frame.viewport.width != area.width || frame.viewport.height != area.height)
				frame.clippedViewport = rhi::Viewport{ .x = static_cast<float>(area.x),
					.y = static_cast<float>(area.y),
					.width = static_cast<float>(area.width),
					.height = static_cast<float>(area.height),
					.minDepth = area.minDepth,
					.maxDepth = area.maxDepth };
			return frame;
		}

		/** @brief Whether the pass clears something, which it does on every run, even when the gate leaves the draw closed. */
		bool Clears(const Draw& a_draw)
		{
			return a_draw.load == rhi::LoadOp::Clear || a_draw.depthLoad == rhi::LoadOp::Clear;
		}

		class FullscreenPass final : public org::TypedRenderGraphPass<FullscreenPass, DrawFrame, DrawBindings>
		{
		public:
			explicit FullscreenPass(std::shared_ptr<const Spec<Draw>> a_spec) :
				spec(std::move(a_spec)) {}

			DrawBindings Declare(org::PassBuilder& a_builder)
			{
				const auto& draw = spec->step;
				if (draw.mayNotWrite && !Clears(draw))
					a_builder.MayNotWrite();
				std::vector<org::DeclaredViewToken> targets;
				if (draw.target)
					targets.push_back(draw.slice           ? a_builder.RenderTarget(org::Subresources(draw.target.Plain(), org::Mip(0, 1), org::Slice(*draw.slice, 1)), org::RtvView{ .slice = *draw.slice }).View() :
									  draw.mip == kAllMips ? a_builder.RenderTarget(draw.target).View() :
									  draw.target.Slot()   ? a_builder.RenderTarget(SlotOf(*draw.target.Slot(), draw.mip), org::RtvView{ .mip = draw.mip }).View() :
															 a_builder.RenderTarget(MipOf(draw.target.Plain(), draw.mip), org::RtvView{ .mip = draw.mip }).View());
				for (const auto& target : draw.extraTargets)
					targets.push_back(a_builder.RenderTarget(target).View());
				std::optional<org::DeclaredViewToken> depth;
				if (draw.depth)
					depth = draw.depthReadOnly ? a_builder.DepthRead(draw.depth).View() : a_builder.DepthReadWrite(draw.depth).View();
				std::optional<org::ResourceBindingToken> arguments;
				if (draw.arguments)
					arguments = a_builder.IndirectArguments(draw.arguments);
				return { std::move(targets), DeclareBindings(a_builder, draw.bindings, draw.table), depth, arguments };
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(spec.get())); }

			// The size of the target's bound version is one of the things a kept recording checks itself.
			DrawFrame Prepare(const DrawBindings&, const org::PassPrepareContext& a_context) const { return DrawFrameOf(spec, a_context); }

			// The run counts only through SkipsAtExecution and the latch regions, which a kept recording's stable run pins (LatchBlock). So a kept
			// late batch keeps its list.
			static constexpr bool kRecordKeyedBySkip = true;
			// Record reads only its run, bindings and frame data. Both flags mean the same in the passes below.
			static constexpr bool kRecordOnWorker = true;

			static bool SkipsAtExecution(const DrawBindings&, const DrawFrame& a_frame, const org::PassRecordContext& a_recording)
			{
				const auto& spec = *a_frame.spec;
				return spec.step.gate && spec.gate && !Clears(spec.step) && !spec.gate->IsOpen(a_recording.Run(), *spec.step.gate);
			}

			static void Record(const DrawBindings& a_bindings, const DrawFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& spec = *a_frame.spec;
				const auto& draw = spec.step;
				const auto* table = draw.table.empty() ? nullptr : &TableOf(draw.table, a_bindings.declared, *spec.table, draw.name, a_recording);
				const auto words = FillWords(draw.bindings, a_bindings.declared, spec.latch.get(), spec.own.get(), a_recording, table);
				std::array<RasterProgram::Colour, 8> colours{};
				std::size_t colourCount = 0;
				for (const auto& target : a_bindings.targets)
					colours[colourCount++] = { .view = &target, .load = draw.load, .clear = draw.clear };
				RasterProgram::Depth depth{};
				if (a_bindings.depth)
					depth = { .view = &*a_bindings.depth, .readOnly = draw.depthReadOnly, .load = draw.depthLoad, .clearStencil = draw.clearStencil };
				RasterProgram::DrawDesc desc{ .colours = { colours.data(), colourCount },
					.depth = a_bindings.depth ? &depth : nullptr,
					.viewport = a_frame.viewport,
					.dynamicViewport = a_frame.clippedViewport,
					.constants = words.Span(),
					.debugName = draw.name.c_str(),
					.stencilReference = draw.stencilReference };
				desc.vertexCount = draw.vertexCount;
				if (a_bindings.arguments) {
					desc.indirectBuffer = a_recording.Resolve(*a_bindings.arguments).GetHandle();
					desc.indirectBufferOffset = draw.argumentsOffset;
				} else if (draw.gate) {
					desc.indirect = &spec.gate->Latch();
					desc.indirectOffset = spec.gate->Offset(*draw.gate);
				}
				if (draw.blendFactor)
					a_recording.Commands().SetBlendFactor(draw.blendFactor->data());
				draw.program->Draw(a_recording, desc);
			}

		private:
			std::shared_ptr<const Spec<Draw>> spec;
		};

		struct DispatchBindings
		{
			DeclaredBindings declared;
			std::optional<org::ResourceBindingToken> arguments;
		};

		class DispatchPass final : public org::TypedRenderGraphPass<DispatchPass, SpecFrame<Dispatch>, DispatchBindings>
		{
		public:
			explicit DispatchPass(std::shared_ptr<const Spec<Dispatch>> a_spec) :
				spec(std::move(a_spec)) {}

			DispatchBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				if (spec->step.mayNotWrite)
					a_builder.MayNotWrite();
				std::optional<org::ResourceBindingToken> arguments;
				if (spec->step.arguments)
					arguments = a_builder.IndirectArguments(spec->step.arguments);
				return { DeclareBindings(a_builder, spec->step.bindings, spec->step.table), arguments };
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(spec.get())); }

			SpecFrame<Dispatch> Prepare(const DispatchBindings&, const org::PassPrepareContext&) const { return { spec }; }

			static constexpr bool kRecordKeyedBySkip = true;
			static constexpr bool kRecordOnWorker = true;

			static bool SkipsAtExecution(const DispatchBindings&, const SpecFrame<Dispatch>& a_frame, const org::PassRecordContext& a_recording)
			{
				const auto& spec = *a_frame.spec;
				if (!spec.step.gate || !spec.gate)
					return false;
				for (std::uint32_t i = 0; i < spec.step.steps; ++i)
					if (spec.gate->IsOpen(a_recording.Run(), *spec.step.gate + i))
						return false;
				return true;
			}

			static void Record(const DispatchBindings& a_bindings, const SpecFrame<Dispatch>& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& spec = *a_frame.spec;
				const auto& dispatch = spec.step;
				const auto* table = dispatch.table.empty() ? nullptr : &TableOf(dispatch.table, a_bindings.declared, *spec.table, dispatch.name, a_recording);
				for (std::uint32_t i = 0; i < dispatch.steps; ++i) {
					const auto words = FillWords(dispatch.bindings, a_bindings.declared, spec.latch.get(), spec.own.get(), a_recording, table, i);
					if (a_bindings.arguments)
						dispatch.program->DispatchIndirect(a_recording, words.Span(), a_recording.Resolve(*a_bindings.arguments).GetHandle(), dispatch.argumentsOffset);
					else if (dispatch.gate)
						spec.gate->Dispatch(a_recording, *dispatch.program, words.Span(), *dispatch.gate + i);
					else
						dispatch.program->Dispatch(a_recording, words.Span(), dispatch.groups[0], dispatch.groups[1], dispatch.groups[2]);
				}
			}

		private:
			std::shared_ptr<const Spec<Dispatch>> spec;
		};

		struct CustomSpec
		{
			Detail::CustomPass pass;
			std::shared_ptr<const RunGate> gate;
			std::uint32_t entry = 0;
			std::shared_ptr<org::RunSlots<void>> data;
		};

		struct CustomFrame
		{
			std::shared_ptr<const CustomSpec> spec;
			FrameAnchors::Texture::Size size;  // of the pass's sized textures
		};

		struct CustomBindings
		{
			std::shared_ptr<const void> declared;
		};

		/** @brief A Custom. With Kept, a late batch submits the pass's list again while its gate's answer holds. */
		template <bool Kept>
		class LambdaPass final : public org::TypedRenderGraphPass<LambdaPass<Kept>, CustomFrame, CustomBindings>
		{
		public:
			explicit LambdaPass(std::shared_ptr<const CustomSpec> a_spec) :
				spec(std::move(a_spec)) {}

			CustomBindings Declare(org::PassBuilder& a_builder) { return { spec->pass.declare(a_builder) }; }

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(spec.get())); }

			// The versions that the preparation binds, since a revision may be prepared for a new size while the old one is adopted.
			CustomFrame Prepare(const CustomBindings&, const org::PassPrepareContext& a_context) const
			{
				CustomFrame frame{ spec };
				const auto& sized = spec->pass.sized;
				for (std::size_t i = 0; i < sized.size(); ++i) {
					const auto size = sized[i].PreparedSize(a_context);
					if (i && (size.width != frame.size.width || size.height != frame.size.height))
						RenderGraph::Fatal(spec->pass.name, "the pass's textures differ in size");
					frame.size = size;
				}
				return frame;
			}

			static constexpr bool kRecordKeyedBySkip = Kept;
			static constexpr bool kRecordOnWorker = true;

			static bool SkipsAtExecution(const CustomBindings&, const CustomFrame& a_frame, const org::PassRecordContext& a_recording)
			{
				return !a_frame.spec->gate->IsOpen(a_recording.Run(), a_frame.spec->entry);
			}

			static void Record(const CustomBindings& a_bindings, const CustomFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& spec = *a_frame.spec;
				const auto data = spec.data ? spec.data->Find(a_recording.Run()) : nullptr;
				if (spec.data && !data)
					RenderGraph::Fatal(spec.pass.name, "the pass was recorded for a run whose prepare gave it no data");
				spec.pass.record(a_bindings.declared.get(), data.get(), a_frame.size, a_recording);
			}

		private:
			std::shared_ptr<const CustomSpec> spec;
		};

		struct LatchCopyBindings
		{
			std::vector<org::ResourceBindingToken> targets;
		};

		struct LatchCopyFrame
		{
			std::vector<LatchPart> parts;
			std::shared_ptr<const org::LatchBlock> latch;
			std::shared_ptr<const RunGate> gate;
			std::uint32_t entry = 0;
		};

		class LatchCopyPass final : public org::TypedRenderGraphPass<LatchCopyPass, LatchCopyFrame, LatchCopyBindings>
		{
		public:
			explicit LatchCopyPass(LatchCopyFrame a_frame) :
				frame(std::move(a_frame)) {}

			LatchCopyBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				LatchCopyBindings bindings;
				for (const auto& part : frame.parts)
					bindings.targets.push_back(a_builder.CopyDestination(part.target));
				return bindings;
			}

			void Revision(std::vector<std::uint64_t>& a_out) const
			{
				FrameAnchors::RevisionOf(a_out, frame.latch.get(), frame.gate.get());
				a_out.push_back(frame.entry);
				for (const auto& part : frame.parts)
					a_out.push_back(std::uint64_t{ part.offset } << 32 | part.bytes);
			}

			LatchCopyFrame Prepare(const LatchCopyBindings&, const org::PassPrepareContext&) const { return frame; }

			static constexpr bool kRecordKeyedBySkip = true;
			static constexpr bool kRecordOnWorker = true;

			// A kept recording copies on closed runs too, which is harmless: its readers do nothing then.
			static bool SkipsAtExecution(const LatchCopyBindings&, const LatchCopyFrame& a_frame, const org::PassRecordContext& a_recording)
			{
				return a_frame.gate && !a_frame.gate->IsOpen(a_recording.Run(), a_frame.entry);
			}

			static void Record(const LatchCopyBindings& a_bindings, const LatchCopyFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto region = a_frame.latch->At(a_recording.Run());
				const auto source = region.buffer->GetAPIResource().GetHandle();
				for (std::size_t i = 0; i < a_frame.parts.size(); ++i)
					a_recording.Commands().CopyBufferRegion(a_recording.Resolve(a_bindings.targets[i]).GetHandle(), 0, source,
						region.offset + a_frame.parts[i].offset, a_frame.parts[i].bytes);
			}

		private:
			LatchCopyFrame frame;
		};

		struct CopyBindings
		{
			org::ResourceBindingToken source, target;
		};

		struct CopyFrame
		{
			std::shared_ptr<const Spec<Copy>> spec;
			std::uint32_t width = 0, height = 0;
		};

		/** @brief As given, or the smaller of the two versions the preparation binds, since a revision may be prepared while old ones are adopted. */
		std::pair<std::uint32_t, std::uint32_t> CopyExtent(const Copy& a_copy, const org::PassPrepareContext& a_context)
		{
			// A copy region of zero extents is the whole mip.
			if (a_copy.width || a_copy.height || !a_copy.depth)
				return { a_copy.width, a_copy.height };
			const auto source = a_copy.source.PreparedSize(a_context);
			const auto target = a_copy.target.PreparedSize(a_context);
			return { (std::min)(source.width, target.width), (std::min)(source.height, target.height) };
		}

		bool SkipsCopy(const Spec<Copy>& a_spec, const org::RunRef& a_run)
		{
			const auto& copy = a_spec.step;
			return a_spec.gate && ((copy.gate && !a_spec.gate->IsOpen(a_run, *copy.gate)) || (copy.skipGate && a_spec.gate->IsOpen(a_run, *copy.skipGate)));
		}

		class CopyPass final : public org::TypedRenderGraphPass<CopyPass, CopyFrame, CopyBindings>
		{
		public:
			explicit CopyPass(std::shared_ptr<const Spec<Copy>> a_spec) :
				spec(std::move(a_spec)) {}

			CopyBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				const auto& copy = spec->step;
				if (copy.mayNotWrite)
					a_builder.MayNotWrite();
				return { a_builder.CopySource(copy.source), a_builder.CopyDestination(copy.target) };
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(spec.get())); }

			CopyFrame Prepare(const CopyBindings&, const org::PassPrepareContext& a_context) const
			{
				const auto [width, height] = CopyExtent(spec->step, a_context);
				return { spec, width, height };
			}

			static constexpr bool kRecordKeyedBySkip = true;
			static constexpr bool kRecordOnWorker = true;

			static bool SkipsAtExecution(const CopyBindings&, const CopyFrame& a_frame, const org::PassRecordContext& a_recording)
			{
				return SkipsCopy(*a_frame.spec, a_recording.Run());
			}

			static void Record(const CopyBindings& a_bindings, const CopyFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& copy = a_frame.spec->step;
				const auto targetHandle = a_recording.Resolve(a_bindings.target).GetHandle();
				const auto sourceHandle = a_recording.Resolve(a_bindings.source).GetHandle();
				for (std::uint32_t mip = 0; mip < copy.mips; ++mip) {
					// A size of 0 is the whole mip.
					const auto sizeAt = [mip](std::uint32_t a_size) { return a_size ? (std::max)(a_size >> mip, 1u) : 0u; };
					const auto width = sizeAt(a_frame.width), height = sizeAt(a_frame.height);
					for (std::uint32_t slice = 0; slice < copy.slices; ++slice) {
						const rhi::TextureCopyRegion target{ .texture = targetHandle, .mip = mip, .arraySlice = slice, .width = width, .height = height, .depth = copy.depth };
						const rhi::TextureCopyRegion source{ .texture = sourceHandle, .mip = mip, .arraySlice = slice, .width = width, .height = height, .depth = copy.depth };
						a_recording.Commands().CopyTextureRegion(target, source);
					}
				}
			}

		private:
			std::shared_ptr<const Spec<Copy>> spec;
		};

		/** @brief Unknown for anything but a depth format, typeless or typed. */
		rhi::Format DepthViewFormatOf(rhi::Format a_format)
		{
			for (const auto typeless : DxgiFormats::kTypelessDepthFormats) {
				const auto dsv = rhi::helpers::ToRHI(DxgiFormats::DepthFormatsOf(typeless).dsv);
				if (a_format == rhi::helpers::ToRHI(typeless) || a_format == dsv)
					return dsv;
			}
			return rhi::Format::Unknown;
		}

		/** @brief For a depth texture of one slice, else Unknown. Read from the views, since ORG's own depth textures have no RHI description. */
		rhi::Format DepthCopyFormat(const FrameAnchors::Texture& a_texture)
		{
			const auto current = a_texture.Current();
			if (!current || !current->HasDSV() || current->GetNumDSVSlices() != 1)
				return rhi::Format::Unknown;
			return DepthViewFormatOf(a_texture.Format());
		}

		bool HasStencil(rhi::Format a_depthFormat)
		{
			for (const auto typeless : DxgiFormats::kTypelessDepthFormats)
				if (const auto dsv = DxgiFormats::DepthFormatsOf(typeless).dsv; a_depthFormat == rhi::helpers::ToRHI(dsv))
					return DxgiFormats::HasStencil(dsv);
			return false;
		}

		/** @brief Written once at setup (QueuePrograms). A format with stencil has no program where shaders cannot write stencil. */
		struct DepthCopies
		{
			bool queued = false;
			std::map<rhi::Format, Programs::Fixed<RasterProgram>> programs;
		};

		DepthCopies& DepthCopyPrograms()
		{
			static DepthCopies s_copies;
			return s_copies;
		}

		Programs::Fixed<RasterProgram> DepthCopyProgram(rhi::Format a_depthFormat)
		{
			const auto& copies = DepthCopyPrograms();
			if (!copies.queued)
				RenderGraph::Fatal("AnchorPasses", "a depth copy was added before CS's setup queued the depth copy programs");
			const auto found = copies.programs.find(a_depthFormat);
			return found == copies.programs.end() ? Programs::Fixed<RasterProgram>() : found->second;
		}

		void QueueDepthCopy(rhi::Format a_depthFormat)
		{
			const auto device = org::host::Device(*RenderGraphRuntime::Get().Host());
			const bool stencil = HasStencil(a_depthFormat);
			::FixedFunctionFeatureInfo features{};
			if (stencil && (!rhi::IsOk(device.QueryFeatureInfo(&features.header)) || !features.stencilExport))
				return;
			RasterProgram::Desc desc{ .pixelSource = "RenderGraph/DepthCopy.hlsl",
				.pixelEntry = L"PSMain",
				.vertexSource = "RenderGraph/DepthCopy.hlsl",
				.vertexEntry = L"VSMain",
				.constantWords = stencil ? 2u : 1u,
				.depthFormat = a_depthFormat,
				.commonDefines = false };
			if (stencil)
				desc.defines.emplace_back(L"DEPTH_COPY_STENCIL", L"1");
			desc.depth = { .depthEnable = true, .depthWrite = true, .depthFunc = rhi::CompareOp::Always };
			if (stencil) {
				const rhi::StencilFaceState replace{ .passOp = rhi::StencilOp::Replace, .func = rhi::CompareOp::Always };
				desc.depth.stencilEnable = true;
				desc.depth.front = replace;
				desc.depth.back = replace;
			}
			DepthCopyPrograms().programs.emplace(a_depthFormat, Programs::Queue("AnchorPasses depth copy", std::move(desc)));
		}

		struct DepthCopyBindings
		{
			org::DeclaredViewToken depth, stencil, target;
		};

		struct DepthCopyFrame
		{
			std::shared_ptr<const Spec<Copy>> spec;
			std::shared_ptr<const RasterProgram> program;
			bool stencil = false;
			std::uint32_t width = 0, height = 0;  // this frame's (Prepare)
		};

		/** @brief A depth copy as a fullscreen draw. A transfer copy leaves the depth layouts, and AMD's driver then decompresses and
		*  recompresses the image. */
		class DepthCopyPass final : public org::TypedRenderGraphPass<DepthCopyPass, DepthCopyFrame, DepthCopyBindings>
		{
		public:
			explicit DepthCopyPass(DepthCopyFrame a_frame) :
				frame(std::move(a_frame)) {}

			DepthCopyBindings Declare(org::PassBuilder& a_builder)
			{
				const auto& copy = frame.spec->step;
				if (copy.mayNotWrite)
					a_builder.MayNotWrite();
				DepthCopyBindings bindings{};
				if (frame.stencil) {
					const std::array<org::SrvView, 2> views{ org::SrvView{}, org::SrvView{ .variant = static_cast<std::uint32_t>(org::SRVViewType::Texture2DStencil) } };
					const auto use = a_builder.ShaderResource(copy.source, std::span<const org::SrvView>(views));
					bindings.depth = use.View(0);
					bindings.stencil = use.View(1);
				} else {
					bindings.depth = a_builder.ShaderResource(copy.source).View();
				}
				bindings.target = a_builder.DepthReadWrite(copy.target).View();
				return bindings;
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { a_out.push_back(reinterpret_cast<std::uintptr_t>(frame.spec.get())); }

			DepthCopyFrame Prepare(const DepthCopyBindings&, const org::PassPrepareContext& a_context) const
			{
				auto prepared = frame;
				std::tie(prepared.width, prepared.height) = CopyExtent(frame.spec->step, a_context);
				return prepared;
			}

			static constexpr bool kRecordKeyedBySkip = true;
			static constexpr bool kRecordOnWorker = true;

			static bool SkipsAtExecution(const DepthCopyBindings&, const DepthCopyFrame& a_frame, const org::PassRecordContext& a_recording)
			{
				return SkipsCopy(*a_frame.spec, a_recording.Run());
			}

			static void Record(const DepthCopyBindings& a_bindings, const DepthCopyFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& copy = a_frame.spec->step;
				const std::array<std::uint32_t, 2> words{ a_recording.Index(a_bindings.depth), a_frame.stencil ? a_recording.Index(a_bindings.stencil) : 0u };
				const RasterProgram::Depth depth{ .view = &a_bindings.target, .readOnly = false, .load = rhi::LoadOp::DontCare };
				const RasterProgram::DrawDesc desc{ .depth = &depth,
					.viewport = { .width = a_frame.width, .height = a_frame.height },
					.constants = std::span<const std::uint32_t>(words.data(), a_frame.stencil ? 2u : 1u),
					.debugName = copy.name.c_str() };
				a_frame.program->Draw(a_recording, desc);
			}

		private:
			DepthCopyFrame frame;
		};
	}

	namespace
	{
		/** @brief A dispatch or draw for Finish. a_fixed asks for its fixed size, when it has no prepare. */
		template <class Step>
		Detail::PreparedPass PreparedOf(const std::shared_ptr<Spec<Step>>& a_spec, std::string a_name, std::uint32_t a_entries,
			std::function<void(const Detail::PassState&)> a_fixed)
		{
			const auto& step = a_spec->step;
			Detail::PreparedPass pass{ .finishOnly = static_cast<bool>(step.prepare), .prepare = step.prepare ? step.prepare.call : std::move(a_fixed) };
			pass.state.name = std::move(a_name);
			pass.state.entries = a_entries;
			pass.state.bytes = step.prepare.bytes;
			if constexpr (std::same_as<Step, Draw>)
				pass.state.vertexCount = step.vertexCount;
			pass.constantBuffer = std::ranges::any_of(step.bindings, [](const Bind& a_bind) { return a_bind.constants && a_bind.kind == Bind::Kind::Constants; });
			pass.place = [spec = a_spec](const Detail::PassState& a_state) {
				spec->step.gate = a_state.entry;
				spec->gate = a_state.gate;
				spec->own = a_state.latch;
				for (auto& bind : spec->step.bindings)
					if (bind.constants) {
						bind.value = a_state.offset;
						bind.stride = a_state.stride;
					}
			};
			return pass;
		}

		template <class RunType>
		Detail::PreparedPass PreparedOnce(std::string a_name, std::function<void(RunType&)> a_prepare, std::function<void(const Detail::PassState&)> a_place)
		{
			Detail::PreparedPass pass{ .prepare = [prepare = std::move(a_prepare)](const Detail::PassState& a_state) {
										  RunType run(a_state);
										  prepare(run);
									  },
				.place = std::move(a_place) };
			pass.state.name = std::move(a_name);
			return pass;
		}
	}

	Bind Bind::Srv(const GraphResources::Resource& a_twin, std::uint32_t a_mip)
	{
		const bool versioned = a_twin.Versioned() || a_twin.BufferVersions();
		Bind bind = Srv(versioned ? std::shared_ptr<org::Resource>() : a_twin.Graph(), a_mip);
		bind.slot = a_twin.Versioned();
		bind.buffer = a_twin.BufferVersions();
		bind.twin = a_twin.Name();
		return bind;
	}

	Bind Bind::Uav(const GraphResources::Resource& a_twin, std::uint32_t a_mip)
	{
		Bind bind = Srv(a_twin, a_mip);
		bind.kind = Kind::Uav;
		return bind;
	}

	FrameAnchors::Texture TextureOf(const GraphResources::Resource& a_twin)
	{
		if (const auto& slot = a_twin.Versioned())
			return FrameAnchors::Texture(a_twin.Name(), slot).Named(a_twin.Name());
		return FrameAnchors::Texture(a_twin.Graph()).Named(a_twin.Name());
	}

	Clear ClearOf(std::string a_name, const GraphResources::Resource& a_twin, std::array<float, 4> a_value, std::optional<std::uint32_t> a_gate)
	{
		return Clear{ .name = std::move(a_name), .target = TextureOf(a_twin), .value = a_value, .gate = a_gate };
	}

	std::shared_ptr<org::RenderPass> MakeClear(const Clear& a_clear, std::shared_ptr<const RunGate> a_gate)
	{
		const org::services::UavClearGate gate = a_clear.gate ? org::services::UavClearGate{ std::move(a_gate), *a_clear.gate } : org::services::UavClearGate{};
		org::services::UavClearTarget target{ a_clear.target.Slot(), a_clear.target.Plain() };
		return a_clear.uintValue ? org::services::MakeUavClearPassUint(std::move(target), *a_clear.uintValue, gate) :
		                           org::services::MakeUavClearPass(std::move(target), a_clear.value, gate);
	}

	std::shared_ptr<org::RenderPass> MakeLatchCopy(std::vector<LatchPart> a_parts, std::shared_ptr<const org::LatchBlock> a_latch,
		std::shared_ptr<const RunGate> a_gate, std::uint32_t a_entry)
	{
		return std::make_shared<LatchCopyPass>(LatchCopyFrame{ std::move(a_parts), std::move(a_latch), std::move(a_gate), a_entry });
	}

	Copy CopyOf(std::string a_name, const GraphResources::Resource& a_source, const GraphResources::Resource& a_target, std::uint32_t a_width,
		std::uint32_t a_height)
	{
		return Copy{ .name = std::move(a_name), .source = TextureOf(a_source), .target = TextureOf(a_target), .width = a_width, .height = a_height };
	}

	Bind Bind::SrvBuffer(std::shared_ptr<org::VersionedBuffer> a_buffer)
	{
		Bind bind{ Kind::Srv };
		bind.buffer = std::move(a_buffer);
		return bind;
	}

	Bind Bind::SrvArray(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip)
	{
		Bind bind = Srv(a_texture, a_mip);
		bind.variant = static_cast<std::uint32_t>(org::SRVViewType::Texture2DArrayFull);
		return bind;
	}

	Bind Bind::SrvCube(const FrameAnchors::Texture& a_texture)
	{
		Bind bind = Srv(a_texture);
		bind.variant = static_cast<std::uint32_t>(org::SRVViewType::TextureCube);
		return bind;
	}

	Bind Bind::UavArray(const FrameAnchors::Texture& a_texture, std::uint32_t a_mip)
	{
		Bind bind = Uav(a_texture, a_mip);
		bind.variant = static_cast<std::uint32_t>(org::UAVViewType::Texture2DArrayFull);
		return bind;
	}

	Builder::Builder(FrameAnchors::Anchor a_anchor, std::string a_prefix, std::int32_t a_orderBase, std::shared_ptr<const org::LatchBlock> a_latch,
		std::shared_ptr<const RunGate> a_gate) :
		anchor(a_anchor), prefix(std::move(a_prefix)), orderBase(a_orderBase), latch(std::move(a_latch)), gate(std::move(a_gate)),
		prepared(std::make_unique<Detail::Prepared>())
	{}

	Builder::~Builder() = default;

	std::uint32_t WordCount(const std::vector<Bind>& a_bindings)
	{
		std::uint32_t words = 0;
		for (const auto& bind : a_bindings)
			words += bind.kind == Bind::Kind::Latch || bind.kind == Bind::Kind::Table ? 2u : (bind.kind == Bind::Kind::Shared ? SharedConstants::kWords : 1u);
		return words;
	}

	bool Builder::Check(std::string_view a_name, const std::vector<Bind>& a_bindings, std::uint32_t a_programWords, std::optional<std::uint32_t> a_gate,
		const std::vector<Bind>& a_table, std::uint32_t a_steps, const std::type_info* a_constants)
	{
		const auto fail = [&](std::string_view a_why) {
			Fail(std::format("{}: {}", a_name, a_why));
			return false;
		};
		const auto tables = std::ranges::count_if(a_bindings, [](const Bind& a_bind) { return a_bind.kind == Bind::Kind::Table || a_bind.kind == Bind::Kind::ConstantTable; });
		if (tables != (a_table.empty() ? 0 : 1))
			return fail(std::format("{} table entries in the push block and {} table words", tables, a_table.size()));
		for (const auto& bind : a_table) {
			if (bind.kind != Bind::Kind::Srv && bind.kind != Bind::Kind::Uav && bind.kind != Bind::Kind::Published && bind.kind != Bind::Kind::Handle)
				return fail("a table entry is an Srv, Uav, Published or Handle");
			if ((bind.kind == Bind::Kind::Srv || bind.kind == Bind::Kind::Uav) && !bind.resource && !bind.slot && !bind.buffer)
				return fail("a table input is missing");
			if (bind.kind == Bind::Kind::Published && !PublishedResources::IsRegistered(bind.id))
				return fail(std::format("{} is not published", bind.id));
		}
		for (const auto& bind : a_bindings) {
			if (bind.kind == Bind::Kind::PerStep) {
				if (bind.perStep.size() != a_steps)
					return fail(std::format("an entry for {} steps, the pass has {}", bind.perStep.size(), a_steps));
				for (const auto& step : bind.perStep) {
					if (step.kind != Bind::Kind::Srv && step.kind != Bind::Kind::Uav && step.kind != Bind::Kind::Handle)
						return fail("a step's entry is an Srv, Uav or Handle");
					if (step.kind != Bind::Kind::Handle && !step.resource && !step.slot && !step.buffer)
						return fail("a step's input is missing");
				}
			}
			if ((bind.kind == Bind::Kind::Srv || bind.kind == Bind::Kind::Uav || bind.kind == Bind::Kind::ConstantBuffer) && !bind.resource && !bind.slot && !bind.buffer)
				return fail("an input is missing");
			if (bind.kind == Bind::Kind::Published && !PublishedResources::IsRegistered(bind.id))
				return fail(std::format("{} is not published", bind.id));
			if (bind.constants) {
				if (!a_constants)
					return fail("a constants entry, and no prepare that gives constants");
				if (*bind.constants != *a_constants)
					return fail(std::format("the constants entry is a {}, prepare gives a {}", bind.constants->name(), a_constants->name()));
				continue;
			}
			if ((bind.kind == Bind::Kind::Latch || bind.kind == Bind::Kind::Constants) && !latch)
				return fail("a latch entry without the client's latch");
			if (bind.kind == Bind::Kind::Latch && bind.value >= latch->Stride())
				return fail(std::format("byte {} is past the latch's end", bind.value));
			if (bind.kind == Bind::Kind::Constants && (bind.value % org::ConstantViews::kAlignment || bind.value >= latch->Stride()))
				return fail(std::format("a constant buffer cannot start at byte {} of the latch", bind.value));
		}
		if (a_constants && std::ranges::none_of(a_bindings, [](const Bind& a_bind) { return a_bind.constants != nullptr; }))
			return fail(std::format("prepare gives a {}, and no Bind::Constants or Bind::Latch of it is among the bindings", a_constants->name()));
		if (const auto words = WordCount(a_bindings); words != a_programWords)
			return fail(std::format("{} push words, the program takes {}", words, a_programWords));
		if (a_gate && (!gate || *a_gate >= gate->Entries()))
			return fail(std::format("gate entry {} is not one of the client's gate", *a_gate));
		sharedConstants = sharedConstants || ReadsShared(a_bindings);
		return true;
	}

	void Builder::Push(std::string_view a_step, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution)
	{
		passes.push_back({ .name = std::format("{}.{}", prefix, a_step),
			.anchor = anchor,
			.order = orderBase + static_cast<std::int32_t>(passes.size()),
			.kind = a_kind,
			.make = std::move(a_make),
			.atExecution = a_atExecution });
	}

	void Builder::Add(Draw a_draw)
	{
		if (!a_draw.program || (!a_draw.target && (!a_draw.depth || !a_draw.extraTargets.empty())) || std::ranges::any_of(a_draw.extraTargets, [](const auto& a_target) { return !a_target; }))
			return Fail(std::format("{}: a program or target is missing", a_draw.name));
		if (static_cast<bool>(a_draw.depth) != a_draw.program->hasDepth)
			return Fail(std::format("{}: {}", a_draw.name, a_draw.program->hasDepth ? "the program has a depth format and no depth target is given" : "a depth target is given and the program has no depth format"));
		if (const auto targets = (a_draw.target ? 1u : 0u) + a_draw.extraTargets.size(); targets != a_draw.program->targetCount)
			return Fail(std::format("{}: {} targets, the program has {}", a_draw.name, targets, a_draw.program->targetCount));
		if (a_draw.prepare && (a_draw.gate || a_draw.arguments))
			return Fail(std::format("{}: a pass with a prepare takes no gate and no arguments", a_draw.name));
		if (!Check(a_draw.name, a_draw.bindings, a_draw.program->constantWords, a_draw.gate, a_draw.table, 1, a_draw.prepare.type))
			return;
		for (const auto* bindings : { &a_draw.bindings, &a_draw.table })
			Name(*bindings);
		for (const auto* target : { &a_draw.target, &a_draw.depth })
			Name(*target);
		for (const auto& target : a_draw.extraTargets)
			Name(target);
		const std::string step = a_draw.name;
		a_draw.name = std::format("{}.{}", prefix, step);
		auto spec = std::make_shared<Spec<Draw>>(Spec<Draw>{ std::move(a_draw), latch, gate });
		if (!spec->step.gate && !spec->step.arguments)
			prepared->passes.push_back(PreparedOf(spec, spec->step.name, 1, [](const Detail::PassState& a_state) { DrawRun<>(a_state).Draw(); }));
		Push(step, FrameAnchors::PassKind::Render, [spec]() -> std::shared_ptr<org::RenderPass> { return std::make_shared<FullscreenPass>(spec); });
	}

	void Builder::Add(Dispatch a_dispatch)
	{
		if (!a_dispatch.program)
			return Fail(std::format("{}: a program is missing", a_dispatch.name));
		if (a_dispatch.prepare && (a_dispatch.gate || a_dispatch.arguments))
			return Fail(std::format("{}: a pass with a prepare takes no gate and no arguments", a_dispatch.name));
		if (!Check(a_dispatch.name, a_dispatch.bindings, a_dispatch.program->constantWords, a_dispatch.gate, a_dispatch.table, a_dispatch.steps, a_dispatch.prepare.type))
			return;
		if (!a_dispatch.steps || (a_dispatch.steps > 1 && !a_dispatch.prepare && (!a_dispatch.gate || *a_dispatch.gate + a_dispatch.steps > gate->Entries())))
			return Fail(std::format("{}: {} dispatches need as many gate entries", a_dispatch.name, a_dispatch.steps));
		for (const auto* bindings : { &a_dispatch.bindings, &a_dispatch.table })
			Name(*bindings);
		const std::string step = a_dispatch.name;
		auto spec = std::make_shared<Spec<Dispatch>>(Spec<Dispatch>{ std::move(a_dispatch), latch, gate });
		if (!spec->step.gate && !spec->step.arguments)
			prepared->passes.push_back(PreparedOf(spec, std::format("{}.{}", prefix, step), spec->step.steps, [groups = spec->step.groups](const Detail::PassState& a_state) {
				Run<>(a_state).Dispatch({ groups[0], groups[1], groups[2] });
			}));
		Push(step, FrameAnchors::PassKind::Compute, [spec]() -> std::shared_ptr<org::RenderPass> { return std::make_shared<DispatchPass>(spec); });
	}

	void Builder::Add(Copy a_copy)
	{
		if (!a_copy.source || !a_copy.target || !a_copy.width != !a_copy.height || (!a_copy.depth && a_copy.width) || !a_copy.slices || !a_copy.mips)
			return Fail(std::format("{}: the copy's textures or size are missing", a_copy.name));
		for (const auto& entry : { a_copy.gate, a_copy.skipGate })
			if (entry && (!gate || *entry >= gate->Entries()))
				return Fail(std::format("{}: gate entry {} is not one of the client's gate", a_copy.name, *entry));
		if (a_copy.prepare && (a_copy.gate || a_copy.skipGate))
			return Fail(std::format("{}: a pass with a prepare takes no gate", a_copy.name));
		Name(a_copy.source);
		Name(a_copy.target);
		const std::string step = a_copy.name;
		// A copy cannot take its work from the gate, so a gated one is recorded at execution.
		const bool atExecution = a_copy.gate || a_copy.skipGate || a_copy.prepare;
		const auto depthFormat = a_copy.depth == 1 && a_copy.slices == 1 && a_copy.mips == 1 ? DepthCopyFormat(a_copy.target) : rhi::Format::Unknown;
		auto program = depthFormat != rhi::Format::Unknown && DepthCopyFormat(a_copy.source) == depthFormat ? DepthCopyProgram(depthFormat) :
		                                                                                                      Programs::Fixed<RasterProgram>();
		auto spec = std::make_shared<Spec<Copy>>(Spec<Copy>{ std::move(a_copy), latch, gate });
		if (spec->step.prepare)
			prepared->passes.push_back(PreparedOnce<CopyRun>(std::format("{}.{}", prefix, step), spec->step.prepare, [spec](const Detail::PassState& a_state) {
				spec->step.gate = a_state.entry;
				spec->gate = a_state.gate;
			}));
		if (program) {
			// The program is read at a graph build, after CS's setup built it.
			Push(step, FrameAnchors::PassKind::Render, [spec, program, stencil = HasStencil(depthFormat)]() -> std::shared_ptr<org::RenderPass> { return std::make_shared<DepthCopyPass>(DepthCopyFrame{ spec, program.Get(), stencil }); }, atExecution);
			return;
		}
		Push(step, FrameAnchors::PassKind::Copy, [spec]() -> std::shared_ptr<org::RenderPass> { return std::make_shared<CopyPass>(spec); }, atExecution);
	}

	void Builder::Add(Clear a_clear)
	{
		if (!a_clear.target)
			return Fail(std::format("{}: the texture to clear is missing", a_clear.name));
		if (a_clear.gate && (!gate || *a_clear.gate >= gate->Entries()))
			return Fail(std::format("{}: gate entry {} is not one of the client's gate", a_clear.name, *a_clear.gate));
		if (a_clear.prepare && a_clear.gate)
			return Fail(std::format("{}: a pass with a prepare takes no gate", a_clear.name));
		Name(a_clear.target);
		const std::string step = a_clear.name;
		auto spec = std::make_shared<Spec<Clear>>(Spec<Clear>{ std::move(a_clear), nullptr, gate });
		if (spec->step.prepare)
			prepared->passes.push_back(PreparedOnce<ClearRun>(std::format("{}.{}", prefix, step), spec->step.prepare, [spec](const Detail::PassState& a_state) {
				spec->step.gate = a_state.entry;
				spec->gate = a_state.gate;
			}));
		Push(step, FrameAnchors::PassKind::Compute, [spec]() { return MakeClear(spec->step, spec->gate); }, spec->step.gate || spec->step.prepare);
	}

	void Builder::Add(Detail::CustomPass a_pass)
	{
		const std::string step = a_pass.name;
		a_pass.name = std::format("{}.{}", prefix, step);
		auto spec = std::make_shared<CustomSpec>(CustomSpec{ .pass = std::move(a_pass) });
		if (spec->pass.hasData)
			spec->data = std::make_shared<org::RunSlots<void>>();
		Detail::PreparedPass pass{ .prepare = spec->pass.prepare, .place = [spec](const Detail::PassState& a_state) {
									  spec->entry = a_state.entry;
									  spec->gate = a_state.gate;
								  } };
		pass.state.name = spec->pass.name;
		pass.state.data = spec->data;
		prepared->passes.push_back(std::move(pass));
		Push(
			step, spec->pass.kind, [spec]() -> std::shared_ptr<org::RenderPass> {
				if (spec->pass.kept)
					return std::make_shared<LambdaPass<true>>(spec);
				return std::make_shared<LambdaPass<false>>(spec);
			},
			true);
	}

	void Builder::AddEachRun(std::function<bool()> a_make) { prepared->eachRun.push_back(std::move(a_make)); }

	void Builder::Name(const FrameAnchors::Texture& a_texture)
	{
		if (!a_texture.Twin().empty())
			prepared->twins.push_back({ a_texture.Twin(), a_texture.Slot(), nullptr, a_texture.Plain() });
	}

	void Builder::Name(const std::vector<Bind>& a_bindings)
	{
		for (const auto& bind : a_bindings) {
			if (!bind.twin.empty())
				prepared->twins.push_back({ bind.twin, bind.slot, bind.buffer, bind.resource });
			Name(bind.perStep);
		}
	}

	void Builder::Finish(FrameAnchors::ClientDesc& a_client)
	{
		if (!prepared->passes.empty() && (a_client.repeats || a_client.maxInstances > 1))
			Fail("a client that repeats or has instances takes no prepare: its commit writes each tap's entries itself");
		if (Failed())
			RenderGraph::Fatal(prefix, failure);

		std::uint32_t bytes = 0, entries = 0;
		for (auto& pass : prepared->passes) {
			auto& state = pass.state;
			state.entry = std::exchange(entries, entries + state.entries);
			if (state.bytes) {
				const std::uint32_t alignment = pass.constantBuffer ? org::ConstantViews::kAlignment : 16u;
				const auto aligned = [alignment](std::uint32_t a_bytes) { return (a_bytes + alignment - 1) / alignment * alignment; };
				state.stride = aligned(state.bytes);
				state.offset = aligned(bytes);
				bytes = state.offset + state.stride * state.entries;
			}
		}
		const std::shared_ptr<const org::LatchBlock> ownLatch = bytes ? RenderGraph::MakeLatch(prefix + ".prepared", bytes) : nullptr;
		const std::shared_ptr<const RunGate> ownGate = entries ? RunGate::Create(prefix + ".prepared", entries) : nullptr;
		for (auto& pass : prepared->passes) {
			pass.state.latch = ownLatch;
			pass.state.gate = ownGate;
			pass.place(pass.state);
		}

		if (a_client.id.empty())
			a_client.id = prefix;
		std::ranges::move(passes, std::back_inserter(a_client.passes));
		a_client.sharedConstants = a_client.sharedConstants || sharedConstants;
		if (!prepared->twins.empty())
			a_client.registerResources = [first = std::move(a_client.registerResources), twins = std::move(prepared->twins)](org::RenderGraph& a_graph) {
				if (first)
					first(a_graph);
				for (const auto& twin : twins)
					GraphResources::Register(a_graph, twin.name, twin.slot, twin.buffer, twin.resource);
			};
		if (!prepared->passes.empty())
			a_client.commit = [first = std::move(a_client.commit), at = anchor, shared = std::shared_ptr<const Detail::Prepared>(std::move(prepared))](const FrameAnchors::Point& a_point) {
				if (first)
					first(a_point);
				// The passes of another anchor of the client have a run of their own.
				if (a_point.anchor != at || !std::ranges::all_of(shared->eachRun, [](const auto& a_make) { return a_make(); }))
					return;
				for (const auto& pass : shared->passes)
					pass.prepare(pass.state);
			};
		// A builder is used once.
		prepared = std::make_unique<Detail::Prepared>();
		passes.clear();
	}

	void Builder::Add(std::string_view a_name, FrameAnchors::PassKind a_kind, std::function<std::shared_ptr<org::RenderPass>()> a_make, bool a_atExecution)
	{
		if (!a_make)
			return Fail(std::format("{}: no pass", a_name));
		Push(a_name, a_kind, std::move(a_make), a_atExecution);
	}

	void Builder::Fail(std::string_view a_reason)
	{
		if (failure.empty())
			failure = std::format("{}: {}", prefix, a_reason);
	}

	std::vector<FrameAnchors::PassDesc> Builder::Take()
	{
		if (std::ranges::any_of(prepared->passes, &Detail::PreparedPass::finishOnly) || !prepared->eachRun.empty())
			RenderGraph::Fatal(prefix, "a pass has a prepare, so the client needs Builder::Finish");
		return std::move(passes);
	}

	std::vector<FrameAnchors::PassDesc> Builder::TakeOrFatal(std::string_view a_area)
	{
		if (Failed())
			RenderGraph::Fatal(a_area, failure);
		return Take();
	}

	void QueuePrograms()
	{
		auto& copies = DepthCopyPrograms();
		if (copies.queued || !Programs::Available())
			return;
		for (const auto typeless : DxgiFormats::kTypelessDepthFormats)
			QueueDepthCopy(rhi::helpers::ToRHI(DxgiFormats::DepthFormatsOf(typeless).dsv));
		copies.queued = true;
	}

	std::vector<std::pair<std::wstring, std::wstring>> Defines(const std::vector<std::pair<std::string, std::string>>& a_defines)
	{
		std::vector<std::pair<std::wstring, std::wstring>> wide;
		for (const auto& [name, value] : a_defines)
			wide.emplace_back(std::wstring(name.begin(), name.end()), std::wstring(value.begin(), value.end()));
		return wide;
	}
}
