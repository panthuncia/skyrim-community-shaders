#include "ExtendedMaterials.h"
#include "../I18n/I18n.h"
#include "EngineFixes/LandscapeSeamsFix.h"
#include "EnginePorts/Textures/HeightBounds.h"
#include "Features/DrawcallLimitFix.h"
#include "Features/ExtendedMaterials/ORGTerrainVT.h"
#include "Features/ExtendedMaterials/TerrainPages.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Publication.h"

#include "Features/LODBlending.h"
#include "Features/LinearLighting.h"
#include "Menu.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "ShaderCache.h"
#include "State.h"
#include "Testing/Testing.h"
#include "TruePBR.h"
#include "Utils/DebugSection.h"
#include "Utils/Hash.h"
#include "Utils/Zones.h"

#define I18N_KEY_PREFIX "feature.extended_materials."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ExtendedMaterials::Settings,
	EnableComplexMaterial,
	EnableParallax,
	EnableTerrain,
	EnableHeightBlending,
	EnableShadows,
	EnableParallaxWarpingFix,
	EnableTerrainVT)

namespace
{
	using LightingFlags = SIE::ShaderCache::LightingShaderFlags;
	constexpr auto projectedUV = static_cast<uint32_t>(LightingFlags::ProjectedUV);
	constexpr auto multilayer = SIE::ShaderCache::LightingShaderTechniques::MultilayerParallax;
}

void ExtendedMaterials::GenerateShaderPermutations(RE::BSShader* shader)
{
	if (shader->shaderType != RE::BSShader::Type::Lighting)
		return;

	// Single-pass MATO uses the projected-UV vertex layout, with or without vertex colors.
	constexpr auto projectedMLP = (static_cast<uint32_t>(multilayer) << 24) | projectedUV;
	constexpr auto vc = static_cast<uint32_t>(LightingFlags::VC);
	for (auto vertex : { projectedMLP, projectedMLP | vc })
		globals::shaderCache->QueueStages(*shader, SIE::ShaderClass::Vertex, vertex);

	// Lighting pixel descriptors always carry VC, even when the vertex shader supplies white.
	for (auto pixel : { projectedMLP | vc, projectedMLP | vc | static_cast<uint32_t>(LightingFlags::DoAlphaTest) }) {
		auto vertex = projectedMLP;
		globals::state->ModifyShaderLookup(*shader, vertex, pixel);
		globals::shaderCache->QueueStages(*shader, SIE::ShaderClass::Pixel, pixel);
		globals::state->ModifyShaderLookup(*shader, vertex, pixel, true);
		globals::shaderCache->QueueStages(*shader, SIE::ShaderClass::Pixel, pixel);
	}
}

void ExtendedMaterials::DataLoaded()
{
	if (settings.EnableTerrain) {
		if (auto bLandSpecular = CS_ENGINE_READ(Ini, Other, globals::game::iniSettingCollection)->GetSetting("bLandSpecular:Landscape"); bLandSpecular) {
			if (!bLandSpecular->data.b) {
				logger::info("[CPM] Changing bLandSpecular from {} to {} to support Terrain Parallax", bLandSpecular->data.b, true);
				bLandSpecular->data.b = true;
			}
		}
	}
}

void ExtendedMaterials::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enable_complex_material"), "Enable Complex Material"), (bool*)&settings.EnableComplexMaterial);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_complex_material_tooltip"),
							  "Enables support for the Complex Material specification which makes use of the environment mask. "
							  "This includes parallax, as well as more realistic metals and specular reflections. "
							  "May lead to some warped textures on modded content which have an invalid alpha channel in their environment mask. "));
	}

	ImGui::SeparatorText(T(TKEY("parallax"), "Parallax"));
	ImGui::Checkbox(T(TKEY("enable_parallax"), "Enable Parallax"), (bool*)&settings.EnableParallax);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_parallax_tooltip"), "Enables parallax on standard meshes made for parallax."));
	}

	if (ImGui::Checkbox(T(TKEY("enable_legacy_terrain"), "Enable Legacy Terrain"), (bool*)&settings.EnableTerrain)) {
		if (settings.EnableTerrain) {
			DataLoaded();
		}
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_legacy_terrain_tooltip"),
							  "Enables terrain parallax using the alpha channel of each landscape texture. "
							  "Therefore, all landscape textures must support parallax for this effect to work properly. "));
	}
	ImGui::Checkbox(T(TKEY("enable_height_blending"), "Enable Terrain Height Blending"), (bool*)&settings.EnableHeightBlending);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_height_blending_tooltip"), "Enables landscape texture blending based on parallax. "));
	}
	ImGui::Checkbox(T(TKEY("enable_parallax_warping_fix"), "Enable Parallax Warping Fix"), (bool*)&settings.EnableParallaxWarpingFix);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_parallax_warping_fix_tooltip"), "Enables a fix reducing parallax scale on curved and smooth normal triangles."));
	}

	ImGui::Checkbox(T(TKEY("enable_shadows"), "Enable Soft Shadows"), (bool*)&settings.EnableShadows);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_shadows_tooltip"),
							  "Enables cheap soft shadows when using parallax. "
							  "This applies to all directional and point lights. "));
	}

	ImGui::SeparatorText(T(TKEY("terrain_vt"), "Terrain Virtual Texture"));
	ImGui::Checkbox(T(TKEY("enable_terrain_vt"), "Enable Terrain Virtual Texture"), (bool*)&settings.EnableTerrainVT);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_terrain_vt_tooltip"),
							  "Blends the ground's texture layers once and keeps the result, instead of blending them again for every pixel of every frame. "
							  "Distant land then shows the same ground as nearby land, and with Terrain Blending objects blend into the ground they stand on. "
							  "Uses extra video memory. Takes effect after a restart."));
	}
	if ((settings.EnableTerrainVT != 0) != terrainVTAtBoot)
		ImGui::TextColored(globals::menu->GetTheme().StatusPalette.RestartNeeded, "%s", T(TKEY("terrain_vt_restart"), "Restart the game to apply this change."));
}

