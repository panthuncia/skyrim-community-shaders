
#include "DynamicCubemapsPasses.h"
#include "Snapshot/EngineReads.h"

#include "Features/DynamicCubemaps.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"

#include "Deferred.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/FileTexture.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/PublishedResources.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "Utils/D3D.h"
#include <ORGModuleServices/Passes/GenerateMipsPass.h>

#include <OpenRenderGraph/Host/HostOptions.h>
#include <Render/LatchBlock.h>
#include <Render/OwnedDescriptorBinding.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/ExternalTextureResource.h>
#include <Resources/GloballyIndexedResource.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	constexpr const char* kClientId = "cs.dyncubemaps";
	constexpr const char* kDetectShader = "DynamicCubemaps/DetectCaptureLightingCS.hlsl";
	constexpr const char* kUpdateShader = "DynamicCubemaps/UpdateCubemapCS.hlsl";
	constexpr const char* kInferShader = "DynamicCubemaps/InferCubemapCS.hlsl";
	constexpr const char* kIrradianceShader = "DynamicCubemaps/SpecularIrradianceCS.hlsl";
	constexpr const char* kEncodeShader = "DynamicCubemaps/BC6HEncodeCS.hlsl";
	constexpr const char* kPublishShader = "DynamicCubemaps/PublishCubemapCS.hlsl";
	constexpr std::string_view kDefaultCubemapId = "DynamicCubemaps::DefaultCubemap";

	// 256 x 256 down to 1 x 1.
	constexpr std::uint32_t kMips = 9;
	constexpr std::uint32_t kSize = 1u << (kMips - 1);
	constexpr std::uint32_t kFaces = 6;
	// After Subsurface Scattering's passes (199-202) at DeferredPasses.
	constexpr std::int32_t kOrder = 300;

	using ShaderBindings::Handle;
	using Groups = org::services::GenerateMipsGroups;

	// The environment's, the reflections', and the reflections' with the sky hidden.
	enum Variant : std::uint32_t
	{
		kBase,
		kReflections,
		kFake,
		kVariants,
	};

	// Push blocks in each shader's list order.
	struct CaptureBlock  // 48 bytes
	{
		SharedConstants::Handles shared;
		Handle dynamicCubemap, raw, position, lightingState, depth, color;
		ShaderBindings::Latch updateData;
	};
	struct InferBlock  // 36 bytes
	{
		SharedConstants::Handles shared;
		Handle envCapture, reflections, defaultCubemap, inferred, sampler;
	};
	struct IrradianceBlock  // 36 bytes, PUSH struct on a 16-byte boundary
	{
		SharedConstants::Handles shared;
		Handle input, output, sampler, pad;
		float roughness;
	};
	struct EncodeBlock  // 32 bytes, PUSH struct on a 16-byte boundary
	{
		Handle source, output, pad[2];
		std::uint32_t blocksX, blocksY, mip, pad2;
	};
	struct PublishBlock  // 8 bytes
	{
		Handle source, destination;
	};
	static_assert(ShaderBindings::Words<CaptureBlock>() == 12 && ShaderBindings::Words<InferBlock>() == 9 &&
				  ShaderBindings::Words<IrradianceBlock>() == 9 && ShaderBindings::Words<EncodeBlock>() == 8 && ShaderBindings::Words<PublishBlock>() == 2);

	/** @brief The capture constants, then the group counts of every indirect dispatch. */
	struct FrameLatch
	{
		DynamicCubemaps::UpdateCubemapCB capture;
		Groups detect[2];
		Groups update[kVariants];
		Groups captureMips[2][kMips - 1];
		Groups infer[kVariants];
		Groups inferredMips[kMips - 1];
		Groups irradiance[kMips - 1];  // mips 1 to 8
		Groups encode[2][kMips];
		Groups publish[2][kMips];
	};
	static_assert(sizeof(DynamicCubemaps::UpdateCubemapCB) == 32 && sizeof(Groups) == 16 && offsetof(FrameLatch, detect) == 32);

	constexpr std::uint32_t GroupsOffset(std::size_t a_fieldOffset, std::uint32_t a_index) { return static_cast<std::uint32_t>(a_fieldOffset) + a_index * sizeof(Groups); }

	/** @brief The BC6H blocks along a mip's edge. Mips under 4x4 still take one block. */
	constexpr std::uint32_t BlocksOf(std::uint32_t a_mip) { return (std::max)((kSize >> a_mip) / 4, 1u); }

	using Program = RenderGraph::Programs::Fixed<ComputeProgram>;

	struct Programs
	{
		Program detect;
		std::array<Program, kVariants> update, infer;
		Program irradiance, encode, publish, mips;
	};

	template <class Block>
	Program QueueProgram(const char* a_source, const wchar_t* a_define = nullptr)
	{
		ComputeProgram::Desc desc{ .source = a_source, .constantWords = ShaderBindings::Words<Block>() };
		if (a_define)
			desc.defines.push_back({ a_define, L"" });
		return RenderGraph::Programs::Queue("DynamicCubemaps", std::move(desc));
	}

	std::shared_ptr<const Programs> QueuePrograms()
	{
		auto programs = std::make_shared<Programs>();
		programs->detect = QueueProgram<CaptureBlock>(kDetectShader);
		constexpr std::array<const wchar_t*, kVariants> defines{ nullptr, L"REFLECTIONS", L"FAKEREFLECTIONS" };
		for (std::uint32_t variant = 0; variant < kVariants; ++variant) {
			programs->update[variant] = QueueProgram<CaptureBlock>(kUpdateShader, defines[variant]);
			programs->infer[variant] = QueueProgram<InferBlock>(kInferShader, defines[variant]);
		}
		programs->irradiance = QueueProgram<IrradianceBlock>(kIrradianceShader);
		programs->encode = QueueProgram<EncodeBlock>(kEncodeShader);
		programs->publish = QueueProgram<PublishBlock>(kPublishShader);
		programs->mips = RenderGraph::Programs::Queue("DynamicCubemaps", ComputeProgram::GenerateMips(true));
		return programs;
	}

	// The default view (UINT32_MAX) or a variant, at a mip.
	struct ViewDesc
	{
		std::uint32_t variant = UINT32_MAX;
		std::uint32_t mip = 0;
	};

	constexpr std::uint32_t kUavArray = static_cast<std::uint32_t>(org::UAVViewType::Texture2DArrayFull);
	constexpr std::uint32_t kSrvArray = static_cast<std::uint32_t>(org::SRVViewType::Texture2DArrayFull);

	struct Use
	{
		FrameAnchors::Texture resource;  // an import's slot, or a twin's resource
		bool write = false;
		std::vector<ViewDesc> views{ ViewDesc{} };
	};

	struct Word
	{
		enum class Kind : std::uint8_t
		{
			Literal,
			View,   // value is the view's index, in declaration order
			Latch,  // two words, value is the byte offset in the region
		};
		Kind kind = Kind::Literal;
		std::uint32_t value = 0;
	};

	Word Literal(std::uint32_t a_value) { return { Word::Kind::Literal, a_value }; }
	Word View(std::uint32_t a_index) { return { Word::Kind::View, a_index }; }
	Word LatchAt(std::uint32_t a_offset) { return { Word::Kind::Latch, a_offset }; }

	struct Dispatch
	{
		const Program* program = nullptr;
		std::vector<Word> block;
		std::uint32_t groups = 0;
		bool barrier = false;
	};

	/** @brief A pass's dispatches as data. The words of their blocks are resolved to heap indices when the pass records. */
	struct Plan
	{
		std::shared_ptr<const Programs> programs;  // keeps the dispatches' programs
		std::shared_ptr<const org::LatchBlock> latch;
		std::vector<Use> uses;
		std::vector<Dispatch> dispatches;
		bool shared = false;  // each block starts with the shared constants' four words
	};

	struct GatedBindings
	{
		SharedConstants::Bindings shared;
		std::vector<org::DeclaredViewToken> views;
	};

	struct GatedFrame
	{
		std::shared_ptr<const Plan> plan;
	};

	class GatedComputePass final : public org::TypedRenderGraphPass<GatedComputePass, GatedFrame, GatedBindings>
	{
	public:
		explicit GatedComputePass(std::shared_ptr<const Plan> a_plan) :
			plan(std::move(a_plan))
		{
			for (const auto& dispatch : plan->dispatches) {
				std::uint32_t words = plan->shared ? ShaderBindings::Words<SharedConstants::Handles>() : 0;
				for (const auto& word : dispatch.block)
					words += word.kind == Word::Kind::Latch ? 2 : 1;
				if (const auto program = dispatch.program->Get(); words != program->constantWords)
					RenderGraph::Fatal(DynamicCubemapsPasses::kName, fmt::format("a dispatch pushes {} words, its program takes {}", words, program->constantWords));
			}
		}

		GatedBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			GatedBindings bindings;
			if (plan->shared)
				bindings.shared = SharedConstants::Declare(a_builder);
			for (const auto& use : plan->uses) {
				std::vector<org::SrvView> reads;
				std::vector<org::UavView> writes;
				for (const auto& view : use.views) {
					reads.push_back({ view.variant, view.mip, 0 });
					writes.push_back({ view.variant, view.mip, 0 });
				}
				const auto declared = use.write ? a_builder.UnorderedAccess(use.resource, std::span<const org::UavView>(writes)) :
				                                  a_builder.ShaderResource(use.resource, std::span<const org::SrvView>(reads));
				bindings.views.insert(bindings.views.end(), declared.views.begin(), declared.views.end());
			}
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, plan.get()); }

		GatedFrame Prepare(const GatedBindings&, const org::PassPrepareContext&) const { return { plan }; }

		static void Record(const GatedBindings& a_bindings, const GatedFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& current = *a_frame.plan;
			const auto shared = current.shared ? SharedConstants::Index(a_recording, a_bindings.shared) : SharedConstants::Handles{};
			std::array<std::uint32_t, ShaderBindings::kMaxPushWords> words{};
			for (const auto& dispatch : current.dispatches) {
				std::uint32_t count = 0;
				const auto push = [&](std::uint32_t a_word) {
					words[count++] = a_word;
				};
				if (current.shared) {
					push(shared.frameBuffer);
					push(shared.sharedData);
					push(shared.featureData);
					push(shared.permutation);
				}
				for (const auto& word : dispatch.block) {
					switch (word.kind) {
					case Word::Kind::Literal:
						push(word.value);
						break;
					case Word::Kind::View:
						push(a_recording.Index(a_bindings.views[word.value]));
						break;
					case Word::Kind::Latch:
						{
							const auto latch = ShaderBindings::LatchOf(*current.latch, a_recording.Run(), word.value);
							push(latch.handle);
							push(latch.offset);
							break;
						}
					}
				}
				if (dispatch.barrier)
					a_recording.UavBarrier();
				dispatch.program->Get()->DispatchIndirect(a_recording, std::span<const std::uint32_t>(words.data(), count), *current.latch, dispatch.groups);
			}
		}

	private:
		std::shared_ptr<const Plan> plan;
	};

	/** @brief Copies each source's first mip, every face, into the target's mip of the source's index. */
	struct CopyPlan
	{
		std::vector<std::shared_ptr<org::Resource>> sources;
		std::shared_ptr<org::Resource> target;
	};

	struct CopyBindings
	{
		std::vector<org::ResourceBindingToken> sources;
		org::ResourceBindingToken target;
	};

	// A commit opens a copy's entry while it has a new source to take.
	constexpr std::uint32_t kFilteredMipZeroEntry = 0;
	constexpr std::uint32_t kBC6HEntry = 1;  // + the cubemap
	constexpr std::uint32_t kCopyEntries = 3;

	// Set by a commit when a pass writes the copy's source, cleared when the copy records.
	using CopyDirty = std::array<std::atomic<bool>, kCopyEntries>;

	struct CopyFrame
	{
		std::shared_ptr<const CopyPlan> plan;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		std::uint32_t entry = 0;
		std::shared_ptr<CopyDirty> dirty;
	};

	/** @brief Copies in the runs after its source changed. */
	class CopyPass final : public org::TypedRenderGraphPass<CopyPass, CopyFrame, CopyBindings>
	{
	public:
		explicit CopyPass(CopyFrame a_frame) :
			frame(std::move(a_frame)) {}

		CopyBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			CopyBindings bindings;
			for (const auto& source : frame.plan->sources)
				bindings.sources.push_back(a_builder.CopySource(source));
			bindings.target = a_builder.CopyDestination(frame.plan->target);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { FrameAnchors::RevisionOf(a_out, frame.plan.get()); }

		CopyFrame Prepare(const CopyBindings&, const org::PassPrepareContext&) const { return frame; }

		// A kept late batch keeps its list while SkipsAtExecution's answer holds.
		static constexpr bool kRecordKeyedBySkip = true;
		// A late recording worker may record it: Record reads only its run, bindings and frame data.
		static constexpr bool kRecordOnWorker = true;

		static bool SkipsAtExecution(const CopyBindings&, const CopyFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.gate->IsOpen(a_recording.Run(), a_frame.entry);
		}

		static void Record(const CopyBindings& a_bindings, const CopyFrame& a_frame, org::PassRecordContext& a_recording)
		{
			// The whole source subresource. For the encoder that is its texels, which are the BC6H blocks.
			for (std::uint32_t mip = 0; mip < a_bindings.sources.size(); ++mip)
				for (std::uint32_t face = 0; face < kFaces; ++face)
					a_recording.Commands().CopyTextureRegion(
						{ .texture = a_recording.Resolve(a_bindings.target).GetHandle(), .mip = mip, .arraySlice = face },
						{ .texture = a_recording.Resolve(a_bindings.sources[mip]).GetHandle(), .mip = 0, .arraySlice = face });
			(*a_frame.dirty)[a_frame.entry].store(false, std::memory_order_release);
		}

	private:
		CopyFrame frame;
	};

	/** @brief The client's key. */
	struct Imports
	{
		FrameAnchors::Texture depth, main, reflections, defaultCubemap;

		bool operator==(const Imports&) const = default;
		explicit operator bool() const { return depth && main && reflections && defaultCubemap; }
	};

	/** @brief a_main is the capture's colour source. */
	Imports Import(std::uint32_t a_main, const FrameAnchors::Texture& a_default)
	{
		Imports imports;
		imports.depth = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY));
		imports.main = FrameAnchors::EngineTexture(FrameAnchors::Colour(a_main));
		imports.reflections = FrameAnchors::EngineTexture(FrameAnchors::Cubemap(RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS));
		imports.defaultCubemap = a_default;
		return imports;
	}

	D3D11_TEXTURE2D_DESC TextureDesc(UINT a_size, UINT a_mips, DXGI_FORMAT a_format, UINT a_bindFlags, bool a_cube)
	{
		return CD3D11_TEXTURE2D_DESC(a_format, a_size, a_size, kFaces, a_mips, a_bindFlags, D3D11_USAGE_DEFAULT, 0, 1, 0, a_cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0u);
	}
}

