#pragma once

// Shared by VolumetricCloudsPasses.cpp and VolumetricCloudsPassesBuild.cpp only.

#include "Features/PhysicalSky/VolumetricCloudsPasses.h"

#include "Features/PhysicalSky/CloudInputs.h"
#include "Features/PhysicalSky/CloudMaps.h"
#include "RenderGraph/FrameClock.h"

#include "Buffer.h"
#include "Deferred.h"
#include "EnginePorts/Targets/TargetRef.h"
#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/PhysicalSky/PhysicalSkyPasses.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RasterProgram.h"
#include "RenderGraph/RunGate.h"
#include <Render/RunReadback.h>
#include <Render/Runtime/NullViews.h>

// The handle table's names, in the shader's order.
#include "../../../features/Physical Sky/Shaders/PhysicalSky/CloudTableList.hlsli"

#include <Render/LatchBlock.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace VolumetricCloudsPassesDetail
{
	inline constexpr const char* kCloudsClientId = "cs.physical-sky.clouds";

	namespace PhysSkyCloudSlot
	{
		enum Value : std::uint32_t
		{
#define PHYSSKY_CLOUD_SLOT(N) N,
			PHYSSKY_CLOUD_TABLE(PHYSSKY_CLOUD_SLOT)
#undef PHYSSKY_CLOUD_SLOT
			Count
		};
	}
	using Slot = PhysSkyCloudSlot::Value;

	// The latch of the cloud programs' per-frame values. Offsets are multiples of 16.
	inline constexpr std::uint32_t kMaxLatchStorms = 16;
	inline constexpr std::uint32_t kMaxLatchWeights = 64;
	// The voxel lighting array holds 32 slices per placement, so the largest texture array holds 64 placements.
	inline constexpr std::uint32_t kMaxLatchVoxels = D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION / 32u;
	inline constexpr std::uint32_t kCloudOffset = 0;
	inline constexpr std::uint32_t kStormRectOffset = kCloudOffset + sizeof(PhysicalSky::VolumetricCloudCB);
	inline constexpr std::uint32_t kVoxelRectOffset = kStormRectOffset + 16;
	// Never written: the zero rect of the passes that use none.
	inline constexpr std::uint32_t kZeroRectOffset = kVoxelRectOffset + 16;
	inline constexpr std::uint32_t kAmbientOffset = kZeroRectOffset + 16;
	inline constexpr std::uint32_t kVoxelUpdateOffset = kAmbientOffset + sizeof(PhysicalSky::CloudAmbientVolumeCB);
	inline constexpr std::uint32_t kStampOffset = kVoxelUpdateOffset + 16;
	inline constexpr std::uint32_t kShadowLightOffset = kStampOffset + sizeof(org::RunReadback::Stamp);
	inline constexpr std::uint32_t kBoundaryOffset = kShadowLightOffset + sizeof(PhysicalSkyPasses::ShadowLatch);
	inline constexpr std::uint32_t kSingleStormOffset = kBoundaryOffset + sizeof(PhysicalSky::CloudBoundaryCB);
	inline constexpr std::uint32_t kStormsOffset = kSingleStormOffset + sizeof(CloudStormData);
	inline constexpr std::uint32_t kWeightsOffset = kStormsOffset + kMaxLatchStorms * sizeof(CloudStormData);
	inline constexpr std::uint32_t kVoxelsOffset = kWeightsOffset + kMaxLatchWeights * sizeof(float4);
	inline constexpr std::uint32_t kSegmentsOffset = kVoxelsOffset + kMaxLatchVoxels * sizeof(VoxelCloudData);
	inline constexpr std::uint32_t kLatchBytes = kSegmentsOffset + SkyLightning::kMaxSegments * sizeof(SkyLightning::Segment);
	static_assert(sizeof(PhysicalSky::VolumetricCloudCB) == 1344 && sizeof(CloudStormData) == 1840 && sizeof(VoxelCloudData) == 96 &&
					  sizeof(SkyLightning::Segment) == 32 && sizeof(float4) == 16,
		"Volumetrics.cs.hlsl's latch strides");
	static_assert(kCloudOffset % org::ConstantViews::kAlignment == 0, "the cloud constants are read through a constant buffer view");
	// The storm and voxel rects are put as the shader's uint4 (left, top, right, bottom).
	static_assert(sizeof(Util::ScreenRect) == 16 && offsetof(Util::ScreenRect, bottom) == 12, "CloudDispatch's rect layout");
	static_assert(kStormRectOffset % 16 == 0 && kAmbientOffset % 16 == 0 && kShadowLightOffset % 16 == 0 && kBoundaryOffset % 16 == 0 &&
					  kSingleStormOffset % 16 == 0 && kStormsOffset % 16 == 0 && kWeightsOffset % 16 == 0 && kVoxelsOffset % 16 == 0 &&
					  kSegmentsOffset % 16 == 0,
		"latch regions start on 16-byte rows");

	// The Volumetrics.cs.hlsl programs (CloudProgramDescs).
	enum class CloudProgram : std::uint32_t
	{
		HeightBounds,
		HeightBoundsReduce,
		AmbientSH,
		AmbientReduce,
		AmbientLighting,
		AmbientDensity,
		AmbientBoundary,
		AmbientSweep,
		AmbientSweepFar,
		AmbientProject,
		AmbientLayout,
		AmbientView,
		MainView,
		UpperSunDepth,
		UpperView,
		UpperTiles,
		UpperViewTiles,
		StormTiles,
		MainWithoutStorm,
		MainWeather,
		MainVolcanic,
		MainSingleVolcanic,
		CubeVolcanic,
		ShadowVolcanic,
		AmbientDensityVolcanic,
		VoxelView,
		VoxelViewSingle,
		VoxelLighting,
		CubeVoxel,
		ShadowVoxel,
		AmbientDensityVoxel,
		Filter,
		FilterWide,
		FilterWideFast,
		Reproject,
		ReprojectFast,
		CubeReproject,
		ShadowVolume,
		ShadowWeather,
		ShadowColumns,
		ShadowWeatherNoLocal,
		ShadowColumnsNoLocal,
		ShadowResample,
		ShadowMean,
		ShadowMeanWeather,
		ShadowMeanVolcanic,
		ShadowMeanVoxel,
		Cube,
		LightningQuery,
		LightningComposite,
		LightningCubeComposite,
		CubeUpper,
		Count
	};
	inline constexpr auto kCloudProgramCount = static_cast<std::size_t>(CloudProgram::Count);

	// Programs that read the handle table as a constant buffer (CLOUD_CONSTANT_TABLE), which is faster for full-screen passes on
	// NVIDIA's D3D12 driver. CirrusDensity needs the raw table.
	constexpr bool ReadsConstantTable(CloudProgram a_program)
	{
		return a_program >= CloudProgram::Filter && a_program <= CloudProgram::ReprojectFast;
	}

	// The run gate's entries, one for each dispatch, draw, copy group or clear group a frame may take.
	enum CloudEntry : std::uint32_t
	{
		kNeutral,  // the neutral clears of a fresh start or of RequestNeutral
		kShadowVoxel,
		kShadowColumns,
		kShadowWeather,
		// Without the local weather code, while no local weather map is active.
		kShadowColumnsNoLocal,
		kShadowWeatherNoLocal,
		kShadowVolcanic,
		kShadowVolume,
		kShadowHistoryCopy,
		kShadowResample,
		kShadowMeanVoxel,
		kShadowMeanWeather,
		kShadowMeanVolcanic,
		kShadowMean,
		kVoxelLighting,
		kAmbientSH,
		kAmbientReduce,
		kAmbientLighting,
		kMiddleBounds,  // and the next kMiddleBoundsLevels - 1 entries, one per mip
		kUpperSunDepth = kMiddleBounds + PhysicalSky::kMiddleBoundsLevels,
		kHeightBounds,
		kHeightBoundsReduce,
		kAmbientReset,
		kAmbientBoundary,
		kAmbientDensityVoxel,
		kAmbientDensityVolcanic,
		kAmbientDensity,
		kAmbientSweep,
		kAmbientSweepFar,
		kAmbientProject,                                                                // one per cascade
		kAmbientSourceCopy = kAmbientProject + PhysicalSky::kCloudAmbientCascadeCount,  // one per cascade
		kAmbientLayoutIn = kAmbientSourceCopy + PhysicalSky::kCloudAmbientCascadeCount,
		kAmbientLayout,
		kAmbientLayoutOut,
		kAmbientView,
		kLightningQuery,
		kBoundary,
		kStormTiles,
		kMainWeather,
		kMainWeatherTiles,
		kMainWithoutStorm,
		kMainWithoutStormTiles,
		kMainStorm,
		kMainVolcanic,
		kMainSingleVolcanic,
		kVoxelView,
		kVoxelViewSingle,
		kVoxelCopy,
		kUpperTiles,
		kUpperViewTiles,
		kUpperView,
		kUpperCopy,
		// Two entries each, one per slot of the screen histories.
		kReproject,
		kReprojectFast = kReproject + 2,
		kFilter = kReprojectFast + 2,
		kFilterWide = kFilter + 2,
		kFilterWideFast = kFilterWide + 2,
		kFilterCopy = kFilterWideFast + 2,
		kMapMenuClear = kFilterCopy + 2,
		kLightningComposite = kMapMenuClear + 2,
		kCubeVoxel = kLightningComposite + 2,
		kCubeVolcanic,
		kCube,
		kCubeUpper,  // after whichever trace ran
		kCubeReproject,
		kLightningCube,
		kHistories,
		kEntryCount
	};

	constexpr bool FollowsHistory(std::uint32_t a_entry) { return a_entry >= kReproject && a_entry < kCubeVoxel; }

	// One trace texel per four render texels, rounded up. The half-resolution trace uses a part of it.
	constexpr std::uint32_t TraceExtent(std::uint32_t a_render) { return (a_render + 3u) / 4u; }

	struct CloudScreenTarget
	{
		RenderGraph::Frame::DeclaredTexture2D twin;
		bool lightning = false;  // exists around strikes only, so its versions say nothing about the clouds
	};

	// The cloud textures by name, kept for the session, as the feature's members point at them. Render thread.
	struct CloudTwins
	{
		std::map<std::string, RenderGraph::Frame::DeclaredTexture2D> textures2D;
		std::map<std::string, RenderGraph::Frame::DeclaredTexture3D> textures3D;
		std::map<std::string, CloudScreenTarget> screens;
		std::map<std::string, RenderGraph::Frame::DeclaredTexture2D> traces;  // sized by TraceExtent, and their tiles
		std::uint64_t generation = 0;                                         // counts new twins, which register the client again
	};

	CloudTwins& Twins();

	// What a registration is made from. A change registers the client again.
	struct CloudRegistrationKey
	{
		CloudInputs::Inputs inputs;
		FrameAnchors::Texture shadowMap;  // null when the frame has no directional shadow map
		std::string terrain;              // Terrain Shadows' published heights, or empty
		std::string cloudLayer;           // Cloud Shadows' cubemap of all clouds, or empty
		std::uint64_t twins = 0;
		CloudMapSets mapSets;  // the placements the maps are for (CloudPlacement)

		bool operator==(const CloudRegistrationKey&) const = default;
	};

	// What the last Stage found. The client's key resolves the shadow map from it.
	struct CloudSeen
	{
		CloudRegistrationKey key;  // shadowMap left empty
		bool shadowMap = false;    // the sun's cascades are drawn

		bool operator==(const CloudSeen&) const = default;

		CloudRegistrationKey Resolved() const
		{
			auto resolved = key;
			if (shadowMap)
				resolved.shadowMap = FrameAnchors::EngineTexture(FrameAnchors::Depth(RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM));
			return resolved;
		}
	};

	// What the raw shadow volume was marched from. A change means it is for another place or direction.
	struct ShadowVolumeKey
	{
		std::int64_t cellX = INT64_MIN;  // CloudShadowVolume::GridCenter's cell: the camera snapped to whole voxels
		std::int64_t cellY = INT64_MIN;
		std::uint32_t axis = UINT32_MAX;  // the march axis: the sun direction's dominant component in voxel units
		float bottom = 0.f;
		float top = 0.f;
		float range = 0.f;
		std::uint32_t entry = UINT32_MAX;  // names the march's program

		bool operator==(const ShadowVolumeKey&) const = default;
	};

	struct VoxelLightingMaps
	{
		FrameAnchors::Texture lighting;
		std::array<FrameAnchors::Texture, 8> modeling;
		std::array<FrameAnchors::Texture, 8> distance;

		bool operator==(const VoxelLightingMaps&) const = default;
	};

	// The screen extent is baked into the copies.
	struct CloudClientKey
	{
		CloudRegistrationKey observed;
		std::array<std::uint32_t, 2> screen{};

		bool operator==(const CloudClientKey&) const = default;
	};

	// The dimension each texture slot's ORG_HEADER_SRV line declares.
	constexpr org::runtime::NullViewKind NullKindOf(Slot a_slot)
	{
		using enum org::runtime::NullViewKind;
		if ((a_slot >= Slot::TexVoxelModeling0 && a_slot <= Slot::TexVoxelModeling7) || (a_slot >= Slot::TexVoxelDistance0 && a_slot <= Slot::TexVoxelDistance7))
			return Texture2DArray;
		switch (a_slot) {
		case Slot::TexDirectShadows:
		case Slot::TexLocalNdfHeight:
		case Slot::TexLocalNdfModeling:
		case Slot::TexLocalNdfMaximum:
		case Slot::TexStormHeight:
		case Slot::TexStormModeling:
		case Slot::TexVoxelLighting:
			return Texture2DArray;
		case Slot::TexShadowVolume:
		case Slot::TexShadowVolumeHistory:
		case Slot::TexAerialPerspective:
		case Slot::TexCloudShapeNoise:
		case Slot::NoiseVoxel:
		case Slot::TexCloudAmbientDensity:
		case Slot::TexCloudAmbientSweep:
		case Slot::TexCloudAmbientSource0:
		case Slot::TexCloudAmbientSource1:
		case Slot::TexCloudAmbientSource2:
		case Slot::TexCloudAmbientSource3:
		case Slot::TexCloudAmbientView0:
		case Slot::TexCloudAmbientView1:
		case Slot::TexCloudAmbientView2:
		case Slot::TexCloudAmbientView3:
			return Texture3D;
		case Slot::CloudShadowsTexture:
		case Slot::TexCloudGroundReflection:
		case Slot::TexLightningCubeTrace:
		case Slot::TexLightningCubeHistory:
		case Slot::LightningResolvedCubeMask:
		case Slot::TexCubeStormMotion:
		case Slot::TexCubeHistoryTr:
		case Slot::TexCubeHistoryLum:
		case Slot::TexCubeHistoryAux:
		case Slot::TexCubeTraceTr:
		case Slot::TexCubeTraceLum:
		case Slot::TexCubeTraceAux:
			return TextureCube;
		default:
			return Texture2D;
		}
	}

	// Heap indices by NullViewKind.
	using CloudNulls = std::array<std::uint32_t, static_cast<std::size_t>(org::runtime::NullViewKind::TextureCube) + 1>;

	// The handle table at one point of the passes. An unset slot holds the null descriptor of its dimension.
	class CloudTable
	{
	public:
		using Bind = RenderGraph::AnchorPasses::Bind;

		explicit CloudTable(const CloudNulls& a_nulls) :
			nulls(a_nulls)
		{
			for (std::uint32_t i = 0; i < Slot::Count; ++i)
				Reset(static_cast<Slot>(i));
		}

		// The null texture (nulls' first) becomes the null of the slot's dimension.
		void Set(Slot a_slot, Bind a_bind)
		{
			if (a_bind.kind == Bind::Kind::Handle && a_bind.value == nulls.front())
				Reset(a_slot);
			else
				entries[a_slot] = std::move(a_bind);
		}
		void Reset(Slot a_slot) { entries[a_slot] = NullOf(a_slot); }

		// The table for a dispatch that writes a_outputs. Slots that read a written resource are left out, as a pass cannot do both.
		std::vector<Bind> With(std::initializer_list<std::pair<Slot, Bind>> a_outputs) const
		{
			std::vector<Bind> table(entries.begin(), entries.end());
			for (const auto& [slot, bind] : a_outputs)
				table[slot] = bind;
			for (std::uint32_t i = 0; i < Slot::Count; ++i) {
				auto& bind = table[i];
				if (bind.kind != Bind::Kind::Srv)
					continue;
				const bool written = std::ranges::any_of(a_outputs, [&](const auto& a_output) {
					const auto& output = a_output.second;
					return (bind.resource && bind.resource == output.resource) || (bind.slot && bind.slot == output.slot);
				});
				if (written)
					bind = NullOf(static_cast<Slot>(i));
			}
			return table;
		}

	private:
		Bind NullOf(Slot a_slot) const { return Bind::Handle(nulls[static_cast<std::size_t>(NullKindOf(a_slot))]); }

		CloudNulls nulls;
		std::array<Bind, Slot::Count> entries;
	};
}

