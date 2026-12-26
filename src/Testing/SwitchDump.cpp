// The switch dump: the switch table and DCLF's features' switches, with the columns only cs-test reads.
#include "Testing/SwitchDump.h"

#include "Feature.h"
#include "SceneRenderer/Api/Settings.h"
#include "Testing/Internal.h"
#include "Utils/SwitchTable.h"
#include "Utils/Switches.h"

#include <algorithm>
#include <fstream>

namespace Testing
{
	namespace
	{
		/** @brief The values a switch takes, for cs-test's typed keys. Bool is "1" or "0". */
		enum class Type : std::uint8_t
		{
			String,
			Bool,
			Int,
			Enum,
		};
		using enum Type;

		/** @brief What cs-test knows of a switch beside its row in the switch table. */
		struct Columns
		{
			std::string_view name;
			std::string_view key;           // cs-test's typed config key (<table>.<name>), or empty: configs set it in [env]
			Type type = Type::String;
			std::string_view defaultValue;  // the text it acts as when unset, or empty
			std::string_view choices;       // an Enum's values, separated by '|'
		};

		// In the switch table's order (checked below). A switch without a row here is a string with no key and no default. After a change
		// here or in the switch table, regenerate cs-test's schema from the dump.
		constexpr Columns kColumns[] = {
			{ .name = "BASICRHI_KEPT_LIST_CHECK", .key = "org.kept_list_check", .type = Int, .defaultValue = "0" },
			{ .name = "BASICRHI_LIST_LIFETIME", .key = "org.list_lifetime", .type = Int, .defaultValue = "0" },
			{ .name = "BASICRHI_LOCAL_BUDGET_MIB", .key = "org.local_budget_mib", .type = Int, .defaultValue = "0" },
			{ .name = "BASICRHI_UNBOUND_HEAPS_CHECK", .key = "org.unbound_heaps_check", .type = Int, .defaultValue = "0" },
			{ .name = "CS_AMD_GPU_CAPTURE", .type = Enum, .defaultValue = "off", .choices = "off|profile|memory|crash" },
			{ .name = "CS_CAPTURE_BUDGET_MB", .defaultValue = "512" },
			{ .name = "CS_CAPTURE_POSES", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF", .key = "dclf.enabled", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_COLD_REFRACTION_MS", .key = "dclf.cold_refraction_ms", .type = Int, .defaultValue = "0" },
			{ .name = "CS_DCLF_COVERAGE_STRICT", .key = "dclf.coverage_strict", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_CULL", .key = "dclf.cull", .type = Enum, .defaultValue = "occlusion", .choices = "off|frustum|occlusion" },
			{ .name = "CS_DCLF_FOLIAGE_CHECK", .key = "dclf.foliage_check", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_FOLIAGE_VISBUF", .key = "dclf.foliage_visbuf", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_HIDDEN_SWEEP", .key = "dclf.hidden_sweep", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_LIFETIME_CHECK", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_LOADED_CAPTURE", .key = "dclf.loaded_capture", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_LOADED_CHECK", .key = "dclf.loaded_check", .type = Int, .defaultValue = "0" },
			{ .name = "CS_DCLF_MESH_DAMAGE", .key = "dclf.mesh_damage", .type = Enum, .defaultValue = "off", .choices = "off|index|vertex" },
			{ .name = "CS_DCLF_MIRROR_STRICT", .key = "dclf.mirror_strict", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_PARITY", .key = "dclf.parity", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_PASS_STATS", .key = "dclf.pass_stats", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_PIPELINE_PRECOMPILE", .key = "dclf.pipeline_precompile", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_PIPELINE_RESIDENCY", .key = "dclf.pipeline_residency", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_PLAIN_SNOW_SPARKLE", .key = "dclf.plain_snow_sparkle", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_PLAYER_PARITY", .key = "dclf.player_parity", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_PROFILE", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_PROGRAM_MANIFEST", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_PUBLISH_TIMES", .key = "dclf.publish_times", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_RELEASE_GUARD", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_RESIDENCY_TRACE", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_SHADOW_EVENTS", .type = Int, .defaultValue = "0" },
			{ .name = "CS_DCLF_SHADOW_SKIN_AUDIT", .key = "dclf.shadow_skin_audit", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_SHADOW_TRACE", .key = "dclf.shadow_trace", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_SITE_STATS", .type = Bool },
			{ .name = "CS_DCLF_STATS", .key = "dclf.stats", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_DCLF_SUN_REUSE", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DCLF_TREE_CHECK", .key = "dclf.tree_check", .type = Int, .defaultValue = "0" },
			{ .name = "CS_DCLF_VALUE_CHECK", .key = "dclf.value_check", .type = Int, .defaultValue = "0" },
			{ .name = "CS_DCLF_WATER_STAGE", .key = "dclf.water_stage", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_DISABLE_FEATURES", .key = "cs.disable_features" },
			{ .name = "CS_ENGINE_JOBS", .key = "cs.engine_jobs", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_ENGINE_ZONES", .type = Bool },
			{ .name = "CS_FOREIGN_DRAWS", .key = "cs.foreign_draws", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_GPU_COUNTERS_RANGES", .key = "cs.gpu_counters_ranges" },
			{ .name = "CS_GPU_COUNTERS_SAMPLES", .key = "cs.gpu_counters_samples", .type = Int },
			{ .name = "CS_GPU_COUNTERS_START_FRAME", .key = "cs.gpu_counters_start_frame", .type = Int },
			{ .name = "CS_GPU_EVENT_TIMERS", .key = "cs.gpu_event_timers", .type = Int },
			{ .name = "CS_GRASS_COLLISION_STATS", .type = Bool },
			{ .name = "CS_HANG_FENCE_KICK", .key = "cs.hang_fence_kick", .type = Bool },
			{ .name = "CS_HANG_WATCHDOG", .key = "cs.hang_watchdog", .type = Int },
			{ .name = "CS_HAVOK_PROBES", .key = "cs.havok_probes", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_HAVOK_TIMING", .key = "cs.havok_timing", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_HAVOK_WATCH", .key = "cs.havok_watch", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_HOLDERS_STRESS", .key = "cs.holders_stress", .type = Int, .defaultValue = "0" },
			{ .name = "CS_INTEL_GPU_CAPTURE", .type = Bool },
			{ .name = "CS_LIGHTING_DXC_ARGS", .key = "" },
			{ .name = "CS_LOD_COVERAGE", .key = "cs.lod_coverage", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_MIRROR_OBSERVE_LIVE", .key = "cs.mirror_observe_live", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_MOTION_INTERP", .key = "cs.motion_interp", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_NATIVE_INACTIVE_PACE", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_NATIVE_MOVE_END_WAIT", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_NATIVE_PRESENT_HOOKS", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_NVPERF_SAMPLES", .type = Int },
			{ .name = "CS_NVPERF_START_FRAME", .type = Int },
			{ .name = "CS_ORG_ALIAS_LOG", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_ASYNC_COMPUTE", .key = "org.async_compute", .type = Bool },
			{ .name = "CS_ORG_BINK_SHOT", .key = "org.bink_shot" },
			{ .name = "CS_ORG_BUFFER_CENSUS", .key = "org.buffer_census", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_D3D12_SIMULATE", .type = Enum, .defaultValue = "off", .choices = "off|win10|win10-old" },
			{ .name = "CS_ORG_DEFRAG", .key = "org.defrag", .type = Bool },
			{ .name = "CS_ORG_DEVICE_GENERATED", .key = "org.device_generated", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_ORG_DROP_COMMIT_TEST", .type = Int, .defaultValue = "0" },
			{ .name = "CS_ORG_ENGINE_CENSUS_TAP", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_ORG_ENGINE_CONSTANTS_LOG_FRAMES", .type = Int },
			{ .name = "CS_ORG_ENGINE_DRAW_TAP", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_LATE_RECORD_STRICT", .key = "org.late_record_strict", .type = Bool },
			{ .name = "CS_ORG_MISMATCH_FATAL", .key = "org.mismatch_fatal" },
			{ .name = "CS_ORG_NATIVE_BACKEND", .key = "org.backend", .type = Enum, .defaultValue = "vulkan", .choices = "vulkan|d3d12" },
			{ .name = "CS_ORG_NATIVE_DEBUG_LABELS", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_NATIVE_LOCKSTEP", .key = "org.lockstep", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_NATIVE_VALIDATION", .key = "org.validation", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_PASS_STATISTICS", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_ORG_PIPELINE_CACHE", .key = "org.pipeline_cache", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_ORG_RAW_ACCESS_CHECK", .key = "org.raw_access_check", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_RECORDING_TIMESTAMPS", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_SHUFFLE_PASSES", .key = "org.shuffle_passes" },
			{ .name = "CS_ORG_TRIPWIRE_LOG", .key = "org.tripwire_log", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_TRIPWIRE_LOG_INTERVAL", .key = "org.tripwire_log_interval", .type = Int },
			{ .name = "CS_ORG_TRIPWIRE_SELFTEST", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_TRIPWIRE_WATCH_ALL", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_ORG_VK_QUEUES", .key = "org.vk_queues", .type = Int, .defaultValue = "0" },
			{ .name = "CS_ORG_VK_RESOURCE_HEAP", .key = "org.vk_resource_heap", .type = Int, .defaultValue = "0" },
			{ .name = "CS_PAGE_HEAP_READS", .key = "cs.page_heap_reads" },
			{ .name = "CS_PHYSSKY_CLOUDMAPS_REPEAT", .key = "cs.physsky_cloudmaps_repeat", .type = Int, .defaultValue = "0" },
			{ .name = "CS_POSE_WATCH", .key = "cs.pose_watch", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_REFERENCES_MAP_LOCK", .key = "cs.references_map_lock" },
			{ .name = "CS_REFLEX_REPORT", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_REF_WATCH", .key = "cs.ref_watch", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_SIDE_TEXTURES", .key = "cs.side_textures", .type = Bool, .defaultValue = "1" },
			{ .name = "CS_SIMD_LEVEL", .key = "cs.simd_level", .type = Enum, .choices = "scalar|sse|avx|avx2|avx512" },
			{ .name = "CS_SIM_LANE", .key = "cs.sim_lane", .type = Enum, .choices = "off|decoupled" },
			{ .name = "CS_SIM_LANE_PROBE", .key = "cs.sim_lane_probe", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_SIM_LANE_RATE", .key = "cs.sim_lane_rate", .type = Int },
			{ .name = "CS_SIM_LANE_WATCH", .key = "cs.sim_lane_watch", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_SIM_LIST_WATCH", .key = "cs.sim_list_watch", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_SNAPSHOT_CADENCE", .key = "snapshot.cadence" },
			{ .name = "CS_SNAPSHOT_DETECT", .key = "cs.snapshot_detect", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_STALL_PROBE", .key = "cs.stall_probe", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_STREAMLINE_DLSS", .type = Bool },
			{ .name = "CS_TEST_CHAIN_HOOK", .key = "cs.test_chain_hook", .type = Bool, .defaultValue = "0" },
			{ .name = "CS_TEST_CONTENTS_RENDERDOC", .type = Bool },
			{ .name = "CS_TEST_MENU_UNDERLAY", .type = Bool },
			{ .name = "CS_TEST_PIN_COMPOSITE_SIZE", .type = Bool },
			{ .name = "CS_TEST_RAY_PROBE_SKIP_ANCHOR", .type = Bool },
			{ .name = "CS_TEST_UNFOCUSED", .type = Bool },
			{ .name = "CS_TEST_UPDATE_JITTER", .key = "cs.test_update_jitter", .type = String },
			{ .name = "CS_TEX_CENSUS", .type = Bool },
			{ .name = "CS_UPSCALE_UNFOCUSED", .type = Bool },
			{ .name = "CS_VRAM_BUDGET_MIB", .key = "cs.vram_budget_mib", .type = Int, .defaultValue = "0" },
			{ .name = "CS_WINDOW_BACKGROUND", .type = Bool },
			{ .name = "DXVK_DEBUG", .key = "dxvk.debug" },
			{ .name = "DXVK_FILTER_DEVICE_NAME", .key = "dxvk.filter_device_name" },
			{ .name = "DXVK_PIPELINE_STATS", .type = Bool },
			{ .name = "ORG_ALIAS_CLASS_HEAPS", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_BLOCK_REPORT", .key = "org.block_report", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_FRAME_PLACEMENT", .key = "org.frame_placement", .type = Bool, .defaultValue = "1" },
			{ .name = "ORG_FRAME_PLACEMENT_EXCLUDE", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_FRAME_PLACEMENT_EXCLUDE_MODE", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_FRAME_PLACEMENT_LOG", .key = "org.frame_placement_log", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_FRAME_PLACEMENT_PAD", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_GPU_LEDGER", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_GPU_LEDGER_FATAL", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_GPU_LEDGER_HANDLES", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_GPU_LEDGER_HISTORY", .type = Int, .defaultValue = "64" },
			{ .name = "ORG_GPU_LEDGER_SELFTEST", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_GPU_LEDGER_STRICT_CREATE", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_INLINE_KEEP", .key = "org.inline_keep", .type = Bool, .defaultValue = "1" },
			{ .name = "ORG_INLINE_RECORD_TIMING", .key = "org.inline_record_timing", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_LATCH_OWNER_CHECK", .key = "org.latch_owner_check", .type = Int },
			{ .name = "ORG_LATCH_WRITE_CHECK", .key = "org.latch_write_check", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_LIFETIME_CHECK", .key = "org.lifetime_check", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_MEMCHECK", .key = "org.memcheck", .type = Enum, .defaultValue = "0", .choices = "0|guards|content" },
			{ .name = "ORG_MEMCHECK_EXCLUDE", .key = "org.memcheck_exclude" },
			{ .name = "ORG_MEMCHECK_FRAMES", .key = "org.memcheck_frames" },
			{ .name = "ORG_MEMCHECK_GUARD", .key = "org.memcheck_guard", .type = Int, .defaultValue = "4096" },
			{ .name = "ORG_MEMCHECK_RESOURCES", .key = "org.memcheck_resources" },
			{ .name = "ORG_MEMCHECK_SELFTEST", .key = "org.memcheck_selftest", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_MEMCHECK_STOP", .key = "org.memcheck_stop", .type = Enum, .defaultValue = "collect", .choices = "collect|first|break" },
			{ .name = "ORG_MEMCHECK_STRICT", .key = "org.memcheck_strict", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_NV_STABLE_SLOTS", .key = "org.nv_stable_slots", .type = Bool, .defaultValue = "1" },
			{ .name = "ORG_RELOCATION_OVERLAP_CHECK", .key = "org.relocation_overlap_check", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_RELOCATION_POISON", .key = "org.relocation_poison", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_RELOCATION_STRESS", .key = "org.relocation_stress", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_RELOCATION_STRESS_FRAMES", .key = "org.relocation_stress_frames", .type = Int, .defaultValue = "0" },
			{ .name = "ORG_RELOCATION_STRESS_SEED", .key = "org.relocation_stress_seed", .type = Int },
			{ .name = "ORG_STAGED_REVISION_DIAG", .key = "org.staged_revision_diag", .type = Bool, .defaultValue = "0" },
			{ .name = "ORG_UPDATE_PROFILE", .key = "org.update_profile", .type = Int, .defaultValue = "0" },
			{ .name = "SARP_D3D12_GPU_VALIDATION", .type = Bool },
			{ .name = "VK_LOADER_LAYERS_DISABLE", .key = "vk.loader_layers_disable" },
		};

		static_assert([] {
			std::size_t row = 0;
			for (const auto& columns : kColumns) {
				while (row < std::size(SwitchRegistry::kSwitches) && SwitchRegistry::kSwitches[row].name != columns.name)
					++row;
				if (row++ == std::size(SwitchRegistry::kSwitches))
					return false;
			}
			return true;
		}(), "every row names a switch of the switch table, in its order, each once");
		static_assert([] {
			for (const auto& columns : kColumns)
				if ((columns.type == Type::Enum) != !columns.choices.empty())
					return false;
			return true;
		}(), "an Enum row has choices, and only an Enum row");

		std::string_view Family(std::string_view a_name)
		{
			if (a_name.starts_with("CS_DCLF"))
				return "dclf";
			if (a_name.starts_with("CS_ORG") || a_name.starts_with("ORG_"))
				return "org";
			if (a_name.starts_with("BASICRHI_") || a_name.starts_with("SARP_"))
				return "basicrhi";
			if (a_name.starts_with("DXVK_"))
				return "dxvk";
			if (a_name.starts_with("VK_"))
				return "vk";
			return "cs";
		}

		std::string_view TypeName(Type a_type)
		{
			switch (a_type) {
			case Type::Bool:
				return "bool";
			case Type::Int:
				return "int";
			case Type::Enum:
				return "enum";
			default:
				return "string";
			}
		}
	}

	void DumpSwitchesIfAsked()
	{
		if (::Switches::Value("CS_TEST_LIST_SWITCHES") != "1")
			return;
		const auto path = ::Switches::Directory() / "CommunityShaders-Switches.json";
		auto choices = [](std::string_view a_text) {
			json list = json::array();
			for (std::size_t start = 0; start < a_text.size();) {
				const auto end = std::min(a_text.find('|', start), a_text.size());
				list.push_back(std::string(a_text.substr(start, end - start)));
				start = end + 1;
			}
			return list;
		};
		std::vector<json> rows;
		for (const auto& row : SwitchRegistry::kSwitches) {
			const auto* found = std::ranges::find(kColumns, row.name, &Columns::name);
			const Columns columns = found != std::end(kColumns) ? *found : Columns{};
			rows.push_back({ { "name", std::string(row.name) }, { "key", std::string(columns.key) }, { "type", std::string(TypeName(columns.type)) },
				{ "default", std::string(columns.defaultValue) }, { "choices", choices(columns.choices) }, { "kind", std::string(SwitchRegistry::KindName(row.kind)) },
				{ "family", std::string(Family(row.name)) }, { "description", std::string(row.description) } });
		}
		// A feature's switch has no key. One on by default is a bool, and so is one whose text starts "1:", which 1 turns on.
		SceneRenderer::Api::ForEachFeatureSwitch([&](std::string_view a_name, std::string_view a_kind, bool a_defaultOn, std::string_view a_description) {
			const bool offByDefault = !a_defaultOn && a_description.starts_with("1:");
			rows.push_back({ { "name", std::string(a_name) }, { "key", "" }, { "type", a_defaultOn || offByDefault ? "bool" : "string" },
				{ "default", a_defaultOn ? "1" : offByDefault ? "0" : "" }, { "choices", json::array() }, { "kind", std::string(a_kind) }, { "family", "dclf" },
				{ "description", std::string(a_description) } });
		});
		std::ranges::sort(rows, {}, [](const json& a_row) { return a_row["name"].get<std::string>(); });
		std::vector<std::string> features;
		for (auto* feature : ::Feature::GetFeatureList())
			features.push_back(feature->GetShortName());
		std::ranges::sort(features);
		std::vector<std::string> prefixes(std::begin(SwitchRegistry::kPrefixes), std::end(SwitchRegistry::kPrefixes));
		const json document{ { "version", 2 }, { "dclf_complete", SceneRenderer::Api::FeatureSwitchesRegistered() }, { "prefixes", prefixes }, { "features", features }, { "switches", rows } };
		const auto temporary = std::filesystem::path(path).concat(".tmp");
		{
			std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
			file << document.dump(1, '\t');
		}
		std::error_code error;
		std::filesystem::rename(temporary, path, error);
		const auto reason = fmt::format("CS_TEST_LIST_SWITCHES: {} switches written to {}{}", rows.size(), path.string(), error ? " (rename failed)" : "");
		logger::info("[TEST] {}; exiting", reason);
		// In a test run the outcome is written first, so cs-test can make the dump (configs/list-switches.toml).
		Finish(error ? "failed" : "passed", reason, 0u);
		spdlog::apply_all([](const std::shared_ptr<spdlog::logger>& a_logger) { a_logger->flush(); });
		::TerminateProcess(::GetCurrentProcess(), 0);
	}
}