struct DynamicCubemapsPasses::Impl
{
	std::shared_ptr<const Programs> programs;
	org::OwnedDescriptorBinding sampler;
	std::shared_ptr<org::LatchBlock> latch;
	std::shared_ptr<RenderGraph::RunGate> copyGate;  // opened while their source is new
	std::shared_ptr<CopyDirty> copyDirty = std::make_shared<CopyDirty>();
	// The capture's colour source, as the last update found it: Deferred's forward target.
	RenderGraph::Frame::Observed<std::uint32_t> captureMain{ "DynamicCubemaps.CaptureMain" };
	RenderGraph::Frame::DeclaredClient client;

	// Graph-only and read in later frames. The filtered one is a plain array, read through array views.
	std::array<std::unique_ptr<GraphResources::Texture2D>, 2> capture, raw, position;
	std::unique_ptr<GraphResources::StructuredBuffer> lightingState;
	std::unique_ptr<GraphResources::Texture2D> inferred, filtered;
	// What the inference takes where neither the capture nor the engine's cubemap has anything. Loaded from its file at setup.
	std::unique_ptr<GraphResources::Texture2D> defaultCubemap;
	// The encoder's output, copied to the BC6H textures, which can't have a UAV.
	std::array<std::array<std::unique_ptr<GraphResources::Texture2D>, kMips>, 2> scratch;
	// Uploaded as zeros, so they are black until the first publish.
	std::array<std::unique_ptr<GraphResources::Texture2D>, 2> env, bc6h;

