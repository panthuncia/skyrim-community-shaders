// Particle lights: effect particles whose texture has a config in Data\ParticleLights become point lights.
// This file loads those configs and adds the particles' lights to the light buffer each frame, next to the scene's lights.
// Drawcall Limit Fix follows the sprites, and their lights come from its newest block (SpriteLights.h).
// It is kept apart from LightLimitFix.cpp so the clustered light code stays readable.

#include "Features/LightLimitFix.h"

#include "Features/Effects11.h"
#include "Features/LightLimitFix/SpriteLights.h"
#include "Features/LinearLighting.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/PresentationTrack.h"
#include "Snapshot/ShadowCameras.h"
#include "Utils/ColorSpace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <numbers>

namespace
{
	std::optional<std::string> GetLowercaseStem(const char* a_path)
	{
		std::filesystem::path p(a_path);
		auto stem = p.stem().string();
		if (stem.empty())
			return std::nullopt;
		std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return stem;
	}

	std::atomic<const LLFSprites::Source*> spriteSource{ nullptr };
}

void LLFSprites::SetSource(const Source& a_source)
{
	static Source source;
	source = a_source;
	spriteSource.store(&source, std::memory_order_release);
}

const LightLimitFix::ParticleLightConfig* LightLimitFix::ParticleLightConfigStore::Find(std::string_view a_texturePath) const
{
	if (const auto folder = a_texturePath.find_last_of("\\/"); folder != std::string_view::npos)
		a_texturePath.remove_prefix(folder + 1);
	// A leading dot starts a name, as in std::filesystem's stem.
	if (const auto dot = a_texturePath.find_last_of('.'); dot != std::string_view::npos && dot != 0)
		a_texturePath = a_texturePath.substr(0, dot);
	if (a_texturePath.empty())
		return nullptr;
	std::string stem(a_texturePath);
	std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	const auto it = configs.find(stem);
	return it != configs.end() ? &it->second : nullptr;
}

void LightLimitFix::ParticleLightConfigStore::Load()
{
	configs.clear();

	configs["default"] = ParticleLightConfig{};
	logger::info("[LLF] Particle lights config conflict policy: first-win");

	if (std::filesystem::exists("Data\\ParticleLights")) {
		logger::info("[LLF] Loading particle lights configs");

		auto iniFiles = clib_util::distribution::get_configs("Data\\ParticleLights", "", ".ini");
		std::sort(iniFiles.begin(), iniFiles.end());

		if (iniFiles.empty()) {
			logger::warn("[LLF] No .ini files in Data\\ParticleLights");
			return;
		}

		logger::info("[LLF] {} matching inis found", iniFiles.size());

		for (auto& path : iniFiles) {
			logger::info("[LLF] loading ini: {}", path);

			CSimpleIniA ini;
			ini.SetUnicode();
			ini.SetMultiKey();

			if (const auto rc = ini.LoadFile(path.c_str()); rc < 0) {
				logger::error("\t\t[LLF] couldn't read INI");
				continue;
			}

			ParticleLightConfig data{};
			data.cull = ini.GetBoolValue("Light", "Cull", false);

			const auto filename = GetLowercaseStem(path.c_str());
			if (!filename)
				continue;

			if (configs.contains(*filename)) {
				logger::warn("[LLF] Duplicate config '{}'; keeping first, ignoring {}", *filename, path);
				continue;
			}

			logger::debug("[LLF] Inserting {}", *filename);
			configs.emplace(*filename, data);
		}
	}
}

