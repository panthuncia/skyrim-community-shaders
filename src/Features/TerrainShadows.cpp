#include "TerrainShadows.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Publication.h"

#include <bit>
#include <cctype>
#include <ranges>

#include "Diagnostics/Capture/Helpers.h"
#include "I18n/I18n.h"
#include "TerrainHeightMap.h"
#include "TerrainShadows/TerrainShadowsPasses.h"
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

#define I18N_KEY_PREFIX "feature.terrain_shadows."

namespace
{
	void RequestTimeJumpSynchronization()
	{
		Util::RequestTimeJumpTransition();
	}

	class TimeJumpEventHandler :
	    public RE::BSTEventSink<RE::TESWaitStopEvent>,
	    public RE::BSTEventSink<RE::TESSleepStopEvent>,
	    public RE::BSTEventSink<RE::TESFastTravelEndEvent>,
	    public RE::BSTEventSink<RE::BGSActorCellEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::TESWaitStopEvent*, RE::BSTEventSource<RE::TESWaitStopEvent>*) override
		{
			RequestTimeJumpSynchronization();
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESSleepStopEvent*, RE::BSTEventSource<RE::TESSleepStopEvent>*) override
		{
			RequestTimeJumpSynchronization();
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESFastTravelEndEvent*, RE::BSTEventSource<RE::TESFastTravelEndEvent>*) override
		{
			RequestTimeJumpSynchronization();
			return RE::BSEventNotifyControl::kContinue;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::BGSActorCellEvent* a_event, RE::BSTEventSource<RE::BGSActorCellEvent>*) override
		{
			if (!a_event || a_event->flags != RE::BGSActorCellEvent::CellFlag::kLeave)
				return RE::BSEventNotifyControl::kContinue;

			const auto cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_event->cellID);
			if (cell && cell->IsInteriorCell())
				RequestTimeJumpSynchronization();
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	struct ConsoleCommandHook
	{
		static bool IsGameHourSetCommand(std::string_view a_command) noexcept
		{
			auto consumeToken = [&](std::string_view a_token) {
				while (!a_command.empty() && std::isspace(static_cast<unsigned char>(a_command.front())))
					a_command.remove_prefix(1);

				const auto tokenEnd = a_command.find_first_of(" \t\r\n");
				const auto token = a_command.substr(0, tokenEnd);
				if (!std::ranges::equal(token, a_token, [](char a_lhs, char a_rhs) {
						return std::tolower(static_cast<unsigned char>(a_lhs)) == std::tolower(static_cast<unsigned char>(a_rhs));
					})) {
					return false;
				}

				a_command.remove_prefix(token.size());
				return true;
			};

			if (!consumeToken("set") || !consumeToken("gamehour") || !consumeToken("to"))
				return false;

			while (!a_command.empty() && std::isspace(static_cast<unsigned char>(a_command.front())))
				a_command.remove_prefix(1);
			return !a_command.empty();
		}

		static void thunk(RE::FxDelegateArgs* a_args)
		{
			bool changesGameHour = false;
			if (a_args && a_args->GetArgCount() > 0) {
				const auto& commandValue = (*a_args)[0];
				if (commandValue.IsString()) {
					const auto command = commandValue.GetString();
					changesGameHour = command && IsGameHourSetCommand(command);
				}
			}

			func(a_args);
			if (changesGameHour)
				RequestTimeJumpSynchronization();
		}

		static void Install()
		{
			stl::detour_thunk<ConsoleCommandHook>(REL::RelocationID(50157, 51084));
			logger::info("[Terrain Shadows] Installed console time-change hook");
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct PapyrusSetGlobalValueHook
	{
		static void thunk(RE::BSScript::IVirtualMachine* a_vm, RE::VMStackID a_stackID, RE::TESGlobal* a_global, float a_value)
		{
			const auto calendar = CS_ENGINE_READ(Calendar, CapturePoint, globals::game::calendar);
			const bool changesGameHour = calendar && a_global == calendar->gameHour;
			const float previousValue = changesGameHour ? a_global->value : 0.0f;

			func(a_vm, a_stackID, a_global, a_value);
			if (changesGameHour && a_global->value != previousValue)
				RequestTimeJumpSynchronization();
		}

		static void Install()
		{
			stl::detour_thunk<PapyrusSetGlobalValueHook>(REL::RelocationID(55352, 55923));
			logger::info("[Terrain Shadows] Installed Papyrus GameHour change hook");
		}

		static inline REL::Relocation<decltype(thunk)> func;
	};
}

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TerrainShadows::Settings,
	EnableTerrainShadow)

TerrainShadows::TerrainShadows()
{
	settings.EnableTerrainShadow.Bind(CS::SettingRegistry::Declare("TerrainShadows.EnableTerrainShadow"));
}