using namespace VolumetricCloudsPassesDetail;

struct VolumetricCloudsPasses::Impl
{
	std::array<RenderGraph::Programs::Fixed<ComputeProgram>, kCloudProgramCount> programs;
	RenderGraph::Programs::Fixed<ComputeProgram> middleBounds, middleBoundsReduce;
	RenderGraph::Programs::Fixed<RasterProgram> boundary;
	std::shared_ptr<RenderGraph::RunGate> gate;
	std::shared_ptr<org::LatchBlock> latch;
	org::OwnedDescriptorBinding tileable;
	std::shared_ptr<org::RunReadback> readback;
	std::unique_ptr<GraphResources::StructuredBuffer> candidates;
	std::unique_ptr<GraphResources::StructuredBuffer> reflectionLower;  // the cube trace's low layer, read by the upper pass

	// For what a pass does not have: they read zero.
	std::optional<CloudNulls> nulls;
	std::array<std::shared_ptr<const void>, std::tuple_size_v<CloudNulls>> nullOwners;
	std::uint32_t samplerTr = PhysicalSkyPasses::kNoSampler, samplerSv = PhysicalSkyPasses::kNoSampler;
	std::shared_ptr<const void> samplerTrOwner, samplerSvOwner;

	// Clouds are drawn while the adopted revision holds a registration.
	RenderGraph::Frame::DeclaredClientOf<const CloudClientKey> client;
	RenderGraph::Frame::Observed<CloudSeen> observed{ "PhysicalSky.Clouds" };

