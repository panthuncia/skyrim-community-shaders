#pragma once

#include "Features/PhysicalSky/CloudTexture.h"
#include "RenderGraph/Port.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct PhysicalSky;

/**
* @brief Physical Sky's cloud map generators on the render graph.
*
* One client, cs.physical-sky.cloud-maps, at the Prepass anchor, ahead of the cloud renderer (cs.physical-sky.clouds).
* The managers keep their CPU change detection and describe each dispatch by its textures, constants and group counts.
* This class turns them into gated steps of the client and opens the steps at the commit. The client's key is the
* step set (the steps and the twins they use), observed as a variable, so a changed step registers the client again with
* the next revision. Work waits in a queue until a registration holds its steps; no manager asks twice.
* Generated maps are GraphResources twins, Persistent, exported to D3D11: the menu draws the previews with the export's view.
* The managers and the cloud renderer's inputs name every texture by a CloudTexture. File textures are imports: an immutable ImportTexture in 2D,
* ImmutableTextureOf for arrays and volumes.
* Any setup failure is fatal. Render thread throughout.
*/
class CloudMaps : public RenderGraph::Port<CloudMaps>
{
public:
	static constexpr std::string_view kName = "Physical Sky cloud maps";

	/**
	* @brief A map for a manager. The graph holds it while a copy of the returned pointer lives.
	* It is Persistent, exported (SRV) and cleared once before its first use. Bind flags become SRV and UAV,
	* misc flags are dropped. A failure is fatal.
	*/
	static CloudMap2D MakeTexture2D(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, bool a_array = false);
	static CloudMap3D MakeTexture3D(const D3D11_TEXTURE3D_DESC& a_desc, const char* a_name);

	/** @brief At SetupResources, after the managers made their textures. Queues the programs. A failure is fatal. */
	void Setup(const PhysicalSky& a_feature);

	/** @brief The programs, one per shader entry. */
	enum class Program : std::uint32_t
	{
		NdfNoise,
		NdfGenerate,
		MidCloud,
		Cirrus,
		LocalNdf,
		StormNdf,
		Shape,
		ShapeMip,
		Adjustment,
		AdjustmentMip,
		CrossSection,
		Count
	};

	/** @brief The samplers the generators read. */
	enum class Sampler : std::uint32_t
	{
		WrapLinear,
		ClampLinear,
		Count
	};

	/** @brief One entry of a step's push block, in the shader's resource list order. */
	struct Input
	{
		enum class Kind : std::uint8_t
		{
			Srv,       // a map, one mip or every mip, or a file texture; an empty one reads zero
			Uav,       // a map, one mip or every mip
			UavArray,  // a map's whole-array view
			Sampler,
			Latch,  // the step's constants
			Word,   // a plain push word
		};
		Kind kind = Kind::Srv;
		CloudTexture texture;
		std::uint32_t mip = UINT32_MAX;  // Srv of a map and Uav: one mip, or UINT32_MAX for the default view
		std::uint32_t value = 0;         // Sampler: the Sampler; Word: the word

		static Input Srv(CloudTexture a_texture) { return { Kind::Srv, std::move(a_texture) }; }
		/** @brief One mip of a map, for a shader that reads the previous mip of a chain. */
		static Input SrvMip(CloudTexture a_map, std::uint32_t a_mip) { return { Kind::Srv, std::move(a_map), a_mip }; }
		static Input Uav(CloudTexture a_map, std::uint32_t a_mip = UINT32_MAX) { return { Kind::Uav, std::move(a_map), a_mip }; }
		static Input UavArray(CloudTexture a_map) { return { Kind::UavArray, std::move(a_map) }; }
		static Input SamplerOf(Sampler a_sampler) { return { Kind::Sampler, nullptr, UINT32_MAX, static_cast<std::uint32_t>(a_sampler) }; }
		static Input Latch() { return { Kind::Latch }; }
		static Input Word(std::uint32_t a_value) { return { Kind::Word, nullptr, UINT32_MAX, a_value }; }
	};

	/** @brief One dispatch. The step name is stable across frames; its inputs decide its registration. */
	struct Dispatch
	{
		std::string step;
		std::int32_t order = 0;  // the steps' order inside the client: producers before readers
		Program program = Program::Count;
		std::vector<Input> inputs;
		std::vector<std::byte> constants;  // the latch region's bytes, in cbuffer packing
		std::array<std::uint32_t, 3> groups{ 1, 1, 1 };

		/** @brief Copies a constant struct into constants. */
		template <class T>
		void Constants(const T& a_value)
		{
			const auto bytes = std::as_bytes(std::span(&a_value, 1));
			constants.assign(bytes.begin(), bytes.end());
		}
	};

	/** @brief Mips 1 to N-1 of a 2D map from mip 0, through the graph's GenerateMips. */
	struct Mips
	{
		std::string step;
		std::int32_t order = 0;
		CloudMap2D map;
	};

	/** @brief One manager update's work. Its steps run together, in one commit. */
	struct Work
	{
		std::vector<Dispatch> dispatches;
		std::vector<Mips> mips;
		// The manager. Its updates run in order, one per commit.
		std::string owner;
		// Every update must run (the noise volume's slices). Otherwise an update with every step of the one queued before it
		// replaces that one, since every step rewrites its whole output.
		bool sequential = false;
	};

	/**
	* @brief Takes a manager update's work. It always takes it, so the manager moves on at once. The work runs at the commit
	* of the first run whose registration holds its steps: this frame's when they are known, otherwise the run of the revision
	* that registers the new step set. A file texture written to, or one the graph cannot import, is fatal.
	*/
	void Submit(Work a_work);

	/** @brief At the feature's Prepass, after the managers updated. Observes a new step set when a step or a twin changed. */
	void EndFrame();

	/**
	* @brief Render thread. How many of a manager's updates runs have committed. Submitted work may run frames later, so a
	* reader of the maps reads them again when this changes.
	*/
	std::uint64_t Committed(std::string_view a_owner) const;

	/** @brief Render thread. Whether runs have committed all of a manager's submitted updates, so its maps hold what it asked for. */
	bool Idle(std::string_view a_owner) const;

	/** @brief The order bands of the managers' steps. */
	static constexpr std::int32_t kNoiseOrder = 0;
	static constexpr std::int32_t kNdfOrder = 1000;
	static constexpr std::int32_t kWeatherOrder = 2000;
	static constexpr std::int32_t kLocalOrder = 3000;
	static constexpr std::int32_t kStormOrder = 4000;
	static constexpr std::int32_t kCrossSectionOrder = 5000;
	~CloudMaps();

	struct Impl;

private:
	friend class RenderGraph::Port<CloudMaps>;
	CloudMaps();

	std::shared_ptr<Impl> impl;
};
