#pragma once

#include "RenderGraph/FrameStaging.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/Port.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

/**
 * @brief Extended Materials' terrain virtual texture and LOD terrain data on the render graph.
 *
 * TerrainPages decides on a lane what to show and bake; this port owns the GPU side. Drawcall Limit Fix draws a page's loaded land
 * into a layer of LandTarget after its depth pass. The rest runs in two clients:
 * - cs.emat.terrain-vt, at Prepass, before the main pass samples the pages: the uploads, then each page's LOD land background in a
 *   row of scratch tiles, the row's encoding with the loaded land over it, and a copy of each encoded tile into the pool.
 * - cs.emat.terrain-vt.feedback, at DeferredPasses: marks the pages the scene depth needs and reads them back (TakeFeedback).
 * Render thread. Any failure is fatal.
 */
class TerrainVTPasses : public RenderGraph::Port<TerrainVTPasses>
{
public:
	static constexpr std::string_view kName = "Extended Materials terrain virtual texture";

	static constexpr std::string_view kPageTableId = "ExtendedMaterials::TerrainVT::PageTable";
	static constexpr std::string_view kPoolId = "ExtendedMaterials::TerrainVT::Pool";
	static constexpr std::string_view kAlbedoId = "ExtendedMaterials::TerrainVT::Albedo";
	static constexpr std::string_view kHeightId = "ExtendedMaterials::TerrainVT::Height";
	static constexpr std::string_view kLodDataId = "ExtendedMaterials::LodTerrain::Data";
	static constexpr std::string_view kLodConstantsId = "ExtendedMaterials::LodTerrain::Constants";

	enum class Target : std::uint8_t
	{
		PageTable,
		LodData,
		LodPalette,
	};

	/** @brief Texture boxes and constants in staging memory. Immutable once staged, except the page table entries a commit writes (TerrainPages). */
	struct Upload
	{
		struct Copy
		{
			Target target;
			std::uint32_t mip, slice, x, y, width, height, rowPitch;
			std::uint64_t offset;
		};
		RenderGraph::Staging staging;
		std::vector<Copy> copies;
		std::uint64_t constantsOffset = 0;
		std::uint32_t constantsBytes = 0;

		/** @brief The staged page table entry (x, y) of a mip that is staged whole. */
		std::uint32_t* TableEntry(std::uint32_t a_mip, std::uint32_t a_x, std::uint32_t a_y) const;
	};

	/** @brief Collects writes and stages them. One thread at a time, any thread. */
	class Writes
	{
	public:
		/** @brief Copies a box of one subresource (whole when a_box is null). a_rowPitch is the source's bytes per row of texels, or of blocks for the palette. */
		void WriteTexture(Target a_target, std::uint32_t a_mip, std::uint32_t a_slice, const D3D11_BOX* a_box, const void* a_bytes, std::uint32_t a_rowPitch);
		/** @brief The LOD terrain constants (LodTerrain::WindowCB). Only the newest is kept, when it differs from the last staged. */
		void WriteLodConstants(std::span<const std::byte> a_bytes);
		/** @brief The next constants are staged even when they equal the last: the GPU's were replaced. */
		void ForgetConstants() { constants.clear(); }
		/**
		 * @brief Makes a_count staging regions of a_bytes, which Stage() then reuses. Taking one from the shared arena may make or free
		 * driver memory, and the driver's lock holds up the render thread's own calls meanwhile.
		 */
		void Reserve(std::uint64_t a_bytes, std::uint32_t a_count);
		/** @brief Whether a reserved region is free. */
		bool CanStage() const;
		/** @brief The writes since the last call, or null without any. Allocates when they don't fit a free reserved region. */
		std::shared_ptr<const Upload> Stage();

	private:
		struct Pending
		{
			Target target;
			std::uint32_t mip, slice, x, y, width, height, rows, rowBytes;
			std::vector<std::byte> bytes;
		};
		struct Reserved
		{
			RenderGraph::Staging region;
			std::shared_ptr<std::atomic<bool>> busy;
		};
		RenderGraph::Staging TakeReserved(std::uint64_t a_bytes);

		std::vector<Reserved> reserved;
		std::vector<Pending> pending;
		std::vector<std::byte> constants;
		bool constantsDirty = false;
	};

	/** @brief A page to bake: its world rectangle with the border, and its pool tile. */
	struct Bake
	{
		float minX = 0.0f, minY = 0.0f, side = 0.0f;
		std::uint32_t tileX = 0, tileY = 0;
		std::uint32_t scratch = 0;  // its scratch tile and LandTarget layer, below kMaxBakes
		bool land = false;          // LandTarget's layer holds its loaded land
	};

	/** @brief What one run does, in this order: the copies, then the bakes. */
	struct Work
	{
		std::vector<std::shared_ptr<const Upload>> uploads;  // the page table's
		std::vector<Bake> bakes;                             // at most kMaxBakes
	};

	/**
	 * @brief The rows of TerrainVT::kTilesX tiles of the pool this frame binds: more for a larger display, TerrainVT::kTilesY at most.
	 * A new count comes with new pool textures, which hold no page. After Setup.
	 */
	std::uint32_t TileRows() const;
	/** @brief Once TileRows changed: notes the new textures' bytes. */
	void PoolChanged();

	/** @brief At SetupResources while Extended Materials' EnableTerrainVT is on. */
	void Setup();

	/**
	 * @brief The array Drawcall Limit Fix draws a frame's loaded land into: kTileTexels square, a layer per scratch tile, in
	 * kLandFormat, each texel a pool slice per channel as RGBA8. Null before Setup.
	 */
	const GraphResources::Texture2D* LandTarget() const;
	static constexpr DXGI_FORMAT kLandFormat = DXGI_FORMAT_R32G32B32A32_UINT;

	/**
	 * @brief At setup: who gives a run its work. a_ground gives the LOD terrain's uploads at the EarlyPrepass anchor, ahead of the depth
	 * pass, a_work the page table's uploads and the bakes at Prepass. The other two tell that the work is submitted; a dropped stage
	 * never does.
	 */
	using GroundSource = std::vector<std::shared_ptr<const Upload>> (*)();
	using WorkSource = Work (*)();
	using SourceDone = void (*)();
	void SetSources(GroundSource a_ground, SourceDone a_groundDone, WorkSource a_work, SourceDone a_workDone);

	/** @brief a_on: this frame has land to page. */
	void SetFeedback(bool a_on);

	/** @brief A commit's land programs sample the pages. The health line fails without any. */
	void NoteRead();

	/** @brief Drops the feedback of every run committed so far: after a worldspace change it names the previous world's pages. */
	void DropFeedback();

	/** @brief The newest feedback read back since the last call, as TerrainVT's request words; empty when none arrived. */
	std::vector<std::uint32_t> TakeFeedback();

	static constexpr std::uint32_t kMaxBakes = 24;

	~TerrainVTPasses();

	struct Impl;

private:
	friend class RenderGraph::Port<TerrainVTPasses>;
	TerrainVTPasses();

	std::shared_ptr<Impl> impl;
};
