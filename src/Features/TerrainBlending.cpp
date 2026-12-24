#include "TerrainBlending.h"
#include "GpuFrameTimer.h"
#include "Snapshot/EngineReads.h"

#include "Features/TerrainBlending/ORGTerrainBlending.h"

#include "Diagnostics/Capture/Helpers.h"
#include "ExtendedMaterials.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/GpuBlock.h"

#define I18N_KEY_PREFIX "feature.terrain_blending."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TerrainBlending::Settings,
	Enabled)

TerrainBlending::TerrainBlending()
{
	settings.Enabled.Bind(CS::SettingRegistry::Declare("TerrainBlending.Enabled"));
}

namespace
{
	using TerrainBlendingGpuBlock = CS::GpuBlock<TerrainBlending::GpuSettings,
		CS::GpuField<&TerrainBlending::Settings::Enabled, &TerrainBlending::GpuSettings::Enabled>>;
}

TerrainBlending::GpuSettings TerrainBlending::GetCommonBufferData() const
{
	auto data = TerrainBlendingGpuBlock::Fill(settings);
	data.Enabled = data.Enabled != 0 ? 1u : 0u;
	return data;
}

bool TerrainBlending::FrameEnabled() const
{
	// Without frame revisions the adopted value is the setting itself.
	return settings.Enabled.Adopted() != 0;
}

void TerrainBlending::DrawSettings()
{
	Util::Checkbox(T(TKEY("enable"), "Enable Terrain Blending"), settings.Enabled);

	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enable_tooltip"), "Enable seamless blending between terrain and objects."));
	}
}

void TerrainBlending::LoadSettings(json& o_json)
{
	settings = o_json;
}

void TerrainBlending::SaveSettings(json& o_json)
{
	o_json = settings;
}

namespace
{
	/**
	 * @brief Takes the depth fields' own views again when they wrap the saved ones. InstallHandles (CS_ORG_ENGINE_TARGET_HANDLES)
	 * puts tripwire handles in the fields after SetupResources saved DXVK's views. Restoring those would drop the handles.
	 */
	void RefreshDepthBackups(TerrainBlending& a_singleton)
	{
		using RenderGraph::Engine::Tripwire::Unwrap;
		auto renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
		auto& mainDepth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		auto& zPrepassCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];
		if (mainDepth.depthSRV && Unwrap(mainDepth.depthSRV) == Unwrap(a_singleton.depthSRVBackup))
			a_singleton.depthSRVBackup = REX::W32::AsReal(mainDepth.depthSRV);
		if (zPrepassCopy.depthSRV && Unwrap(zPrepassCopy.depthSRV) == Unwrap(a_singleton.prepassSRVBackup))
			a_singleton.prepassSRVBackup = REX::W32::AsReal(zPrepassCopy.depthSRV);
	}
}

void TerrainBlending::SetupResources()
{
	auto& depthStencils = CS_ENGINE_READ(Renderer, Other, globals::game::renderer)->GetDepthStencilData().depthStencils;
	auto& mainDepth = depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto& zPrepassCopy = depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];

	D3D11_TEXTURE2D_DESC texDesc;
	REX::W32::AsReal(mainDepth.texture)->GetDesc(&texDesc);
	ORGTerrainBlending::Get().MakeTerrainDepth(texDesc);

	depthSRVBackup = REX::W32::AsReal(mainDepth.depthSRV);
	prepassSRVBackup = REX::W32::AsReal(zPrepassCopy.depthSRV);

	ORGTerrainBlending::Get().Setup();
}

ID3D11ShaderResourceView* TerrainBlending::GetBlendedDepthSRV(bool a_16bit) const
{
	return ORGTerrainBlending::Get().BlendedDepthSRV(a_16bit);
}

void TerrainBlending::PostPostLoad()
{
	Diagnostics::Capture::RegisterSnapshot("terrain-blending.json", Diagnostics::Capture::Thread::Render, Diagnostics::Capture::Moment::StartAndEnd,
		[](std::string_view) { return globals::features::terrainBlending.DescribeState(); });
}

std::string TerrainBlending::DescribeState() const
{
	const auto& graph = ORGTerrainBlending::Get();
	const auto& extendedMaterials = globals::features::extendedMaterials;
	json j;
	j["enabledThisFrame"] = FrameEnabled();
	j["blendsDepth"] = BlendsDepth();
	// The terrain virtual texture replaces the depth blend.
	j["terrainVT"] = { { "used", useTerrainVT }, { "active", extendedMaterials.loaded && extendedMaterials.TerrainVTActive() } };
	j["onGraph"] = graph.IsActive();
	j["graphHoldsBlend"] = graph.IsActive() && graph.Holds();
	j["eye"] = { eyePosition.x, eyePosition.y, eyePosition.z };
	return j.dump(1);
}

void TerrainBlending::DataLoaded()
{
	auto bEnableLandFade = CS_ENGINE_READ(Ini, Other, RE::GetINISetting("bEnableLandFade:Display"));
	bEnableLandFade->data.b = false;
}

void TerrainBlending::AroundDepthPass(void (*a_render)(bool, bool), bool a1, bool a2)
{
	const GpuFrameTimer::Section gpuSection("Depth prepass");
	auto& depthStencils = CS_ENGINE_READ(Renderer, CapturePoint, globals::game::renderer)->GetDepthStencilData().depthStencils;
	auto& mainDepth = depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	auto& zPrepassCopy = depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];
	auto& graph = ORGTerrainBlending::Get();

	RefreshDepthBackups(*this);
	eyePosition = Util::GetEyePosition();
	const auto& extendedMaterials = globals::features::extendedMaterials;
	// The blend stops in the revision whose readers take the engine's depth instead.
	useTerrainVT = ORGTerrainBlending::AdoptPages(extendedMaterials.loaded && extendedMaterials.TerrainVTActive());
	// While off too, so the first enable's revision has the inputs for the blend's client.
	graph.Observe();

	const bool blends = globals::shaderCache->IsEnabled() && BlendsDepth();
	if (blends)
		graph.BeforeDepth();
	auto* const blendedDepth = blends ? GetBlendedDepthSRV() : nullptr;
	mainDepth.depthSRV = REX::W32::AsW32(blends ? blendedDepth : depthSRVBackup);
	zPrepassCopy.depthSRV = REX::W32::AsW32(blends ? blendedDepth : prepassSRVBackup);

	{
		ZoneScopedN("Terrain Depth - Game Render");
		a_render(a1, a2);
	}

	if (blends) {
		ZoneScopedN("Terrain Blending - Blend Prepass Depths");
		CS_GPU_ZONE(globals::state->tracyCtx, "Terrain Blending - Blend Prepass Depths");
		graph.Blend();
	}
}

void TerrainBlending::RestoreDepthTable()
{
	RefreshDepthBackups(*this);
	auto& depthStencils = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetDepthStencilData().depthStencils;
	depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].depthSRV = REX::W32::AsW32(depthSRVBackup);
	depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV = REX::W32::AsW32(prepassSRVBackup);
}
#undef I18N_KEY_PREFIX
