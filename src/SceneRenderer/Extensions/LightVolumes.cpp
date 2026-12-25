// The light volumes' entry and sink.

// Internal.h first, because volk must precede every Vulkan header in the translation unit.
#include "SceneRenderer/Extensions/LightVolumes.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "SceneRenderer/Render/Internal.h"
#include "SceneRenderer/Settings/Switches.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace SceneRenderer::Api
{
	void LightVolumeSink::Put(const LightVolume& a_volume)
	{
		auto& volume = out.emplace_back();
		volume.masks[0] = a_volume.masks[0];
		volume.masks[1] = a_volume.masks[1];
		volume.maskBit = a_volume.maskBit;
		volume.affectsLand = a_volume.affectsLand ? 1u : 0u;
		std::memcpy(volume.sphere, a_volume.sphere, sizeof(volume.sphere));
		std::memcpy(volume.planes, a_volume.planes, sizeof(volume.planes));
		volume.portalContext = a_volume.portalContext;
		volume.padding[0] = volume.padding[1] = volume.padding[2] = 0;
	}
}

namespace SceneRenderer::Extensions
{
	static_assert(sizeof(Api::LightVolume::sphere) == sizeof(Draws::GpuShadowVolume::sphere) &&
				  sizeof(Api::LightVolume::planes) == sizeof(Draws::GpuShadowVolume::planes));

	namespace
	{
		// Written only during InstallFeatures, before DCLF's threads exist. Read-only after.
		LightVolumesEntry resolvedVolumes;
		bool (*viewMediumOn)() = nullptr;
		std::atomic<bool> leanEnabled{ true };

		/** @brief CS_DCLF_LEAN, or its default: NVIDIA's cards. */
		bool LeanSwitch()
		{
			static const bool wanted = [] {
				constexpr std::uint32_t kNvidia = 0x10DE;
				const auto& value = SwitchValue(Switch::Lean);
				return value.empty() ? RenderGraphRuntime::VendorId() == kNvidia : value != "0";
			}();
			return wanted;
		}
	}

	void ResolveLightVolumes(const Api::LightVolumesContribution& a_registered)
	{
		static bool once = false;
		if (std::exchange(once, true))
			::RenderGraph::Fatal("Drawcall Limit Fix", "the light volumes were resolved twice");
		if (a_registered.name.empty())
			return;
		// A table needs both: whether it is read, and what fills it.
		if (!a_registered.pointLightsActive != !a_registered.pointLights)
			::RenderGraph::Fatal("Drawcall Limit Fix", fmt::format("{}'s point lights need both pointLightsActive and pointLights", a_registered.name));
		resolvedVolumes = { true, std::string(a_registered.name), a_registered.landscapeFlags, a_registered.sample, a_registered.leanSpheres, a_registered.dryFrame, a_registered.pointLightsActive, a_registered.pointLights };
	}

	const LightVolumesEntry& LightVolumes() { return resolvedVolumes; }

	void SampleLightVolumes(Api::LightVolumeSink& a_sink)
	{
		if (resolvedVolumes.sample)
			resolvedVolumes.sample(a_sink);
	}

	void ResolveViewMedium(const Api::ViewMediumContribution& a_registered) { viewMediumOn = a_registered.on; }

	bool LeanDrawsWanted() { return LeanSwitch() && resolvedVolumes.leanSpheres && resolvedVolumes.dryFrame && !PointLightsActive(); }

	bool LeanForwardWanted() { return LeanSwitch() && viewMediumOn; }

	bool LeanForwardNow() { return LeanForwardWanted() && leanEnabled.load(std::memory_order_relaxed) && viewMediumOn(); }

	void EnableLeanDraws(bool a_on) { leanEnabled.store(a_on, std::memory_order_relaxed); }

	std::optional<std::uint32_t> SampleLeanSpheres(Api::LightSphere* a_out, std::uint32_t a_capacity)
	{
		if (!LeanDrawsWanted() || !leanEnabled.load(std::memory_order_relaxed))
			return std::nullopt;
		return resolvedVolumes.leanSpheres(a_out, a_capacity);
	}

	bool DryFrame() { return LeanDrawsWanted() && leanEnabled.load(std::memory_order_relaxed) && resolvedVolumes.dryFrame(); }

	bool PointLightsActive()
	{
		return resolvedVolumes.pointLightsActive && resolvedVolumes.pointLightsActive();
	}

	std::uint32_t SamplePointLights(Api::PointLight* a_out, std::uint32_t a_capacity)
	{
		return resolvedVolumes.pointLights ? std::min(resolvedVolumes.pointLights(a_out, a_capacity), a_capacity) : 0u;
	}
}