	// Staged by Stage, taken by the next commit.
	struct Pending
	{
		std::vector<std::byte> latch = std::vector<std::byte>(kLatchBytes);
		std::vector<std::pair<std::uint32_t, std::array<std::uint32_t, 3>>> dispatches;
		bool boundary = false;
		bool query = false;
		bool middleBounds = false, heightBounds = false;
		// Commit marches every other run, or when the key changed or the history restarted.
		std::optional<std::pair<std::uint32_t, std::array<std::uint32_t, 3>>> shadowMarch;
		ShadowVolumeKey shadowKey;
		float3 shadowIncrement{};  // the march's step in voxels
		bool shadowRebuild = false;
	};
	std::optional<Pending> pending;
	std::uint64_t pendingFrame = UINT64_MAX;  // the FrameClock frame that staged pending
	// The next commit clears the targets to neutral. New plain textures are zero, which is no neutral transmittance.
	bool neutral = true;
	bool neutralCommitted = false;  // committed, but not executed yet
	// The screen histories are two sets: a run writes the current slot and reads the other.
	std::uint32_t slot = 0;
	bool slotCommitted = false;     // committed, but not executed yet
	std::uint32_t writtenSlot = 0;  // by the last commit
	// The screen targets' versions the last commit read, in Twins().screens' order. Executed marks them written.
	std::vector<const void*> committedScreens;
	std::optional<std::uint32_t> queryStamp;  // of the last lightning query
	std::uint64_t middleCommits = 0;          // the middle weather map's commits when the bounds were last asked for
	std::uint64_t ndfCommits = 0;             // the same for the NDF maps and the noise LUTs
	RenderGraph::Frame::OneShot middleBoundsShot{ "the middle cloud bounds" };
	RenderGraph::Frame::OneShot heightBoundsShot{ "the cloud height bounds" };
	std::shared_ptr<const CloudClientKey> boundsRegistration;  // whose maps the bounds were last asked for
	VoxelLightingMaps voxelLightingMaps;                       // what the last PlanLighting saw bound
	ShadowVolumeKey shadowKey;                                 // what the raw shadow volume was last marched from
	float3 shadowIncrement{};                                  // and its step, from which the resample takes its sub-voxel offsets
	bool shadowMarchedLastRun = false;