	// The last commit's step, until its stage is submitted.
	std::optional<DynamicCubemaps::UpdateStep> committed;

	void MakeClient(const Imports& a_imports, FrameAnchors::ClientDesc& a_client);

	void Register(org::RenderGraph& a_graph) const
	{
		for (const auto* textures : { &capture, &raw, &position, &env, &bc6h })
			for (const auto& texture : *textures)
				texture->Register(a_graph);
		for (const auto& mips : scratch)
			for (const auto& texture : mips)
				texture->Register(a_graph);
		lightingState->Register(a_graph);
		inferred->Register(a_graph);
		filtered->Register(a_graph);
	}

	std::shared_ptr<Plan> NewPlan(bool a_shared) const
	{
		return std::make_shared<Plan>(Plan{ .programs = programs, .latch = latch, .shared = a_shared });
	}

	std::shared_ptr<const Plan> CapturePlan(const Imports& a_imports) const
	{
		auto plan = NewPlan(true);
		for (std::uint32_t i = 0; i < 2; ++i) {
			plan->uses.push_back({ capture[i]->Graph(), true, { { kUavArray, 0 } } });
			plan->uses.push_back({ raw[i]->Graph(), true, { { kUavArray, 0 } } });
			plan->uses.push_back({ position[i]->Graph(), true, { { kUavArray, 0 } } });
		}
		plan->uses.push_back({ lightingState->Graph(), true });
		plan->uses.push_back({ a_imports.depth, false });
		plan->uses.push_back({ a_imports.main, false });
		const auto block = [&](std::uint32_t a_cubemap) {
			return std::vector<Word>{ View(a_cubemap * 3), View(a_cubemap * 3 + 1), View(a_cubemap * 3 + 2), View(6), View(7), View(8),
				LatchAt(offsetof(FrameLatch, capture)) };
		};
		// Detection writes the lighting state the capture reads, and the capture writes what the next detection reads.
		plan->dispatches.push_back({ &programs->detect, block(0), GroupsOffset(offsetof(FrameLatch, detect), 0), false });
		plan->dispatches.push_back({ &programs->update[kBase], block(0), GroupsOffset(offsetof(FrameLatch, update), kBase), true });
		plan->dispatches.push_back({ &programs->detect, block(1), GroupsOffset(offsetof(FrameLatch, detect), 1), true });
		plan->dispatches.push_back({ &programs->update[kReflections], block(1), GroupsOffset(offsetof(FrameLatch, update), kReflections), true });
		plan->dispatches.push_back({ &programs->update[kFake], block(1), GroupsOffset(offsetof(FrameLatch, update), kFake), true });
		return plan;
	}

