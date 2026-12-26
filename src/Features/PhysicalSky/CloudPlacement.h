#pragma once

#include "LocalNdf.h"
#include "Storm.h"
#include "VoxelCloud.h"

#include <cstdint>
#include <map>
#include <string>

/** @brief Which set of maps each placement manager uses. A manager counts its number up when its placements need other maps. */
struct CloudMapSets
{
	std::uint64_t local = 0, storms = 0, voxels = 0;

	bool operator==(const CloudMapSets&) const = default;
};

/**
* @brief Where the frame's local clouds, storms and voxel clouds are.
*
* A manager makes new maps and changes its placements in one update, but the cloud passes read the old maps until the registration
* with the new ones is adopted. So each kind keeps the placements its adopted maps were made for until then. The wind is no part of
* them: weather clouds drift on, and waiting storms are moved like the current ones. Placements that only go away need no
* maps and go at once. Render thread.
*/
class CloudPlacement
{
public:
	/**
	* @brief After the managers' updates and after each adoption: picks the frame's placements.
	* @param a_adopted The map sets of the adopted cloud registration, null without one: then nothing is drawn, and the newest are used.
	* @param a_worldspace The worldspace the managers were updated for. Waiting placements of another one are dropped.
	*/
	void Bind(const LocalNdfManager& a_local, const CloudStormManager& a_storms, const VoxelCloudManager& a_voxels,
		const CloudMapSets* a_adopted, const std::string& a_worldspace);

	/** @brief Keeps the managers' placements beside a_sets, which a cloud registration can hold from now on. */
	void Keep(const LocalNdfManager& a_local, const CloudStormManager& a_storms, const VoxelCloudManager& a_voxels, const CloudMapSets& a_sets);

	/** @brief CloudStormSet::UpdateMotion and CommitMotion for the kept storms. */
	void UpdateMotion(double a_time, double a_previousTime, float2 a_lowWind, float2 a_highWind, float a_lowWindAltitude, float a_highWindAltitude);
	void CommitMotion();

	// Valid from the first Bind until the next.
	const LocalNdfPlacement& Local() const { return *local; }
	const CloudStormSet& Storms() const { return *storms; }
	const VoxelCloudSet& Voxels() const { return *voxels; }

private:
	const LocalNdfPlacement* local = nullptr;
	const CloudStormSet* storms = nullptr;
	const VoxelCloudSet* voxels = nullptr;
	// By map set, from the adopted one on.
	std::map<std::uint64_t, LocalNdfPlacement> keptLocal;
	std::map<std::uint64_t, CloudStormSet> keptStorms;
	std::map<std::uint64_t, VoxelCloudSet> keptVoxels;
	std::string worldspace;
};