	void Open(Pending& a_pending, std::uint32_t a_entry, std::uint32_t a_x, std::uint32_t a_y = 1, std::uint32_t a_z = 1)
	{
		a_pending.dispatches.push_back({ a_entry, { a_x, a_y, a_z } });
	}

	template <class T>
	static void Put(Pending& a_pending, std::uint32_t a_offset, const T& a_value)
	{
		std::memcpy(a_pending.latch.data() + a_offset, &a_value, sizeof(T));
	}

	bool Active() const { return pending.has_value() && pendingFrame == RenderGraph::FrameClock::BeginFrame(); }

	void Commit()
	{
		if (!Active()) {
			pending.reset();
			return;
		}
		auto& frame = *pending;
		const auto run = RenderGraph::RunGate::Current();
		const org::RunReadback::Stamp stamp{ .value = readback->Commit(run) };
		Put(frame, kStampOffset, stamp);
		latch->Write(run, 0, std::span<const std::byte>(frame.latch));
		if (neutral) {
			gate->OpenDispatch(kNeutral, 1);
			neutralCommitted = true;
		}
		// Half-rate march. The resample blends the kept raw volume in slowly, so reusing it for one run is invisible.
		if (frame.shadowMarch) {
			const float3 drift = frame.shadowIncrement - shadowIncrement;
			const float maxDrift = std::max({ std::abs(drift.x), std::abs(drift.y), std::abs(drift.z) }) * PhysicalSky::kShadowVolW;
			const bool march = neutral || frame.shadowRebuild || frame.shadowKey != shadowKey || maxDrift > PhysicalSky::kShadowVolumeMaxDriftVoxels ||
			                   !shadowMarchedLastRun;
			shadowMarchedLastRun = march;
			if (march) {
				const auto& [entry, groups] = *frame.shadowMarch;
				gate->OpenDispatch(entry, groups[0], groups[1], groups[2]);
				shadowKey = frame.shadowKey;
				shadowIncrement = frame.shadowIncrement;
			}
		}
		const auto& adopted = RenderGraph::Frame::Revision::Adopted();
		committedScreens.clear();
		for (const auto& [_, screen] : Twins().screens)
			committedScreens.push_back(adopted.Version(screen.twin));
		for (const auto& [entry, groups] : frame.dispatches)
			gate->OpenDispatch(entry + (FollowsHistory(entry) ? slot : 0u), groups[0], groups[1], groups[2]);
		writtenSlot = slot;
		slotCommitted = true;
		if (frame.boundary)
			gate->OpenDraw(kBoundary, PhysicalSky::kCloudBoundaryCells * PhysicalSky::kCloudBoundaryCells * 6u, 2);
		if (frame.query)
			queryStamp = stamp.value;
		if (frame.middleBounds)
			middleBoundsShot.Take();
		if (frame.heightBounds)
			heightBoundsShot.Take();
		pending.reset();
	}