	std::shared_ptr<const Plan> InferPlan(const Imports& a_imports) const
	{
		auto plan = NewPlan(true);
		// Cube views of every mip.
		plan->uses.push_back({ capture[0]->Graph(), false });
		plan->uses.push_back({ capture[1]->Graph(), false });
		plan->uses.push_back({ a_imports.reflections, false });
		plan->uses.push_back({ a_imports.defaultCubemap, false });
		plan->uses.push_back({ inferred->Graph(), true, { { kUavArray, 0 } } });
		for (std::uint32_t variant = 0; variant < kVariants; ++variant) {
			const std::vector<Word> block{ View(variant == kBase ? 0u : 1u), View(2), View(3), View(4), Literal(sampler.Index()) };
			plan->dispatches.push_back({ &programs->infer[variant], block, GroupsOffset(offsetof(FrameLatch, infer), variant), variant != kBase });
		}
		return plan;
	}

	/** @brief Mips 1 to 8. */
	std::shared_ptr<const Plan> IrradiancePlan() const
	{
		auto plan = NewPlan(true);
		plan->uses.push_back({ inferred->Graph(), false });
		Use output{ filtered->Graph(), true, {} };
		for (std::uint32_t mip = 1; mip < kMips; ++mip)
			output.views.push_back({ kUavArray, mip });
		plan->uses.push_back(std::move(output));
		for (std::uint32_t mip = 1; mip < kMips; ++mip) {
			const float roughness = static_cast<float>(mip) / static_cast<float>(kMips - 1);
			const std::vector<Word> block{ View(0), View(mip), Literal(sampler.Index()), Literal(0), Literal(std::bit_cast<std::uint32_t>(roughness)) };
			plan->dispatches.push_back({ &programs->irradiance, block, GroupsOffset(offsetof(FrameLatch, irradiance), mip - 1), false });
		}
		return plan;
	}