void TerrainShadows::Capture(Snapshot::Builder& a_builder)
{
	if (!globals::features::terrainShadows.loaded)
		return;
	Block block{};
	const auto* tes = CS_ENGINE_READ(TES, CapturePoint, globals::game::tes);
	// Heightmaps are keyed by the worldspace that provides the land data.
	if (const auto* worldspace = Util::GetLandDataWorldspace(tes ? tes->GetRuntimeData2().worldSpace : nullptr))
		block.landWorldspace = worldspace->GetFormEditorID();
	if (const auto* shaderManager = CS_ENGINE_READ(ShaderManagerState, CapturePoint, globals::game::smState))
		if (auto* shadowSceneNode = shaderManager->shadowSceneNode[0])
			if (const auto& sunLight = shadowSceneNode->GetRuntimeData().sunLight; sunLight && sunLight->light)
				if (auto* dirLight = skyrim_cast<RE::NiDirectionalLight*>(sunLight->light.get())) {
					block.sunLight = true;
					block.sunLightDirection = dirLight->GetWorldDirection();
				}
	a_builder.Set(std::move(block));
}

void TerrainShadows::PostPostLoad()
{
	Snapshot::RegisterCapture(&TerrainShadows::Capture);
	Diagnostics::Capture::RegisterSnapshot("terrain-shadows.json", Diagnostics::Capture::Thread::Render, Diagnostics::Capture::Moment::StartAndEnd,
		[](std::string_view) { return globals::features::terrainShadows.DescribeState(); });
	ConsoleCommandHook::Install();
	PapyrusSetGlobalValueHook::Install();
}

std::string TerrainShadows::DescribeState() const
{
	const auto& heightMap = *globals::terrainHeightMap;
	const auto* cached = heightMap.GetCached();
	const auto* frame = Snapshot::CurrentBlock<Block>();
	json j;
	j["enabled"] = settings.EnableTerrainShadow.Get();
	j["worldspace"] = frame ? frame->landWorldspace : "";
	j["sunLight"] = frame && frame->sunLight;
	if (frame)
		j["sunLightDirection"] = { frame->sunLightDirection.x, frame->sunLightDirection.y, frame->sunLightDirection.z };
	j["heightmap"] = { { "anyFound", !heightMap.Empty() }, { "foundForWorldspace", frame && heightMap.Contains(frame->landWorldspace) }, { "ready", heightMap.IsReady() },
		{ "cachedFor", cached ? cached->worldspace : "" }, { "loadFailed", cached && cached->loadFailed }, { "size", { heightMap.GetWidth(), heightMap.GetHeight() } },
		{ "loads", heightMap.GetLoadGeneration() } };
	j["needsPrecompute"] = needRefresh;
	j["needsFullRefresh"] = TerrainShadowsPasses::Get().NeedsRefresh();
	j["nextStripe"] = shadowUpdateIdx;
	j["timeJump"] = { { "handled", handledTimeJumpRefreshGeneration }, { "asked", Util::GetCompletedCelestialTransitionGeneration() } };
	return j.dump(1);
}

void TerrainShadows::DataLoaded()
{
	const auto eventSourceHolder = RE::ScriptEventSourceHolder::GetSingleton();
	if (!eventSourceHolder) {
		logger::error("[Terrain Shadows] Script event source holder not found");
		return;
	}

	static TimeJumpEventHandler eventHandler;
	if (const auto waitEvents = eventSourceHolder->GetEventSource<RE::TESWaitStopEvent>())
		waitEvents->AddEventSink(&eventHandler);
	if (const auto sleepEvents = eventSourceHolder->GetEventSource<RE::TESSleepStopEvent>())
		sleepEvents->AddEventSink(&eventHandler);
	if (const auto fastTravelEvents = eventSourceHolder->GetEventSource<RE::TESFastTravelEndEvent>())
		fastTravelEvents->AddEventSink(&eventHandler);

	if (const auto player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton()))
		player->AsBGSActorCellEventSource()->AddEventSink(&eventHandler);
	else
		logger::warn("[Terrain Shadows] Player singleton not found");
}

void TerrainShadows::GameLoaded()
{
	Util::RequestGameLoadTransition();
}

void TerrainShadows::LoadSettings(json& o_json)
{
	settings = o_json;
}

void TerrainShadows::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TerrainShadows::DrawSettings()
{
	Util::Checkbox(T(TKEY("enable_terrain_shadow"), "Enable Terrain Shadow"), settings.EnableTerrainShadow);
}

