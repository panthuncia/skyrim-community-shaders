#pragma once

// Texture transforms (TexcoordOffset) and the ports' declared frame variables, patched each frame into the main material rows.

#include "Features/DrawcallLimitFix/Features/TextureTransforms/TexcoordFollow.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Api/Feature.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace RE
{
	class BSShaderMaterial;
}

namespace SceneRenderer::Api
{
	struct MaterialFrameComponent;
}

namespace DCLF::Features::TextureTransforms
{
	/**
	 * @brief Must match TextureTransformsCS.hlsl's TextureTransformRow. Row 0 is the header with the entry count E and the animated row count.
	 * Entries are rows 1..E, each stored at rowOffset into the frame copy where mask bits are set. The animated rows follow, copied whole before
	 * any entry is stored.
	 */
	struct TextureTransformRow
	{
		std::uint32_t rowOffset = 0;
		std::uint32_t mask = 0;
		std::uint32_t padding[2]{};
		float values[4]{};
	};
	static_assert(sizeof(TextureTransformRow) == 32);

	/** @brief One main payload's entries, immutable once built. Every frame patches all of them, so a backing needs no history. */
	struct TextureTransformList
	{
		struct Entry
		{
			const RE::BSShaderMaterial* material = nullptr;
			std::uint32_t rowOffset = 0;  // of the first component, in bytes from the material rows' address
			std::uint32_t mask = 0;       // the components the record wrote (bit c)
			// Null means TexcoordOffset, from the frame's buffer.
			const Api::MaterialFrameComponent* components = nullptr;
			// Its rgb converts to Linear Lighting's working space (MaterialFrameVariable::WorkingColourFor).
			bool workingColour = false;
			bool operator==(const Entry&) const = default;
		};
		std::vector<Entry> entries;
		EntryIndex<RE::BSShaderMaterial> index;
		// By row of the frame copy, ~0u when free.
		std::vector<std::uint32_t> animatedSlots;
		// The next build rewrites only the slots that moved.
		std::vector<std::uint32_t> entrySlots;
		std::size_t slots = 0;  // that the build covered
	};

	Api::Feature Feature();
	void RegisterPool(Api::InstallContext& a_context);
	void InstallList(std::shared_ptr<const void> a_list);
	/** @brief 0 before the first frame. Render thread. */
	std::uint32_t RowsIndex();
	/** @brief None without a producer. Render thread. */
	Api::FrameRows AnimatedRowsAddress();
	/** @brief The frame copy's pool. Any thread after install. */
	Api::FrameRowSetId CopyPool();
	void RegisterProduct(Api::InstallContext& a_context);
	void RegisterPass(Api::InstallContext& a_context);
}