	std::shared_ptr<const Plan> EncodePlan() const
	{
		auto plan = NewPlan(false);
		// Load takes the mip.
		plan->uses.push_back({ filtered->Graph(), false, { { kSrvArray, 0 } } });
		for (std::uint32_t i = 0; i < 2; ++i)
			for (const auto& texture : scratch[i])
				plan->uses.push_back({ texture->Graph(), true, { { kUavArray, 0 } } });
		for (std::uint32_t i = 0; i < 2; ++i)
			for (std::uint32_t mip = 0; mip < kMips; ++mip) {
				const Word blocks = Literal(BlocksOf(mip));
				const std::vector<Word> block{ View(0), View(1 + i * kMips + mip), Literal(0), Literal(0), blocks, blocks, Literal(mip), Literal(0) };
				plan->dispatches.push_back({ &programs->encode, block, GroupsOffset(offsetof(FrameLatch, encode), i * kMips + mip), false });
			}
		return plan;
	}

	/** @brief Copies every mip of the filtered cubemap to the published one. */
	std::shared_ptr<const Plan> PublishPlan() const
	{
		auto plan = NewPlan(false);
		Use source{ filtered->Graph(), false, {} };
		for (std::uint32_t mip = 0; mip < kMips; ++mip)
			source.views.push_back({ kSrvArray, mip });
		plan->uses.push_back(std::move(source));
		for (std::uint32_t i = 0; i < 2; ++i) {
			Use target{ env[i]->Graph(), true, {} };
			for (std::uint32_t mip = 0; mip < kMips; ++mip)
				target.views.push_back({ kUavArray, mip });
			plan->uses.push_back(std::move(target));
		}
		for (std::uint32_t i = 0; i < 2; ++i)
			for (std::uint32_t mip = 0; mip < kMips; ++mip)
				plan->dispatches.push_back({ &programs->publish, { View(mip), View(kMips + i * kMips + mip) },
					GroupsOffset(offsetof(FrameLatch, publish), i * kMips + mip), false });
		return plan;
	}