void TerrainShadows::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	std::string curr_worldspace = "N/A";
	std::string curr_worldspace_name = "N/A";
	auto tes = CS_ENGINE_READ(TES, Other, RE::TES::GetSingleton());
	if (tes) {
		auto worldspace = tes->GetRuntimeData2().worldSpace;
		if (worldspace) {
			curr_worldspace = worldspace->GetFormEditorID();
			curr_worldspace_name = worldspace->GetName();
		}
	}
	const auto* i18n = I18n::GetSingleton();
	ImGui::TextUnformatted(i18n->Format(TKEY("debug_current_worldspace"), { { "editor_id", curr_worldspace }, { "name", curr_worldspace_name } }, "Current worldspace: {editor_id} ({name})").c_str());
	ImGui::TextUnformatted(i18n->Format(TKEY("debug_has_height_map"), { { "value", globals::terrainHeightMap->Contains(curr_worldspace) ? T(TKEY("debug_yes"), "yes") : T(TKEY("debug_no"), "no") } }, "Has height map: {value}").c_str());

	ImGui::Separator();

	ImGui::BulletText("shadowUpdateCBData");  // i18n-ignore: struct name
	ImGui::Indent();
	{
		ImGui::TextUnformatted(fmt::format("LightPxDir: ({}, {})", shadowUpdateCBData.LightPxDir.x, shadowUpdateCBData.LightPxDir.y).c_str());     // i18n-ignore: field name
		ImGui::TextUnformatted(fmt::format("LightDeltaZ: ({}, {})", shadowUpdateCBData.LightDeltaZ.x, shadowUpdateCBData.LightDeltaZ.y).c_str());  // i18n-ignore: field name
		ImGui::TextUnformatted(fmt::format("StartPxCoord: {}", shadowUpdateCBData.StartPxCoord).c_str());                                          // i18n-ignore: field name
		ImGui::TextUnformatted(fmt::format("PxSize: ({}, {})", shadowUpdateCBData.PxSize.x, shadowUpdateCBData.PxSize.y).c_str());                 // i18n-ignore: field name
	}
	ImGui::Unindent();
}

void TerrainShadows::SetupResources()
{
	globals::terrainHeightMap->Discover();
	// Set up without a heightmap too: the volumetric lighting declares the shadow height map whenever this feature is loaded.
	TerrainShadowsPasses::Get().Setup();
	if (globals::terrainHeightMap->Empty())
		logger::info("[ORG] Terrain Shadows: no heightmap is installed, so the render graph has nothing to update");
}

bool TerrainShadows::IsHeightMapReady()
{
	return globals::terrainHeightMap->IsReady() && TerrainShadowsPasses::Get().HasHeightmap();
}

bool TerrainShadows::IsShadowMapReady()
{
	// The shadow height map is not the heightmap's until its first refresh ran.
	return loaded && settings.EnableTerrainShadow && IsHeightMapReady() && !needRefresh && !TerrainShadowsPasses::Get().NeedsRefresh();
}

TerrainShadows::PerFrame TerrainShadows::GetCommonBufferData()
{
	auto heightMap = globals::terrainHeightMap;
	bool isHeightmapReady = IsHeightMapReady();

	PerFrame data = {
		.EnableTerrainShadow = IsShadowMapReady(),
	};

	if (isHeightmapReady) {
		// One heightmap step of light descent, so the z blur spans about two texels in xy.
		constexpr float zBlurSteps = 1.0f;
		data.Scale = heightMap->GetScale();
		data.Offset = heightMap->GetOffset();
		// The shadow height map has the heightmap's size.
		data.UVMax = float2{ 1.f, 1.f };
		data.ZRange = heightMap->GetZRange();
		const float stepDescent = -0.5f * (shadowUpdateCBData.LightDeltaZ.x + shadowUpdateCBData.LightDeltaZ.y) * (data.ZRange.y - data.ZRange.x);
		data.ZBlur = stepDescent * zBlurSteps;
	}

	return data;
}

#undef I18N_KEY_PREFIX

