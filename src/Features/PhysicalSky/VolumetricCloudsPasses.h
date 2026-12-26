#pragma once

#include "Features/PhysicalSky.h"
#include "RenderGraph/Port.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>

namespace GraphResources
{
	class Texture2D;
	class Texture3D;
}

namespace CloudInputs
{
	struct Inputs;
}

/**
* @brief Physical Sky's volumetric clouds on the render graph.
*
* One client, cs.physical-sky.clouds, at the Prepass anchor before cs.physical-sky. It holds, in
* order: the shadow volume and its mean, then the main view and cubemap (ambient, bounds, the boundary raster, the
* trace, voxel and upper views, reprojection, filter, lightning and the cube). Every dispatch a frame may take is a gated
* step; the commit opens the ones the frame takes. The screen histories alternate between two slots. The shadow volume and the
* cube are fixed targets that a copy at the end of the frame refreshes, so every reader reads one resource under one id. The
* lightning query reads its candidates back through a RunReadback. The feature's members point at the cloud textures, which
* live as long as the game.
* The client is declared on the sky's and the clouds' toggles and the render size (Frame/Declare.h); its key adds the inputs
* the last Stage found. The full-resolution targets are declared at setup on the same variables and the clouds' memory demand,
* one texel while the clouds are off or idle, so their ids are published from the start (the existence rule). The client is
* registered only while they hold their memory.
* A setup failure is fatal. Render thread throughout.
*/
class VolumetricCloudsPasses : public RenderGraph::Port<VolumetricCloudsPasses>
{
public:
	static constexpr std::string_view kName = "Physical Sky clouds";

	/** @brief The published ids of the outputs other passes read. */
	static constexpr std::string_view kShadowVolumeId = "PhysicalSky::ShadowVolume";
	static constexpr std::string_view kCloudShadowMeanId = "PhysicalSky::CloudShadowMean";
	static constexpr std::string_view kVolTrId = "PhysicalSky::VolTr";
	static constexpr std::string_view kVolLumId = "PhysicalSky::VolLum";
	static constexpr std::string_view kVolAuxId = "PhysicalSky::VolAux";
	// The reprojected targets before the filter, which the deferred composite's aerial perspective reads.
	static constexpr std::string_view kVolTrCurrentId = "PhysicalSky::CloudTr";
	static constexpr std::string_view kVolLumCurrentId = "PhysicalSky::CloudLum";
	// Their second set: the runs write the two in turn (WrittenSlot).
	static constexpr std::string_view kVolTrCurrent1Id = "PhysicalSky::CloudHistoryTr";
	static constexpr std::string_view kVolLumCurrent1Id = "PhysicalSky::CloudHistoryLum";
	static constexpr std::string_view kVolCubeTrId = "PhysicalSky::VolCubeTr";
	static constexpr std::string_view kVolCubeLumId = "PhysicalSky::VolCubeLum";
	static constexpr std::string_view kVolCubeDepthId = "PhysicalSky::VolCubeDepth";
	static constexpr std::string_view kLightningChannelsId = "PhysicalSky::LightningChannels";
	static constexpr std::string_view kLightningReflectionId = "PhysicalSky::LightningReflection";

	/**
	* @brief Whether a submitted run of the client wrote the bound versions of the screen targets (Revision::Adopted().Written).
	* Its first run also cleared the plain textures to neutral, so readers may read the published ids from then on. False from the
	* frame a new version is bound, and while the clouds are off. Render thread.
	*/
	static bool OutputsWritten();

	/** @brief The map sets of the adopted registration, for CloudPlacement::Bind. None without a registration. Render thread. */
	static std::optional<CloudMapSets> AdoptedMapSets();

	/** @brief The inputs the last staged frame read, for the settings page's preview. Null before the first. Render thread. */
	static const CloudInputs::Inputs* LatestInputs();

	/** @brief The set of reprojected targets the last committed run wrote: 0 for kVolTrCurrentId, 1 for kVolTrCurrent1Id. Render thread. */
	static std::uint32_t WrittenSlot();