	std::shared_ptr<const CopyPlan> BC6HPlan(std::uint32_t a_cubemap) const
	{
		auto plan = std::make_shared<CopyPlan>();
		for (const auto& texture : scratch[a_cubemap])
			plan->sources.push_back(texture->Graph());
		plan->target = bc6h[a_cubemap]->Graph();
		return plan;
	}

	/** @brief Writes the state machine's next step. The executed callback advances past it, so a stage that is dropped leaves the step due. */
	void Commit()
	{
		auto& feature = globals::features::dynamicCubemaps;
		FrameLatch data{};
		feature.BeginUpdate();
		auto step = feature.NextUpdateStep();
		const std::uint32_t cubemap = step.reflections ? 1 : 0;
		// 8x8 texels a group, on every face.
		const auto groupsFor = [](std::uint32_t a_size) {
			const auto groups = Util::DivideRoundUp(a_size, 8u);
			return Groups{ groups, groups, kFaces, 0 };
		};
		if (step.capture) {
			(*copyDirty)[kFilteredMipZeroEntry].store(true, std::memory_order_release);
			const Variant variant = !step.reflections ? kBase : (feature.fakeReflections ? kFake : kReflections);
			data.capture = feature.CaptureConstants(step);
			data.detect[cubemap] = { 1, 1, 1, 0 };
			data.update[variant] = data.infer[variant] = groupsFor(kSize);
			const auto mips = org::services::PlanGenerateMipsGroups(kSize, kSize, kMips, kFaces);
			std::ranges::copy(mips, std::begin(data.captureMips[cubemap]));
			std::ranges::copy(mips, std::begin(data.inferredMips));
		}
		for (std::uint32_t mip = step.irradianceStart; mip < step.irradianceEnd; ++mip)
			data.irradiance[mip - 1] = groupsFor(kSize >> mip);
		if (step.publish) {
			for (std::uint32_t mip = 0; mip < kMips; ++mip) {
				data.encode[cubemap][mip] = groupsFor(BlocksOf(mip));
				data.publish[cubemap][mip] = groupsFor(kSize >> mip);
			}
			(*copyDirty)[kBC6HEntry + cubemap].store(true, std::memory_order_release);
		}
		committed = step;
		latch->WriteValue(RenderGraph::RunGate::Current(), 0, data);
		for (std::uint32_t entry = 0; entry < kCopyEntries; ++entry)
			if ((*copyDirty)[entry].load(std::memory_order_acquire))
				copyGate->OpenDispatch(entry, 1);
	}
};

DynamicCubemapsPasses::DynamicCubemapsPasses() = default;
DynamicCubemapsPasses::~DynamicCubemapsPasses() = default;

