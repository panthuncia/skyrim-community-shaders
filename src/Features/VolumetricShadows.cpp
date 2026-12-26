#include "VolumetricShadows.h"

#include "Globals.h"
#include "I18n/I18n.h"
#include "State.h"
#include "Utils/DebugSection.h"
#include "Utils/NativeHooks.h"
#include "Utils/UI.h"
#include "VolumetricShadows/VolumetricShadowsPasses.h"

#define I18N_KEY_PREFIX "feature.volumetric_shadows."

namespace
{
	/**
	 * @brief The engine's focus target limit (AE 0x14332a47c, SE 0x1431d0f9c). A CRT initializer copies iNumFocusShadow:Display here
	 * before WinMain, so the INI Setting itself is never read again. The focus target loop (AE 36589, SE 35583, from
	 * Main::SetupSunAndSky on the game thread) clears the targets each frame and adds at most this many. With none, every focus
	 * shadow reader sees a zero target count: the engine's shadow selection,
	 * and Drawcall Limit Fix's and the ports' focus views, maps and mask bits, which read the same count.
	 */
	std::uint32_t& FocusTargetLimit()
	{
		static REL::Relocation<std::uint32_t*> limit{ REL::RelocationID(527699, 414621) };
		return *limit.get();
	}

	/** @brief The focus targets the loop added this frame (AE 0x14332a498, SE 0x1431d0fb8). */
	std::uint32_t FocusTargetCount()
	{
		static REL::Relocation<std::uint32_t*> count{ REL::RelocationID(527703, 414625) };
		return std::atomic_ref<std::uint32_t>(*count.get()).load(std::memory_order_relaxed);
	}
}

void VolumetricShadows::SetupResources()
{
	VolumetricShadowsPasses::Get().Setup();
}

void VolumetricShadows::OnShadowMaskDraw(ID3D11ShaderResourceView* a_shadowMap)
{
	sharedShadowMapWritten = a_shadowMap && globals::state->HasDirectionalShadows();
	if (sharedShadowMapWritten)
		VolumetricShadowsPasses::Get().CheckShadowMaskInput(a_shadowMap);
}

void VolumetricShadows::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	ImGui::Text(T(TKEY("focus_targets"), "Focus shadow targets: %u"), FocusTargetCount());
}

void VolumetricShadows::DrawSettings()
{
	if (ImGui::Checkbox(T(TKEY("focus_shadows"), "Focus Shadows"), &settings.FocusShadows))
		ApplyFocusShadows();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("focus_shadows_tooltip"),
							  "Gives the player and nearby actors their own high-resolution shadow maps, so their shadows stay sharp.\n"
							  "When off, they cast shadows from the regular shadow maps only. Applies immediately."));
	}
}

void VolumetricShadows::LoadSettings(json& o_json)
{
	settings = {};
	if (o_json.is_object())
		if (const auto it = o_json.find("FocusShadows"); it != o_json.end() && it->is_boolean())
			settings.FocusShadows = it->get<bool>();
	ApplyFocusShadows();
}

void VolumetricShadows::SaveSettings(json& o_json)
{
	o_json["FocusShadows"] = settings.FocusShadows;
}

void VolumetricShadows::RestoreDefaultSettings()
{
	settings = {};
	ApplyFocusShadows();
}

void VolumetricShadows::DataLoaded()
{
	engineFocusLimit = FocusTargetLimit();
	logger::info("[VolumetricShadows] engine focus target limit {}, focus shadows {}", *engineFocusLimit, settings.FocusShadows ? "on" : "off");
	ApplyFocusShadows();
}

void VolumetricShadows::ApplyFocusShadows() const
{
	if (!engineFocusLimit)
		return;
	// The game thread reads the limit once a frame; a 32-bit store is all it can see change.
	std::atomic_ref<std::uint32_t>(FocusTargetLimit()).store(settings.FocusShadows ? *engineFocusLimit : 0u, std::memory_order_relaxed);
}

struct CreateDepthStencil_VolumetricLighting
{
	static void thunk(RE::BSGraphics::Renderer* This, uint32_t a_target, RE::BSGraphics::DepthStencilTargetProperties* a_properties)
	{
		NativeHooks::Fired<CreateDepthStencil_VolumetricLighting>();
		RE::BSGraphics::DepthStencilTargetProperties properties = *a_properties;
		a_properties->height = 1024;
		a_properties->width = 1024;
		func(This, a_target, &properties);
	}
	static inline REL::Relocation<decltype(thunk)> func;
};

void VolumetricShadows::EarlyPrepass()
{
	VolumetricShadowsPasses::Get().UpdateImports();
}

void VolumetricShadows::PostPostLoad()
{
	stl::write_thunk_call<CreateDepthStencil_VolumetricLighting>(REL::RelocationID(100458, 107175).address() + REL::Relocate(0x9DC, 0x9DC));
	NativeHooks::Reached<CreateDepthStencil_VolumetricLighting>();
}

bool VolumetricShadows::HasShaderDefine(RE::BSShader::Type)
{
	return true;
}

#undef I18N_KEY_PREFIX
