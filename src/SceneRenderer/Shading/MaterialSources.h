#pragma once

// Rules that keep a material record's frame-sourced parts current without evaluating it again. Pure functions.

#include <array>
#include <cstdint>
#include <vector>

#include <ankerl/unordered_dense.h>

#include "SceneRenderer/Shading/MaterialWrites.h"

struct ID3D11ShaderResourceView;

namespace SceneRenderer
{
	struct MaterialRecord;
	namespace MaterialPort
	{
		struct MaterialFrame;
	}

	/**
	 * @brief Where a material record's values come from. The material's own fields only change with a write, which captures it again.
	 * TexcoordOffset reads the buffer the engine flips every frame. Shader-object and global values are shared per signature.
	 * The character light's t11 view is the frame's, so records keep only its modes.
	 */
	namespace MaterialSources
	{
		/** @brief The frame-sourced groups a pass's SetupMaterial writes. Records with one signature share their values. */
		std::uint32_t Signature(std::uint32_t a_passDescriptor);

		const std::vector<std::uint32_t>& FramePSFloats();
		const std::vector<std::uint32_t>& FrameVSFloats();

		/** @brief Copies a live evaluation's frame-sourced values, t11's modes included, into a record of the same signature. True when t11 changed. */
		bool ApplyFrameComponents(const MaterialRecord& a_live, MaterialRecord& a_record, std::uint32_t a_passDescriptor, bool* a_floatsChanged = nullptr);

		/** @brief Drops the view, not the modes, at a character-light pass's t11. */
		void StripFrameViews(MaterialRecord& a_record, std::uint32_t a_passDescriptor);
		bool FrameCharacterLight(std::uint32_t a_passDescriptor);
		/** @brief A bit per texture slot declared as a cube. */
		std::uint32_t CubeSlots(std::uint8_t a_kind, std::uint32_t a_passDescriptor);

		/** @brief For comparisons. */
		void CopyFrameComponents(const MaterialRecord& a_from, MaterialRecord& a_to, std::uint32_t a_passDescriptor);
		/** @brief Keeps IBLParams from the first evaluation. They drift, but no Lighting stage reads them. */
		void KeepUnreadFloats(const MaterialRecord& a_from, MaterialRecord& a_to);
	}
}
