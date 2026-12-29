#pragma once

#include "Deferred.h"
#include "RenderGraph/Port.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <string_view>

struct PhysicalSky;

/**
* @brief Physical Sky on the render graph.
*
* Three clients, declared at setup (Frame/Declare.h), so they switch in with frame revisions:
* - cs.physical-sky.luts at EarlyPrepass: the disk phase, transmittance, multiscatter, sky-view and aerial perspective LUTs.
*   It has no dependencies and is registered from the first revision on.
* - cs.physical-sky at Prepass: the aerial perspective shadow (ShadowAccum) and the sky tail (LutGen SKY_TAIL). Declared on
*   the feature's toggle; its key adds the inputs the last Prepass found.
* - cs.physical-sky.composite at DeferredComposite, after cs.deferred: the aerial perspective and cloud composite on kMAIN,
*   which the graph's deferred composite leaves out (ApplyAerialPerspectiveCS.hlsl). Declared on the toggle and the clouds.
* The LUTs (no dependencies) and the AP shadow (on the render size) are declared graph textures, published, so DCLF and other
* graph passes read them after the writes.
* Run gates hold the dispatches: a frame with the feature off dispatches nothing, and the disk phase LUT only on a change.
* Any setup failure is fatal. Render thread throughout.
*/
class PhysicalSkyPasses : public RenderGraph::Port<PhysicalSkyPasses>
{
public:
	static constexpr std::string_view kName = "Physical Sky";

	/** @brief The published ids. */
	static constexpr std::string_view kDiskPhaseLutId = "PhysicalSky::DiskPhaseLut";
	static constexpr std::string_view kDirLightTransmittanceId = "PhysicalSky::DirLightTr";
	static constexpr std::string_view kTransmittanceLutId = "PhysicalSky::TransmittanceLut";
	static constexpr std::string_view kMultiscatterLutId = "PhysicalSky::MultiscatterLut";
	static constexpr std::string_view kSkyViewLutId = "PhysicalSky::SkyViewLut";
	static constexpr std::string_view kApLutId = "PhysicalSky::ApLut";
	static constexpr std::string_view kApShadowId = "PhysicalSky::ApShadow";
	static constexpr std::string_view kSkyTailId = "PhysicalSky::SkyTail";

	/** @brief The LUTs, in LutGen's LUTGEN order, then the disk phase LUT and the sun's transmittance at the camera (one texel, written with the sky view). */
	enum class Lut : std::uint32_t
	{
		Transmittance,
		Multiscatter,
		SkyView,
		AerialPerspective,
		DiskPhase,
		DirLightTransmittance,
		Count
	};

	/** @brief The AP shadow's latch: ShadowAccum's, and a region of the clouds' own (PhysicalSky/ApShadow.hlsli). */
	struct ShadowLatch
	{
		Deferred::DirectionalShadowLightData light{};
		std::uint32_t lightCount = 0;
		std::uint32_t clear = 0;
		std::uint32_t pad[2]{};
	};
	static_assert(sizeof(ShadowLatch) == 368 && offsetof(ShadowLatch, lightCount) == 352, "PhysicalSky/ApShadow.hlsli's latch layout");

	/** @brief At SetupResources, before Setup. Declares and publishes every texture. The AP shadow is as large as a_main, the main target. */
	static void MakeTextures(const D3D11_TEXTURE2D_DESC& a_main);

	/** @brief At SetupResources, after MakeTextures. A failure is fatal. */
	void Setup();

	/**
	* @brief At the feature's first hook of each frame (ReflectionsPrepass, EarlyPrepass or Prepass), after the frame's Begin.
	* An adoption that switched the sky or its clouds off since Reset clears the flags the shaders read. Once a frame.
	*/
	void BeginFrame(PhysicalSky& a_feature);

	/** @brief The samplers of the LUT passes, all linear, in this order. */
	enum class Sampler : std::uint32_t
	{
		Transmittance,  // clamps
		SkyView,        // wraps around the horizon, clamps in height
		Noise,          // wraps
	};
	static constexpr std::uint32_t kNoSampler = ~0u;

	/**
	* @brief Render thread. A sampler's heap index for graph draws, or kNoSampler while inactive.
	* a_owner, when given, gets what keeps the descriptor alive, for a run that latches the index.
	*/
	std::uint32_t SamplerIndex(Sampler a_sampler, std::shared_ptr<const void>* a_owner = nullptr) const;

	/**
	* @brief At the feature's EarlyPrepass with the feature on. Queues the four LUTs, and the disk phase LUT when its constants changed.
	* A run of the client takes them.
	*/
	void GenerateLuts(PhysicalSky& a_feature);

	/**
	* @brief At the feature's Prepass. Stages the AP shadow for the Prepass anchor, and notes what it
	* reads: a change registers the client again with the next revision.
	*/
	void AccumShadow(const PhysicalSky& a_feature);

	/**
	* @brief At the feature's Prepass with the feature on. Stages the AP composite, which runs right after the graph's deferred
	* composite. Notes what it reads, as AccumShadow does.
	*/
	void StageComposite(const PhysicalSky& a_feature);

	/** @brief At the feature's Prepass, when ViewAtmosphere's composite asks for the sky tail. */
	void GenerateSkyTail(const PhysicalSky& a_feature);
	~PhysicalSkyPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<PhysicalSkyPasses>;
	PhysicalSkyPasses();

	std::shared_ptr<Impl> impl;
};
