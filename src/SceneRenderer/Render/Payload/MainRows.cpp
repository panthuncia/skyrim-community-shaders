
#include "SceneRenderer/Render/Payload/MainRows.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Shading/LightingConstants.h"

namespace SceneRenderer::Draws
{
	namespace
	{
		struct Placed
		{
			std::uint32_t dword = ~0u;
			std::uint8_t mask = 0;
		};

		// A zero mask means it is not placed.
		Placed Place(const ConstantBlock& a_block, const RowBlock& a_stage, std::uint32_t a_variable, std::size_t a_bytes)
		{
			const auto& layout = a_stage.layout;
			if (a_variable >= layout.count || !((a_stage.group >> a_variable) & 1))
				return {};
			const std::uint32_t first = layout.offset[a_variable];
			const std::uint32_t dword = PackedPositionOf(layout, a_stage.places, a_stage.group, a_stage.first, first);
			std::uint8_t mask = 0;
			for (std::uint32_t c = 0; dword != ~0u && c < layout.size[a_variable] && c < 4; ++c)
				if (a_block.Written(first + c) && PackedPositionOf(layout, a_stage.places, a_stage.group, a_stage.first, first + c) == dword + c &&
					(dword + c) * 4 + 4 <= a_bytes)
					mask |= static_cast<std::uint8_t>(1u << c);
			return mask ? Placed{ dword, mask } : Placed{};
		}
	}

	RowBlock MaterialBlockOf(std::uint8_t a_kind, std::uint32_t a_pass, bool a_pixel)
	{
		const auto& space = Extensions::MaterialSpaceOf(a_kind);
		const auto& stage = a_pixel ? space.ps : space.vs;
		return { stage.layout, MaterialPlaces(a_kind, a_pass, a_pixel), stage.groups[kPerMaterial], stage.first[kPerMaterial] };
	}

	void PlaceFrameVariables(const MaterialRecord& a_material, std::uint8_t a_kind, const RowBlock& a_vs, const RowBlock& a_ps,
		MainRows::MaterialState& a_state)
	{
		// A feature's frame patch overwrites the capture-time value with the live buffer.
		if (const auto texcoord = Place(a_material.vs, a_vs, Extensions::PortRules(a_kind).frameVSVariable, kMaterialRowVSBytes); texcoord.mask) {
			a_state.texcoordDword = texcoord.dword;
			a_state.texcoordMask = texcoord.mask;
		}
		const auto variables = Extensions::FrameVariablesOf(a_kind);
		for (std::size_t i = 0; i < variables.size() && i < a_state.frameVariables.size(); ++i) {
			const auto& variable = variables[i];
			const auto placed = variable.pixel ? Place(a_material.ps, a_ps, variable.variable, kMaterialRowPSBytes) :
			                                     Place(a_material.vs, a_vs, variable.variable, kMaterialRowVSBytes);
			if (placed.mask)
				a_state.frameVariables[i] = { static_cast<std::uint16_t>((variable.pixel ? kMaterialRowPS : kMaterialRowVS) + placed.dword * 4), placed.mask };
		}
	}

	void FrameVariableCounts::Follow(const SceneTables& a_tables, std::uint32_t a_generation)
	{
		if (generation != a_generation) {
			perSlot.clear();
			variables = materials = 0;
			generation = a_generation;
		}
		const std::size_t slots = std::min(a_tables.materials.size(), a_tables.materialSlotKey.size());
		if (perSlot.size() < slots)
			perSlot.resize(slots);
		const auto count = [&](std::uint32_t m) {
			if (m >= slots)
				return;
			std::uint32_t placed = 0;
			if (const auto& key = a_tables.materialSlotKey[m]; key.first) {
				const auto& material = a_tables.materials[m];
				MainRows::MaterialState state;
				PlaceFrameVariables(material, material.kind, MaterialBlockOf(material.kind, key.second, false), MaterialBlockOf(material.kind, key.second, true), state);
				placed = (state.texcoordMask ? 1u : 0u) +
				         static_cast<std::uint32_t>(std::ranges::count_if(state.frameVariables, [](const auto& a_place) { return a_place.mask != 0; }));
			}
			auto& kept = perSlot[m];
			variables = variables - kept + placed;
			materials = materials - (kept ? 1u : 0u) + (placed ? 1u : 0u);
			kept = static_cast<std::uint8_t>(placed);
		};
		if (!cursor.Continues(a_tables.materialLog, a_generation)) {
			cursor.Restart(a_generation);
			for (std::uint32_t m = 0; m < slots; ++m)
				count(m);
		} else {
			for (const std::uint32_t m : cursor.Unread(a_tables.materialLog))
				count(m);
		}
		cursor.Advance(a_tables.materialLog);
	}
}