bool TerrainShadows::UpdateShadow(bool a_refreshImmediately)
{
	ZoneScoped;

	if (!IsHeightMapReady())
		return false;

	// don't forget to change NTHREADS in shader!
	constexpr uint updateLength = 128u;
	constexpr uint logUpdateLength = std::bit_width(128u) - 1;  // integer log2, https://stackoverflow.com/questions/994593/how-to-do-an-integer-log2-in-c

	// The sun light as the capture found it.
	const auto* frame = Snapshot::CurrentBlock<Block>();
	if (!frame || !frame->sunLight)
		return false;

	const auto& heightMap = *globals::terrainHeightMap;
	const auto* cachedHeightmap = heightMap.GetCached();
	const uint width = heightMap.GetWidth();
	const uint height = heightMap.GetHeight();

	// only update direction at the start of each cycle
	static uint edgePxCoord;
	static int signDir;
	static uint maxUpdates;
	if (a_refreshImmediately)
		shadowUpdateIdx = 0;
	if (shadowUpdateIdx == 0) {
		const auto& worldDirection = frame->sunLightDirection;
		float3 dirLightDir = { worldDirection.x, worldDirection.y, worldDirection.z };
		if (dirLightDir.z > 0)
			dirLightDir = -dirLightDir;

		// in UV
		float3 invScale = cachedHeightmap->pos1 - cachedHeightmap->pos0;
		invScale.z = cachedHeightmap->zRange.y - cachedHeightmap->zRange.x;
		float2 dirLightPxDir = { dirLightDir.x / invScale.x * width, dirLightDir.y / invScale.y * height };
		if (dirLightPxDir.x == 0.f && dirLightPxDir.y == 0.f)
			dirLightPxDir = float2(1.f, 0.f);

		if (abs(dirLightPxDir.x) >= abs(dirLightPxDir.y)) {
			edgePxCoord = dirLightPxDir.x > 0 ? 0 : (width - 1);
			signDir = dirLightPxDir.x > 0 ? 1 : -1;
			dirLightPxDir.y /= abs(dirLightPxDir.x);
			dirLightPxDir.x = static_cast<float>(signDir);
			maxUpdates = (width + updateLength - 1) >> logUpdateLength;
		} else {
			edgePxCoord = dirLightPxDir.y > 0 ? 0 : height - 1;
			signDir = dirLightPxDir.y > 0 ? 1 : -1;
			dirLightPxDir.x /= abs(dirLightPxDir.y);
			dirLightPxDir.y = static_cast<float>(signDir);
			maxUpdates = (height + updateLength - 1) >> logUpdateLength;
		}

		shadowUpdateCBData.LightPxDir = dirLightPxDir;

		// soft shadow angles
		float lenUV = float2{ dirLightDir.x, dirLightDir.y }.Length();
		float dirLightAngle = atan2(-dirLightDir.z, lenUV);
		float shadowSofteningRadiusAngle = RE::NI_PI / 180.f;
		float maxAngle = RE::NI_HALF_PI - 1e-2f;
		float upperAngle = std::clamp(dirLightAngle - shadowSofteningRadiusAngle, 0.f, maxAngle);
		float lowerAngle = std::clamp(dirLightAngle + shadowSofteningRadiusAngle, 0.f, maxAngle);
		float stepLength = float2{ dirLightPxDir.x * invScale.x / width, dirLightPxDir.y * invScale.y / height }.Length();

		shadowUpdateCBData.LightDeltaZ = -(stepLength / invScale.z) * float2{ std::tan(upperAngle), std::tan(lowerAngle) };
	}

	shadowUpdateCBData.PxSize = float2{ 1.f / width, 1.f / height };
	shadowUpdateCBData.PosRange = float2{ cachedHeightmap->pos0.z, cachedHeightmap->pos1.z };
	shadowUpdateCBData.ZRange = cachedHeightmap->zRange;
	shadowUpdateCBData.BlendWeight = a_refreshImmediately ? 1.0f : 0.5f;

	const uint updateCount = a_refreshImmediately ? maxUpdates : 1u;
	const uint groupCount = abs(shadowUpdateCBData.LightPxDir.x) >= abs(shadowUpdateCBData.LightPxDir.y) ? height : width;

	// This frame's stripes, in order. They run at the EarlyPrepass anchor.
	std::vector<ShadowUpdateCB> dispatches;
	dispatches.reserve(updateCount);
	for (uint update = 0; update < updateCount; ++update) {
		shadowUpdateCBData.StartPxCoord = edgePxCoord + signDir * shadowUpdateIdx * updateLength;
		dispatches.push_back(shadowUpdateCBData);
		shadowUpdateIdx = (shadowUpdateIdx + 1) % maxUpdates;
	}
	return TerrainShadowsPasses::Get().Submit(dispatches, groupCount, a_refreshImmediately);
}

void TerrainShadows::EarlyPrepass()
{
	auto heightMap = globals::terrainHeightMap;
	heightMap->LoadForCurrentWorldspace();
	if (heightMap->GetLoadGeneration() != handledHeightMapGeneration) {
		handledHeightMapGeneration = heightMap->GetLoadGeneration();
		shadowUpdateIdx = 0;
		needRefresh = true;
	}

	const auto requestedRefreshGeneration = Util::GetCompletedCelestialTransitionGeneration();
	const bool timeJumpRefresh = requestedRefreshGeneration != handledTimeJumpRefreshGeneration;
	if (!settings.EnableTerrainShadow)
		return;

	// The render graph asks for refreshes until one ran with the new heightmap's client (its revision is adopted a few frames later).
	const bool refreshImmediately = needRefresh || timeJumpRefresh || TerrainShadowsPasses::Get().NeedsRefresh();
	needRefresh = false;

	if (UpdateShadow(refreshImmediately) && timeJumpRefresh)
		handledTimeJumpRefreshGeneration = requestedRefreshGeneration;
}
