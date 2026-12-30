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
* @brief Physical Sky's cloud map generators, one client at the Prepass anchor ahead of the cloud renderer.
*
* The managers detect changes and describe each dispatch. This class turns them into gated steps. The client's key is the set of
* steps and their maps, so a changed step registers the client again, and work waits until a registration holds its steps.
* A setup failure is fatal. Render thread throughout.
*/
class CloudMaps : public RenderGraph::Port<CloudMaps>
{
public:
	static constexpr std::string_view kName = "Physical Sky cloud maps";

	/**
	* @brief A map for a manager. The graph holds it while a copy of the pointer lives. Its contents are undefined until a step
	* writes them, so a manager gives it out only with work that writes every texel its readers use. Bind flags become SRV and UAV, and misc flags
	* are dropped. a_d3d11 is for a map that ImGui draws by its D3D11 view.
	*/
	static CloudMap2D MakeTexture2D(const D3D11_TEXTURE2D_DESC& a_desc, const char* a_name, bool a_array = false,
		GraphResources::Export a_d3d11 = GraphResources::Export::None);
	static CloudMap3D MakeTexture3D(const D3D11_TEXTURE3D_DESC& a_desc, const char* a_name);

	/** @brief After the managers made their textures. */
	void Setup(const PhysicalSky& a_feature);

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
			Srv,       // one mip or every mip; an empty map reads zero
			Uav,       // one mip or every mip
			UavArray,  // the whole array
			Sampler,
			Latch,  // the step's constants
			Word,
		};
		Kind kind = Kind::Srv;
		CloudTexture texture;
		std::uint32_t mip = UINT32_MAX;  // UINT32_MAX for every mip
		std::uint32_t value = 0;         // the Sampler, or the word

		static Input Srv(CloudTexture a_texture) { return { Kind::Srv, std::move(a_texture) }; }
		static Input SrvMip(CloudTexture a_map, std::uint32_t a_mip) { return { Kind::Srv, std::move(a_map), a_mip }; }
		static Input Uav(CloudTexture a_map, std::uint32_t a_mip = UINT32_MAX) { return { Kind::Uav, std::move(a_map), a_mip }; }
		static Input UavArray(CloudTexture a_map) { return { Kind::UavArray, std::move(a_map) }; }
		static Input SamplerOf(Sampler a_sampler) { return { Kind::Sampler, nullptr, UINT32_MAX, static_cast<std::uint32_t>(a_sampler) }; }
		static Input Latch() { return { Kind::Latch }; }
		static Input Word(std::uint32_t a_value) { return { Kind::Word, nullptr, UINT32_MAX, a_value }; }
	};

	/** @brief One dispatch. Its step name is stable across frames, and its inputs decide its registration. */
	struct Dispatch
	{
		std::string step;
		std::int32_t order = 0;  // producers before readers
		Program program = Program::Count;
		std::vector<Input> inputs;
		std::vector<std::byte> constants;  // in cbuffer packing
		std::array<std::uint32_t, 3> groups{ 1, 1, 1 };

		template <class T>
		void Constants(const T& a_value)
		{
			const auto bytes = std::as_bytes(std::span(&a_value, 1));
			constants.assign(bytes.begin(), bytes.end());
		}
	};

	/** @brief Mips 1 to N-1 of a 2D map, made from mip 0. */
	struct Mips
	{
		std::string step;
		std::int32_t order = 0;
		CloudMap2D map;
	};

	/** @brief One manager update's work, which runs in one commit. */
	struct Work
	{
		std::vector<Dispatch> dispatches;
		std::vector<Mips> mips;
		// The manager's name. Its updates run in order, one per commit.
		std::string owner;
		// Every update must run. Otherwise a later update with the same steps replaces a queued one, as each step rewrites its whole output.
		bool sequential = false;
	};

	/** @brief Takes an update's work, which runs once a registration holds its steps. A file texture written to or not importable is fatal. */
	void Submit(Work a_work);

	/** @brief A map for a pass of another client. Empty until the registration that makes it holds it. */
	static FrameAnchors::Texture Registered(const CloudTexture& a_map);

	/** @brief At the feature's Prepass, after the managers updated. */
	void EndFrame();

	/** @brief How many of a manager's updates have been committed. A reader of its maps reads them again when this changes. */
	std::uint64_t Committed(std::string_view a_owner) const;

	/** @brief Whether all of a manager's updates have been committed, so its maps hold what it asked for. */
	bool Idle(std::string_view a_owner) const;

	// The order bands of the managers' steps.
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
