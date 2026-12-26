#pragma once

#include "RenderGraph/Port.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

/**
* @brief Exponential Height Fog's volumetric fog on the render graph.
*
* Runs its compute passes at the Prepass anchor, per volume, then copies into the histories.
* Dispatches go through a run gate, so a run without the fog's frame does no work. Copies and the clear have no indirect
* form and run every time, on data nobody reads then.
* The two integrated volumes are published: DCLF's draws read them at t19 and t22.
* The volumes and the client are declared on their settings and the display size, so a change switches in with a frame revision.
* A setup failure or an input the graph should have and does not is fatal. An input that is not
* written yet is left out of the client, and its flag is off.
* Render thread throughout. Free of ORG/Vulkan includes.
*/
class ExponentialHeightFogPasses : public RenderGraph::Port<ExponentialHeightFogPasses>
{
public:
	static constexpr std::string_view kName = "Exponential Height Fog";

	/** @brief The integrated volumes' published ids. */
	static constexpr std::string_view kNearIntegratedId = "ExponentialHeightFog::IntegratedLightScattering";
	static constexpr std::string_view kFarIntegratedId = "ExponentialHeightFog::FarIntegratedLightScattering";

	/**
	* @brief CS_ORG_FOG_DEBUG, a diagnostic of the fog's graph path. 0 when off. Any thread.
	* 1: the volumes ignore the scene depth (no conservative-depth culling).
	* 2: DCLF's draws get no volume at t19 and t22; the graph readers still read them by published id.
	* 3 to 6 are not modes.
	* 7: the far volume is cleared to no fog every run, so every reader sees only the near volume.
	* 8: no history: the volumes take no temporal history.
	* 9: the histories are cleared every run, and the scattering's history guard is off.
	*/
	static std::uint32_t Debug();

	/**
	* @brief At SetupResources, once a session. Declares the volumes and the client on their settings (Frame/Declare.h). The client
	* registers when a revision starts with the fog on, with the inputs the last Prepass saw (before the first, the engine's depth
	* alone). A failure is fatal.
	*/
	void Setup();

	/** @brief At the feature's Prepass. @return False means no volumetric fog this frame (off, or no Prepass for the graph). */
	bool Prepass();

	/**
	* @brief Whether readers may have the volumes now: they are on, and a submitted run wrote their current versions.
	* A new version (first registration, resize) holds whatever its memory held, which may be NaN or huge values.
	*/
	bool Readable() const;

	/** @brief The adopted volumes' slice counts, which readers use instead of the settings. Null until they are Readable. */
	std::optional<std::pair<std::uint32_t, std::uint32_t>> Slices() const;

	/** @brief Whether the adopted revision has the volumes on. They stay declared while off, at one texel. Render thread. */
	bool VolumesOn() const;
	~ExponentialHeightFogPasses();

private:
	friend class RenderGraph::Port<ExponentialHeightFogPasses>;
	ExponentialHeightFogPasses();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