void DynamicCubemapsPasses::Setup()
try {
	if (!BeginSetup())
		return;
	auto state = std::make_unique<Impl>();
	auto& cubemap = CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	if (!cubemap.texture)
		Fatal("the engine has no reflections cubemap");
	D3D11_TEXTURE2D_DESC engine{};
	REX::W32::AsReal(cubemap.texture)->GetDesc(&engine);
	if (engine.Width != engine.Height || engine.Width != kSize)
		Fatal(fmt::format("the engine's reflections cubemap is {}x{}, not the {} mips the passes are made for", engine.Width, engine.Height, kMips));

	state->programs = QueuePrograms();
	state->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearWrap);

	constexpr UINT kReadWrite = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	const GraphResources::Options history{ .lifetime = GraphResources::Lifetime::History };
	const GraphResources::Options published{ .lifetime = GraphResources::Lifetime::Persistent };
	const auto make = [](std::string a_name, const D3D11_TEXTURE2D_DESC& a_desc, const GraphResources::Options& a_options) {
		return std::make_unique<GraphResources::Texture2D>(a_desc, std::move(a_name), a_options);
	};
	const auto cube = TextureDesc(kSize, kMips, DXGI_FORMAT_R11G11B10_FLOAT, kReadWrite, true);
	for (std::uint32_t i = 0; i < 2; ++i) {
		const std::string suffix = i ? "Reflections" : "";
		state->capture[i] = make("DynamicCubemaps::EnvCapture" + suffix, TextureDesc(kSize, kMips, DXGI_FORMAT_R16G16B16A16_FLOAT, kReadWrite, true), history);
		// Only mip 0, since nothing reads the others.
		const auto single = TextureDesc(kSize, 1, DXGI_FORMAT_R16G16B16A16_FLOAT, kReadWrite, false);
		state->raw[i] = make("DynamicCubemaps::EnvCaptureRaw" + suffix, single, history);
		state->position[i] = make("DynamicCubemaps::EnvCapturePosition" + suffix, single, history);
		state->env[i] = make(std::string(i ? kEnvReflectionsId : kEnvId), cube, published);
		state->bc6h[i] = make(std::string(i ? kEnvReflectionsBC6HId : kEnvBC6HId),
			TextureDesc(kSize, kMips, DXGI_FORMAT_BC6H_UF16, D3D11_BIND_SHADER_RESOURCE, true), published);
		// One uint4 per block.
		for (std::uint32_t mip = 0; mip < kMips; ++mip)
			state->scratch[i][mip] = make(fmt::format("DynamicCubemaps::BC6HScratch{} mip{}", suffix, mip),
				TextureDesc(BlocksOf(mip), 1, DXGI_FORMAT_R32G32B32A32_UINT, kReadWrite, false), history);
		state->env[i]->UploadZeros();
		state->bc6h[i]->UploadZeros();
	}
	state->inferred = make("DynamicCubemaps::EnvInferred", cube, history);
	state->filtered = make("DynamicCubemaps::EnvFiltered", TextureDesc(kSize, kMips, DXGI_FORMAT_R11G11B10_FLOAT, kReadWrite, false), history);
	// Needs no first clear, since each cubemap's first capture resets and writes every field the shaders read.
	CD3D11_BUFFER_DESC stateDesc(sizeof(DynamicCubemaps::CaptureLightingState), kReadWrite, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(DynamicCubemaps::CaptureLightingState));
	state->lightingState = std::make_unique<GraphResources::StructuredBuffer>(stateDesc, 1, "DynamicCubemaps::CaptureLightingState", history);
	state->latch = RenderGraph::MakeLatch("cs.dyncubemaps.latch", static_cast<std::uint32_t>(sizeof(FrameLatch)));
	state->defaultCubemap = RenderGraph::PublishFileTexture("Data\\Shaders\\DynamicCubemaps\\defaultcubemap.dds", kDefaultCubemapId);
	state->copyGate = RenderGraph::RunGate::Create("cs.dyncubemaps.copies", kCopyEntries);
	impl = std::move(state);
	auto* made = impl.get();
	impl->client = RenderGraph::Frame::DeclareClient<Imports>(
		kClientId, RenderGraph::Frame::DependsOn(RenderGraph::Frame::Vars::ReflectionCubemap(), impl->captureMain.Var()),
		[made](const RenderGraph::Frame::Inputs& a_in) -> std::optional<Imports> {
			// Zero until EngineTargets raised it. The engine makes its targets once a session, so another size is an error.
			if (const auto size = a_in.Get(RenderGraph::Frame::Vars::ReflectionCubemap()).size; size && size != kSize)
				Fatal(fmt::format("the engine's reflection cubemap is now {0}x{0}; the passes are made for {1}x{1}", size, kSize));
			const auto* seen = made->captureMain.Get(a_in);
			const auto main = seen ? *seen : static_cast<std::uint32_t>(RE::RENDER_TARGETS::kMAIN);
			auto imports = Import(main, RenderGraph::AnchorPasses::TextureOf(*made->defaultCubemap));
			if (!imports)
				Fatal(fmt::format("its inputs cannot be imported (depth {}, main target {} {}, reflections {}, default cubemap {})", static_cast<bool>(imports.depth), main,
					static_cast<bool>(imports.main), static_cast<bool>(imports.reflections), static_cast<bool>(imports.defaultCubemap)));
			return imports;
		},
		[made](const Imports& a_imports, FrameAnchors::ClientDesc& a_client) {
			made->MakeClient(a_imports, a_client);
			return true;
		});
	for (std::uint32_t i = 0; i < 2; ++i) {
		PublishedResources::Publish(*impl->env[i]);
		PublishedResources::Publish(*impl->bc6h[i]);
	}
	logger::info("[ORG] Dynamic Cubemaps: the cubemaps update on the render graph at DeferredPasses ({0}x{0}, {1} mips); the client follows the frame revisions",
		kSize, kMips);
} catch (const std::exception& e) {
	Fatal(fmt::format("setup threw: {}", e.what()));
}

