#pragma once

#include <cstdint>
#include <string>
#include <string_view>

/**
 * @brief The D3D12 builds' second source rewrite, so a pulled build reads its frame bindings itself.
 *
 * On Vulkan, the layouts map each remaining register to the pass's frame record. D3D12's layouts hold root constants and tables of
 * the pass's views, so the preprocessed source has every register declaration except the push blocks turned into a table's register or a
 * read through Common/DCLFFrameRecord.hlsli.
 */
namespace SceneRenderer::FrameSource
{
	// The register space of the bound pass-wide blocks (kFramePushVS, then kFramePushPS): block ordinal n is register(bn, space9).
	inline constexpr std::uint32_t kBoundBlockSpace = 9;
	// Spaces kBoundBlockSpace.. for a second block at one register; the layout binds the same table at each.
	inline constexpr std::uint32_t kBoundBlockSpaces = 2;
	// The bound frame textures: texture register n is register(tn, space11).
	inline constexpr std::uint32_t kBoundTextureSpace = kBoundBlockSpace + kBoundBlockSpaces;
	// The draw's bound rows (Common/DCLFObjects.hlsli, DCLF_BOUND_ROWS): register(b0, space12) the pipeline row, b1 the material row.
	inline constexpr std::uint32_t kBoundRowSpace = kBoundTextureSpace + 1;
	inline constexpr std::uint32_t kBoundRows = 2;

	struct Options
	{
		bool pixel = false;  // the stage, whose blocks are the pixel stage's registers
		// A shadow view's build reads its blocks through the view's push words instead of bound ones, and its
		// textures by heap index from the frame record.
		bool shadow = false;
	};

	struct Result
	{
		std::string source;  // empty with an error
		std::string error;
	};

	/** @brief a_preprocessed rewritten for a D3D12 pulled build. */
	Result Rewrite(std::string_view a_preprocessed, const Options& a_options);
}