	void Executed()
	{
		readback->Executed();
		if (std::exchange(neutralCommitted, false))
			neutral = false;
		if (std::exchange(slotCommitted, false))
			slot ^= 1u;
		std::size_t i = 0;
		for (const auto& [_, screen] : Twins().screens) {
			if (i < committedScreens.size() && committedScreens[i])
				RenderGraph::Frame::NoteWritten(screen.twin, committedScreens[i]);
			++i;
		}
		committedScreens.clear();
	}

	// False, logged, when a sampler is missing.
	bool MakeHandles()
	{
		if (!nulls) {
			CloudNulls made{};
			for (std::size_t i = 0; i < made.size(); ++i) {
				auto binding = DCLF::GpuTextures::Get().NullBinding(static_cast<org::runtime::NullViewKind>(i));
				if (!binding)
					Fatal("a null descriptor could not be made");
				made[i] = binding.index;
				nullOwners[i] = std::move(binding.owner);
			}
			nulls = made;
		}
		auto& sky = PhysicalSkyPasses::Get();
		samplerTr = sky.SamplerIndex(PhysicalSkyPasses::Sampler::Transmittance, &samplerTrOwner);
		samplerSv = sky.SamplerIndex(PhysicalSkyPasses::Sampler::SkyView, &samplerSvOwner);
		if (samplerTr == PhysicalSkyPasses::kNoSampler || samplerSv == PhysicalSkyPasses::kNoSampler) {
			logger::error("[ORG] Physical Sky clouds: the LUTs are not on the render graph (no samplers)");
			return false;
		}
		return true;
	}

	// False, logged, when it cannot be made (fatal).
	bool Make(const PhysicalSky& a_feature, const CloudClientKey& a_key, const std::shared_ptr<Impl>& a_self, FrameAnchors::ClientDesc& a_client);
};