void ExtendedMaterials::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	const auto k = terrainPages ? terrainPages->Shown() : TerrainVT::Counters{};
	ImGui::SeparatorText(T(TKEY("terrain_vt"), "Terrain Virtual Texture"));
	ImGui::Text(T(TKEY("vt_tiles"), "Tiles: %u used, %u ready of %u"), k.tilesUsed, k.tilesReady, k.tileCount);
	ImGui::Text(T(TKEY("vt_window"), "Last window: %u frames, %u readbacks, %u pages requested, %u pending"), k.frames, k.readbacks, k.requested, k.pending);
	ImGui::Text(T(TKEY("vt_bakes"), "Bakes: %u taken, %u finished, %u incomplete, %u skipped, %u allocation failures"), k.taken, k.finished, k.incomplete, k.skipped, k.allocFailed);
	ImGui::Text(T(TKEY("vt_evictions"), "Evictions: %u LRU, %u stale by rectangle, %u by reset, %u live entries cleared"), k.lruEvicted, k.rectEvicted, k.allEvicted, k.entriesCleared);
	ImGui::Text(T(TKEY("vt_cells"), "Loaded-cell changes: %u, LOD cell uploads: %u"), k.cellChanges, k.lodUploads);
	std::string perMip;
	for (const uint32_t n : k.requestedPerMip)
		perMip += std::to_string(n) + " ";
	ImGui::Text(T(TKEY("vt_per_mip"), "Requests per mip: %s"), perMip.c_str());
}

#undef I18N_KEY_PREFIX

void ExtendedMaterials::LoadSettings(json& o_json)
{
	settings = o_json;
}

void ExtendedMaterials::SaveSettings(json& o_json)
{
	o_json = settings;
}

void ExtendedMaterials::RestoreDefaultSettings()
{
	settings = {};
}

void ExtendedMaterials::PostPostLoad()
{
	Snapshot::RegisterCapture(&ExtendedMaterials::Capture);
	// A test compares land drawn through the pages with land that blends its layers itself, at one view.
	::Testing::RegisterFeatureCommand("emat", "terrain-pages", [](const std::string& a_arg, std::string& a_error) {
		using Mode = TerrainPages::TestMode;
		const auto mode = a_arg == "on" ? std::optional(Mode::Pages) : a_arg == "direct" ? std::optional(Mode::Direct) :
		                                                           a_arg == "broken"     ? std::optional(Mode::Broken) :
		                                                                                   std::nullopt;
		if (!mode) {
			a_error = "on, direct or broken";
			return false;
		}
		const auto& pages = globals::features::extendedMaterials.terrainPages;
		if (!pages) {
			a_error = "the terrain virtual texture is off";
			return false;
		}
		pages->SetTestMode(*mode);
		return true;
	});
}

RE::TESWorldSpace* ExtendedMaterials::LandWorldSpace()
{
	auto* player = RE::PlayerCharacter::GetSingleton();
	auto* parentCell = player ? player->GetParentCell() : nullptr;
	if (!parentCell || parentCell->IsInteriorCell())
		return nullptr;
	auto* tes = RE::TES::GetSingleton();
	return tes ? Util::GetLandDataWorldspace(tes->GetRuntimeData2().worldSpace) : nullptr;
}