void LightLimitFix::AddParticleLight(const ResolvedParticleLight& a_light, eastl::vector<LightData>& a_lightsData)
{
	if (a_lightsData.size() >= MAX_LIGHTS)
		return;

	LightData light{};
	constexpr float invPI = 1.f / std::numbers::pi_v<float>;
	light.color.x = a_light.color.red;
	light.color.y = a_light.color.green;
	light.color.z = a_light.color.blue;

	auto& effects11 = globals::features::effects11;
	if (effects11.enableEffect)
		effects11.OverridePointLightColor(light.color);

	light.color *= invPI * a_light.color.alpha;

	light.radius = a_light.radius * 0.5f;

	light.lightFlags.set(LightFlags::Simple);
	SetLightPosition(light, a_light.position);

	float distance = (light.positionWS.data.x * light.positionWS.data.x) +
	                 (light.positionWS.data.y * light.positionWS.data.y) +
	                 (light.positionWS.data.z * light.positionWS.data.z) -
	                 (light.radius * light.radius);

	light.fade = GetLightLODDimmer(distance);
	if ((light.color.x + light.color.y + light.color.z) * light.fade > 1e-4 && light.radius > 1e-4) {
		light.invRadius = 1.f / light.radius;
		a_lightsData.push_back(light);
		particleLightCount++;
	}
}

void LightLimitFix::AddParticleLightsToBuffer(eastl::vector<LightData>& a_lightsData)
{
	namespace Clocks = Snapshot::PresentationClock;
	particleLightCount = 0;
	if (!settings.EnableParticleLights)
		return;
	// The newest complete block. A render that repeats a snapshot finds the same one and blends on; one that comes after several
	// updates finds the last of them.
	const auto* source = spriteSource.load(std::memory_order_acquire);
	const auto block = source ? source->newest() : nullptr;
	if (!block)
		return;

	// The sprites' positions, blended to the render's presentation time as the scene's lights are (LLFDetail::SyncLightTrack).
	static Snapshot::PresentationTrack track;
	const auto keyOf = [](const LLFSprites::Light& a_light) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a_light.geometry)); };
	const auto& view = Snapshot::FrameCamera::View();
	bool blend = false;
	if (Clocks::Available() && Snapshot::FrameCamera::Owned()) {
		track.BeginRender(Clocks::Current());
		blend = Clocks::Current().enabled;
		if (blend && track.BeginFeed(block->id + 1)) {
			for (const auto& light : block->lights)
				track.Feed(keyOf(light), static_cast<Clocks::Clock>(light.clock), block->times[light.clock], light.position);
			track.EndFeed();
		}
	}

	DCLF::ShadowCameras::Planes planes{};
	if (view.valid) {
		RE::NiTransform world;
		world.rotate = view.rotation;
		world.translate = view.position;
		world.scale = 1.0f;
		DCLF::ShadowCameras::FrustumPlanes(view.frustum, world, planes);
	}

	const auto& linearLighting = globals::features::linearLighting;
	const bool linear = linearLighting.IsLinearLightingActive();
	for (const auto& sprite : block->lights) {
		std::array<float, 3> place = sprite.position;
		if (std::array<float, 3> drawn{}; blend && track.Evaluate(keyOf(sprite), drawn))
			place = drawn;

		ResolvedParticleLight resolved;
		resolved.radius = sprite.radius;
		if (sprite.turn && view.valid) {
			const auto turned = source->turned(sprite.turn, place, view.rotation, view.position);
			place = { turned[0], turned[1], turned[2] };
			resolved.radius = turned[3];
		}
		resolved.position = { place[0], place[1], place[2] };

		// A light whose sphere is out of the drawn view lights nothing in it, and would only take a place from one that does.
		const float centre[3]{ place[0], place[1], place[2] };
		if (planes.mask && !DCLF::ShadowCameras::SphereInside(centre, resolved.radius * 0.5f, planes))
			continue;

		auto tint = linear ? sprite.tint.linear : sprite.tint.encoded;
		if (linear && sprite.tint.tinted && linearLighting.IsACEScgActive())
			Util::ColorSpace::SRGBGamutToAP1(tint.data());
		const auto base = linearLighting.SRGBToWorking(RE::NiColor{ sprite.baseColour[0], sprite.baseColour[1], sprite.baseColour[2] });
		const auto emittance = linearLighting.SRGBToWorking(RE::NiColor{ sprite.emittance[0], sprite.emittance[1], sprite.emittance[2] });
		resolved.color = {
			tint[0] * base.red * sprite.baseScale * emittance.red,
			tint[1] * base.green * sprite.baseScale * emittance.green,
			tint[2] * base.blue * sprite.baseScale * emittance.blue,
			sprite.tint.alpha
		};
		AddParticleLight(resolved, a_lightsData);
	}
}