	/**
	* @brief A cloud texture of a fixed size, at SetupVolumetricResources, born zero, and published under a_publishedId when one
	* is given. Every one is read in a later frame or written only on a change.
	*/
	static const GraphResources::Texture2D* MakeTexture2D(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, std::string_view a_publishedId = {});
	static const GraphResources::Texture3D* MakeTexture3D(const D3D11_TEXTURE3D_DESC& a_desc, const char* a_name, std::string_view a_publishedId = {});

	/**
	* @brief A full-resolution target, at SetupVolumetricResources. It is declared on the render size, the sky's and the clouds'
	* toggles and the clouds' memory demand: the render size while both are on and the clouds hold their memory
	* (WantScreenTargets), one texel otherwise. Every version is born a_neutral. With a_lightning it also needs the lightning's
	* memory demand, and its versions neither restart the clouds' history nor count in OutputsWritten.
	*/
	static const GraphResources::Texture2D* MakeScreenTarget(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, std::string_view a_publishedId,
		const std::array<float, 4>& a_neutral, bool a_lightning);

	/**
	* @brief A trace target, at SetupVolumetricResources. It is declared on the render size: a quarter of it, rounded up, or that in
	* tiles of a_tile texels. It exists as the screen targets do, and every version is born a_neutral. A run writes it before it
	* reads it, so a new version restarts nothing.
	*/
	static const GraphResources::Texture2D* MakeTraceTarget(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, std::uint32_t a_tile,
		const std::array<float, 4>& a_neutral);

	/**
	* @brief Render thread, in every frame the clouds are wanted. Keeps the screen targets' memory (MemoryDemand::Use::Clouds).
	* Once the clouds go unwanted for MemoryDemand's idle time the targets drop to one texel and the client is not registered, and
	* the next want brings both back.
	*/
	static void WantScreenTargets();
	/**
	* @brief PhysicalSkyPasses::BeginFrame's. Restarts the clouds' history in a frame that binds new versions of the screen targets,
	* which are born neutral.
	*/
	void FollowVersions(PhysicalSky& a_feature);

	/** @brief The cloud inputs' source (CloudInputs::Gather). A frame with clouds and no source is fatal. */
	using InputSource = std::function<bool(const PhysicalSky&, CloudInputs::Inputs&)>;
	void SetInputSource(InputSource a_source);

	/**
	* @brief At SetupVolumetricResources' end, with the textures made, once a session. Queues the programs and makes the
	* gate and latch. A failure is fatal.
	*/
	void Setup(const PhysicalSky& a_feature);

	/** @brief Everything RenderVolumetricClouds computed for Stage. */
	struct Frame
	{
		const PhysicalSky::VolumetricCloudCB* cloud = nullptr;
		float2 textureDim, frameDim;
		std::uint32_t renderW = 0, renderH = 0, lowW = 0, lowH = 0;
		float3 camera;
		float2 boundaryOrigin, boundarySpacing, noiseWindOffset;
		float4 ambientPhase;  // the low cloud phase's AmbientPhase(msAlbedo)
		bool renderCirrus = false;
		bool voxelActive = false;
	};

	/**
	* @brief RenderVolumetricClouds', at the feature's Prepass. Stages the frame's steps for the client's commit and updates the
	* feature's cloud state.
	* Notes the inputs the client's key reads, and keeps the placements their maps are for. Until the adopted revision holds a registration the frame renders nothing, and the
	* targets hold their neutral clears.
	*/
	void Stage(PhysicalSky& a_feature, const Frame& a_frame);

	/**
	* @brief The client's next run clears the targets first. A declared reset the feature asks for (at setup and while the clouds
	* are not rendered), not first contents.
	*/
	void RequestNeutral();

	/** @brief Inside Stage (SkyLightning::QuerySource): adds the lightning query to the frame. False when the frame has none. */
	bool QueueLightningQuery();

	/** @brief SkyLightning::ReadSource's: the candidates of a query since the last one queued. False until they arrive. */
	bool TakeLightningCandidates(std::array<float4, SkyLightning::kCandidates>& a_out);
	~VolumetricCloudsPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<VolumetricCloudsPasses>;
	VolumetricCloudsPasses();

	std::shared_ptr<Impl> impl;
	InputSource inputs;
};