void ExtendedMaterials::Capture(Snapshot::Builder& a_builder)
{
	const auto& feature = globals::features::extendedMaterials;
	if (!feature.loaded || !feature.terrainVT.Enabled())
		return;
	Block block{};
	block.landWorldSpace = LandWorldSpace();
	if (block.landWorldSpace)
		block.landCells = TerrainVTBake::LoadedLandCells();
	block.seams = LandscapeSeamsFix::GetInstance().GetDrawn();
	a_builder.Set(std::move(block));
}

void ExtendedMaterials::SetupResources()
{
	DCLF::HeightBounds::Get().Setup();
	terrainVTAtBoot = settings.EnableTerrainVT != 0;
	if (!terrainVTAtBoot)
		return;
	// Only Drawcall Limit Fix's GPU pipeline bakes and reads the pages. Where it does not draw exteriors the pool would be unused memory.
	if (!globals::features::drawcallLimitFix.DrawsExteriorsOnGpu()) {
		logger::info("[Extended Materials] terrain pages: not made, exteriors are not drawn by Drawcall Limit Fix's GPU pipeline");
		return;
	}
	ORGTerrainVT::Get().Setup();
	// Without the render graph there are no resources to page into.
	if (!ORGTerrainVT::Get().IsActive())
		return;
	terrainPages = std::make_shared<TerrainPages>(terrainVT, terrainVTBake, lodTerrain);
	terrainPages->Setup();
}

uint64_t ExtendedMaterials::TerrainVTContentKey() const
{
	// What a page holds depends on these: the blend, the parallax gate of the height blend, the TruePBR encoding,
	// whether the land's vertex colours tint it (LOD Blending), and the curve decoding its diffuse (Linear Lighting).
	size_t contentKey = (settings.EnableHeightBlending ? 1ull : 0ull) | (settings.EnableParallax ? 2ull : 0ull) | (settings.EnableTerrain ? 4ull : 0ull) |
	                    (globals::features::lodBlending.settings.DisableTerrainVertexColors ? 8ull : 0ull);
	const auto& linearLighting = globals::features::linearLighting.settings;
	for (const float value : { linearLighting.diffuseGamma, linearLighting.diffuseMidReflectance, linearLighting.diffuseWhiteReflectance })
		Util::CombineHash(contentKey, std::hash<float>{}(value));
	return contentKey;
}

void ExtendedMaterials::GameLoaded()
{
	if (terrainPages && Util::IsSeasonsOfSkyrimLoaded())
		terrainPages->Reread();
}

void ExtendedMaterials::EarlyPrepass()
{
	DCLF::HeightBounds::Get().SetWanted(settings.EnableParallax != 0, settings.EnableComplexMaterial != 0);
	if (terrainPages) {
		DCLF_ZONE("CS.TerrainVT.EarlyPrepass");
		static const std::vector<std::pair<int32_t, int32_t>> kNoCells;
		const auto* block = Snapshot::CurrentBlock<Block>();
		// No land to page in an interior or outside the world, nor behind a loading screen, where no land is drawn.
		terrainPages->BeginFrame(block ? block->landCells : kNoCells, block ? block->seams : nullptr, TerrainVTContentKey(), block && block->landWorldSpace && !globals::state->IsMainOrLoadingMenuOpen());
	}
	// The draw-time shader caches key on the descriptor alone, so a gate change must drop the variants compiled
	// with the other EM_TERRAIN_VT state.
	const bool vtActive = TerrainVTActive();
	if (terrainVTWasActive && *terrainVTWasActive != vtActive) {
		globals::shaderCache->Clear(RE::BSShader::Type::Lighting);
		globals::shaderCache->Clear(RE::BSShader::Type::Utility);
		// Drawcall Limit Fix's programs are kept until their shader files are reloaded.
		RenderGraphRuntime::RequestShaderReload("Data/Shaders/Lighting.hlsl");
	}
	terrainVTWasActive = vtActive;
}

void ExtendedMaterials::ClearShaderCache()
{
	if (terrainPages)
		terrainPages->Reset();
}

std::vector<std::pair<std::string_view, std::string_view>> ExtendedMaterials::GetShaderDefineOptions()
{
	std::vector<std::pair<std::string_view, std::string_view>> options;
	if (TerrainVTActive())
		options.emplace_back("EM_TERRAIN_VT", "");
	return options;
}

bool ExtendedMaterials::TerrainVTActive() const
{
	return terrainVT.Enabled() && globals::features::drawcallLimitFix.DrawsExteriorsOnGpu();
}

bool ExtendedMaterials::HasShaderDefine(RE::BSShader::Type shaderType)
{
	switch (shaderType) {
	case RE::BSShader::Type::Lighting:
	case RE::BSShader::Type::Grass:
		return true;
	default:
		return false;
	}
}