void DynamicCubemapsPasses::Impl::MakeClient(const Imports& a_imports, FrameAnchors::ClientDesc& a_client)
{
	using Kind = FrameAnchors::PassKind;
	using Pass = std::shared_ptr<org::RenderPass>;
	RenderGraph::AnchorPasses::Builder builder(FrameAnchors::Anchor::DeferredPasses, kClientId, kOrder);
	const auto gated = [&builder](std::string_view a_name, auto a_plan) {
		builder.Add(a_name, Kind::Compute, [a_plan]() -> Pass { return std::make_shared<GatedComputePass>(a_plan()); });
	};
	const auto mips = [&builder, this](std::string_view a_name, const GraphResources::Texture2D& a_texture, std::uint32_t a_offset) {
		builder.Add(a_name, Kind::Compute, [this, texture = a_texture.Graph(), a_offset]() -> Pass {
			return org::services::MakeGenerateMipsPass({ programs->mips.Get(), true }, texture, { latch, a_offset });
		});
	};
	const auto copy = [&builder, this](std::string_view a_name, std::uint32_t a_entry, auto a_plan) {
		builder.Add(a_name, Kind::Copy, [this, a_entry, a_plan]() -> Pass { return std::make_shared<CopyPass>(CopyFrame{ a_plan(), copyGate, a_entry, copyDirty }); }, true);
	};
	gated("capture", [this, a_imports] { return CapturePlan(a_imports); });
	mips("capture-mips", *capture[0], offsetof(FrameLatch, captureMips));
	mips("capture-mips-reflections", *capture[1], GroupsOffset(offsetof(FrameLatch, captureMips), kMips - 1));
	gated("infer", [this, a_imports] { return InferPlan(a_imports); });
	copy("filtered-mip0", kFilteredMipZeroEntry, [this] { return std::make_shared<const CopyPlan>(CopyPlan{ { inferred->Graph() }, filtered->Graph() }); });
	mips("inferred-mips", *inferred, offsetof(FrameLatch, inferredMips));
	gated("irradiance", [this] { return IrradiancePlan(); });
	gated("encode", [this] { return EncodePlan(); });
	copy("bc6h", kBC6HEntry, [this] { return BC6HPlan(0); });
	copy("bc6h-reflections", kBC6HEntry + 1, [this] { return BC6HPlan(1); });
	gated("publish", [this] { return PublishPlan(); });
	a_client.id = kClientId;
	a_client.passes = builder.TakeOrFatal(kName);
	a_client.sharedConstants = true;
	a_client.gates = { copyGate };
	a_client.registerResources = [this](org::RenderGraph& a_graph) { Register(a_graph); };
	a_client.commit = [this](const FrameAnchors::Point&) { Commit(); };
	a_client.executed = [this](const FrameAnchors::Point&) {
		if (const auto done = std::exchange(committed, std::nullopt))
			globals::features::dynamicCubemaps.StepDone(*done);
	};
	logger::info("[ORG] Dynamic Cubemaps: a client for the next revision ({0}x{0}, main target {1})", kSize, a_imports.main.Id());
}

void DynamicCubemapsPasses::AfterUpdate()
{
	if (impl)
		impl->captureMain.Observe(static_cast<std::uint32_t>(globals::deferred->forwardRenderTargets[0]));
}

void DynamicCubemapsPasses::ClearShaderCache()
{
	if (impl)
		impl->committed.reset();
}
