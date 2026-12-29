#include "TestHarness.h"
#include "SceneRenderer/Settings/Toggles.h"
#include "Snapshot/EngineReads.h"
#include "Testing/Testing.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"
#include "Utils/Zones.h"

#include "Features/DrawcallLimitFix/Diagnostics/PlayerParity.h"
#include "Features/DrawcallLimitFix/Diagnostics/Scene/FrameAudit.h"
#include "Globals.h"
#include "SceneRenderer/Extensions/MaterialWrites.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Readback/Readbacks.h"
#include "SceneRenderer/Render/Resources/Helpers.h"
#include "SceneRenderer/Render/Snapshot/ViewBatches.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/SceneSet.h"
#include "SceneRenderer/Settings/Switches.h"

#include "EnginePorts/Textures/TextureFeedback.h"
#include "Features/DrawcallLimitFix/Features/TextureStreaming/TextureStreaming.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "State.h"
#include "TextureStreaming/Streamer.h"

#include <optional>
#include <string>
#include <vector>

namespace DCLF
{
	namespace
	{
		/** @brief What follows a_prefix in a null-terminated command, or null when it starts otherwise. */
		const char* ArgumentOf(std::string_view a_command, std::string_view a_prefix)
		{
			return a_command.starts_with(a_prefix) ? a_command.data() + a_prefix.size() : nullptr;
		}

		std::uint32_t CountOf(const char* a_text) { return static_cast<std::uint32_t>(std::strtoul(a_text, nullptr, 10)); }

		void QueueOnMainThread(std::function<void()> a_task)
		{
			if (auto* tasks = SKSE::GetTaskInterface())
				tasks->AddTask(std::move(a_task));
		}

		/** @brief On the main thread: a_act on the references near the player, until it returned true for a_wanted of them. */
		void ForReferencesNearPlayer(std::uint32_t a_wanted, std::function<bool(RE::TESObjectREFR&)> a_act)
		{
			QueueOnMainThread([a_wanted, act = std::move(a_act)] {
				auto* tes = CS_ENGINE_READ(TES, Other, RE::TES::GetSingleton());
				auto* player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
				if (!tes || !player)
					return;
				std::uint32_t done = 0;
				tes->ForEachReferenceInRange(player, 4096.0f, [&](RE::TESObjectREFR* a_reference) {
					if (!a_reference || a_reference == player || !act(*a_reference))
						return RE::BSContainer::ForEachResult::kContinue;
					return ++done < a_wanted ? RE::BSContainer::ForEachResult::kContinue : RE::BSContainer::ForEachResult::kStop;
				});
			});
		}

		void EditStreaming(const std::function<void(TextureStreaming::Settings&)>& a_edit)
		{
			auto settings = TextureStreaming::GetSettings();
			a_edit(settings);
			TextureStreaming::SetSettings(settings);
		}

		// Texture streaming commands. tex-stats, tex-force=<top or -1>, tex-distance and tex-feedback=<0|1>, tex-budget=<MiB, 0 for driver>,
		// tex-offset=<mips> and tex-dump=<name> to texture-<name>.tsv.
		bool RunTextureStreamingCommand(const std::string& a_command)
		{
			if (a_command == "dclf:tex-stats") {
				const auto stats = TextureStreaming::GetStats();
				logger::info("[TextureStreaming] {} textures ({} with windows, {} pinned), {} MiB resident, {} MiB wanted, of {} MiB; {} windows built ({} upgrades, {} downgrades, {} under pressure asked), {} MiB read, {} notes, {} feedback reports ({} finer than distance), {} failed, {} left to the engine",
					stats.textures, stats.withWindow, stats.pinned, stats.residentBytes >> 20, stats.wantedBytes >> 20, stats.fullBytes >> 20, stats.windowsBuilt, stats.upgrades, stats.downgrades, stats.pressureDowngrades,
					stats.bytesRead >> 20, stats.noted, stats.feedbackReported, stats.feedbackFiner, stats.loadFailures, stats.passedThrough);
				logger::info("[TextureStreaming] target {} of budget {} MiB (card {}, driver {}): {} used, {} of it in system memory, {} not windows ({} outside ORG's allocator), {} allowed for windows, {} wanted, {} of that on screen; pulled back {:.2f} mips by distance, {:.2f} on screen; {} textures on screen coarser than asked for",
					stats.targetBytes >> 20, stats.budgetBytes >> 20, stats.cardBytes >> 20, stats.driverBudgetBytes >> 20, stats.usedBytes >> 20, stats.overflowBytes >> 20, stats.otherBytes >> 20, stats.outsideBytes >> 20, stats.allowanceBytes >> 20, stats.wantedBytes >> 20, stats.visibleBytes >> 20, stats.distancePullback, stats.visiblePullback, stats.behind);
				const auto readback = TextureFeedback::TakeReadbackStats();
				logger::info("[TextureStreaming] feedback readback since the last report: {} copies read, {:.1f} frames old on average when read, {} at most", readback.reads,
					readback.reads ? double(readback.ageFrames) / double(readback.reads) : 0.0, readback.maxAge);
				logger::info("[TextureStreaming] left to the engine: {} loads, {} of them failed", stats.passedThrough, stats.engineFailures);
				logger::info("[TextureStreaming] builds: {} first windows (read {} ms, create {} ms in all), {} later (read {} ms, create {} ms in all)", stats.baseBuilds, stats.baseReadMicroseconds / 1000,
					stats.baseCreateMicroseconds / 1000, stats.otherBuilds, stats.otherReadMicroseconds / 1000, stats.otherCreateMicroseconds / 1000);
				logger::info("[TextureStreaming] render graph windows: {} made, {} of them installed by a lane, the others in {} frames", stats.graphWindows, stats.graphWindowsOnLane, stats.graphInstallFrames);
				return true;
			}
			if (const auto* top = ArgumentOf(a_command, "dclf:tex-force=")) {
				TextureStreaming::ForceTop(std::atoi(top));
				return true;
			}
			if (a_command == "dclf:tex-dump" || a_command.starts_with("dclf:tex-dump=")) {
				const auto name = a_command.size() > 14 ? a_command.substr(14) : std::string("dump");
				if (const auto directory = SKSE::log::log_directory())
					TextureStreaming::RequestDump(*directory / std::format("texture-{}.tsv", name));
				Features::Streaming::ReportBindings();
				return true;
			}
			if (const auto* mips = ArgumentOf(a_command, "dclf:tex-offset=")) {
				EditStreaming([&](auto& a_settings) { a_settings.visibleOffset = static_cast<float>(std::atof(mips)); });
				return true;
			}
			if (const auto* megabytes = ArgumentOf(a_command, "dclf:tex-budget=")) {
				EditStreaming([&](auto& a_settings) { a_settings.budgetMB = static_cast<std::uint32_t>(std::atoi(megabytes)); });
				return true;
			}
			const bool distance = a_command.starts_with("dclf:tex-distance=");
			if (distance || a_command.starts_with("dclf:tex-feedback=")) {
				EditStreaming([&](auto& a_settings) { (distance ? a_settings.distance : a_settings.feedback) = a_command.back() != '0'; });
				return true;
			}
			return false;
		}

		/** @brief Runs one "dclf:<name>=<arg>" line. Returns false with a_error set for an unknown name. A bad argument is logged and ignored. */
		bool RunDclfCommand(const std::string& command, SceneRenderer::ToggleSet& a_toggles, std::string& a_error)
		{
			// Timing runs find their phases in the Tracy capture by this zone.
			DCLF_ZONE("CS.DCLF.TestCommand");
			ZoneText(command.data(), command.size());
			// "dclf:compat=0|1" toggles the compatibility monitor. "dclf:compat-report" writes its report.
			if (command == "dclf:compat=0" || command == "dclf:compat=1") {
				Diagnostics::PlayerParity::Request(command == "dclf:compat=1");
				return true;
			}
			// "dclf:fade-track=1|0" starts or stops the fade track, "dclf:fade-track=report" logs its counts (Readbacks.h, FadeTrack).
			if (command == "dclf:fade-track=1" || command == "dclf:fade-track=0") {
				Draws::FadeTrack::Enable(command.back() == '1');
				return true;
			}
			if (command == "dclf:fade-track=report") {
				Draws::FadeTrack::Report();
				return true;
			}
			if (command == "dclf:compat-report") {
				if (const auto directory = SKSE::log::log_directory())
					logger::info("[DCLF] test command: compatibility report {}",
						Diagnostics::PlayerParity::WriteReport(*directory / fmt::format("CommunityShaders-DCLF-Compat-{}.txt", Util::FileStamp())));
				return true;
			}
			// "dclf:foreign-write=<n>" fakes another plugin's write for the monitor to find: it stores the alpha threshold of up to n nearby
			// geometries straight into the property, where no hook sees it.
			if (const auto* count = ArgumentOf(command, "dclf:foreign-write=")) {
				ForReferencesNearPlayer(CountOf(count), [](RE::TESObjectREFR& a_reference) {
					auto* root = a_reference.Get3D();
					bool written = false;
					if (root)
						RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
							auto* alpha = a_geometry->GetGeometryRuntimeData().alphaProperty.get();
							if (!alpha)
								return RE::BSVisit::BSVisitControl::kContinue;
							alpha->alphaThreshold = static_cast<std::uint8_t>(alpha->alphaThreshold ^ 1);
							const auto* file = a_reference.GetFile(0);
							logger::info("[DCLF] test command: foreign write, alpha threshold of '{}' under reference {:08X} ({}) now {}", a_geometry->name.c_str(),
								a_reference.GetFormID(), file ? file->GetFilename() : "created in game", alpha->alphaThreshold);
							written = true;
							return RE::BSVisit::BSVisitControl::kStop;
						});
					return written;
				});
				return true;
			}
			// "dclf:reset3d=<n>" rebuilds the 3D of n nearby actors, so their old skeletons, skins and worn weapons are released while
			// DCLF may still keep geometry from them. For CS_DCLF_LIFETIME_CHECK.
			if (const auto* count = ArgumentOf(command, "dclf:reset3d=")) {
				ForReferencesNearPlayer(CountOf(count), [](RE::TESObjectREFR& a_reference) {
					auto* actor = a_reference.As<RE::Actor>();
					if (!actor || !actor->Get3D())
						return false;
					actor->DoReset3D(false);
					logger::info("[DCLF] test command: reset 3D of actor {:08X}", actor->GetFormID());
					return true;
				});
				return true;
			}
			// "dclf:actor-alpha=<alpha>:<n>" sets the alpha of n nearby actors, as a script's SetAlpha does.
			if (const auto* argument = ArgumentOf(command, "dclf:actor-alpha=")) {
				char* end = nullptr;
				const float alpha = std::strtof(argument, &end);
				ForReferencesNearPlayer(*end == ':' ? CountOf(end + 1) : 1u, [alpha](RE::TESObjectREFR& a_reference) {
					auto* actor = a_reference.As<RE::Actor>();
					if (!actor || !actor->Get3D())
						return false;
					actor->SetAlpha(alpha);
					logger::info("[DCLF] test command: alpha {:.2f} on actor {:08X}", alpha, actor->GetFormID());
					return true;
				});
				return true;
			}
			// "dclf:script-fade=disable:<n>" disables the n nearest static references with a fade node through Papyrus Disable's
			// implementation with a fade (SE 56037 / AE 56491); "dclf:script-fade=enable" enables them through Papyrus Enable's
			// (SE 56038 / AE 56492), which resets the 3D's LOD type of 9 inline, and logs each root's type after it.
			if (const auto* what = ArgumentOf(command, "dclf:script-fade=")) {
				const auto* count = ArgumentOf(what, "disable:");
				if (!count && std::string_view(what) != "enable") {
					logger::warn("[DCLF] test command {}: expected disable:<n> or enable", command);
					return true;
				}
				QueueOnMainThread([disable = count != nullptr, wanted = count ? CountOf(count) : 0u] {
					using Impl = bool (*)(RE::TESObjectREFR*, bool, bool, void*, std::uint32_t);
					static REL::Relocation<Impl> disableImpl{ REL::RelocationID(56037, 56491) };
					static REL::Relocation<Impl> enableImpl{ REL::RelocationID(56038, 56492) };
					static std::vector<RE::ObjectRefHandle> faded;
					const auto typeOf = [](RE::TESObjectREFR* a_reference) {
						auto* root = a_reference ? a_reference->Get3D() : nullptr;
						auto* fade = root ? root->AsFadeNode() : nullptr;
						return fade ? static_cast<int>(*reinterpret_cast<const std::uint8_t*>(reinterpret_cast<const std::byte*>(fade) + 0x153) & 0xF) : -1;
					};
					if (!disable) {
						for (const auto& handle : faded)
							if (const auto reference = handle.get()) {
								enableImpl(reference.get(), true, false, nullptr, 0);
								logger::info("[DCLF] test command: script enable of {:08X}, LOD type now {}", reference->GetFormID(), typeOf(reference.get()));
							}
						faded.clear();
						return;
					}
					auto* tes = CS_ENGINE_READ(TES, Other, RE::TES::GetSingleton());
					auto* player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
					if (!tes || !player)
						return;
					std::vector<std::pair<float, RE::TESObjectREFR*>> candidates;
					tes->ForEachReferenceInRange(player, 1500.0f, [&](RE::TESObjectREFR* a_reference) {
						if (a_reference && a_reference != player && !a_reference->IsDisabled() && !a_reference->As<RE::Actor>() && typeOf(a_reference) >= 0)
							candidates.emplace_back(a_reference->GetPosition().GetSquaredDistance(player->GetPosition()), a_reference);
						return RE::BSContainer::ForEachResult::kContinue;
					});
					std::ranges::sort(candidates, {}, &std::pair<float, RE::TESObjectREFR*>::first);
					for (std::size_t i = 0; i < candidates.size() && faded.size() < wanted; ++i) {
						auto* reference = candidates[i].second;
						disableImpl(reference, true, false, nullptr, 0);
						faded.push_back(reference->GetHandle());
						logger::info("[DCLF] test command: script disable with a fade of {:08X}, LOD type now {}", reference->GetFormID(), typeOf(reference));
					}
				});
				return true;
			}
			// "dclf:player-dump=<label>" logs every geometry of the player's third-person 3D, with its material and its phases in the DCLF set.
			if (const auto* name = ArgumentOf(command, "dclf:player-dump=")) {
				QueueOnMainThread([label = std::string(name)] {
					auto* player = CS_ENGINE_READ(Player, Other, RE::PlayerCharacter::GetSingleton());
					auto* root = player ? player->Get3D(false) : nullptr;
					if (!root)
						return;
					const auto set = Scene::FrameView::Get().FrameClaims();
					std::uint32_t count = 0;
					RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
						const auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
						const auto* lighting = property ? netimmerse_cast<const RE::BSLightingShaderProperty*>(property) : nullptr;
						const auto* material = lighting ? static_cast<const RE::BSLightingShaderMaterialBase*>(lighting->material) : nullptr;
						const auto* diffuse = material ? material->diffuseTexture.get() : nullptr;
						bool hidden = false;
						for (const RE::NiAVObject* o = a_geometry; o; o = o->parent)
							hidden = hidden || o->GetFlags().any(RE::NiAVObject::Flag::kHidden);
						const auto pending = set ? set->pending.find(a_geometry) : decltype(set->pending.end()){};
						logger::info("[DCLF] player dump {}: '{}' type {} {}{} flags {:016X} material {} feature {} refraction {:.2f} diffuse {} (renderer {}) phases {:02X} pending {:02X}{}",
							label, a_geometry->name.c_str() ? a_geometry->name.c_str() : "", static_cast<int>(a_geometry->GetType().get()),
							property ? property->GetRTTI()->GetName() : "no property", lighting && lighting->effectData ? " with effect data" : "",
							property ? property->flags.underlying() : 0ull, static_cast<const void*>(material), material ? static_cast<int>(material->GetFeature()) : -1,
							material ? material->refractionPower : 0.0f, static_cast<const void*>(diffuse),
							diffuse && static_cast<const RE::NiSourceTexture*>(diffuse)->rendererTexture ? "yes" : "no",
							set ? set->PhasesOf(a_geometry) : 0, set && pending != set->pending.end() ? pending->second : 0, hidden ? ", hidden" : "");
						++count;
						return RE::BSVisit::BSVisitControl::kContinue;
					});
					logger::info("[DCLF] player dump {}: {} geometries", label, count);
				});
				return true;
			}
			// "dclf:slot-table=<name>" writes the object slots by name into the run folder, as a capture's end/slots.txt.
			if (const auto* name = ArgumentOf(command, "dclf:slot-table=")) {
				QueueOnMainThread([path = ::Testing::RunDirectory() / (std::string(name) + ".txt"), tables = Scene::FrameView::Get().AcceptedTables()] {
					if (!tables || !Util::FileHelpers::WriteFileAtomically(path, Diagnostics::SlotTableText(*tables), "slot table"))
						logger::error("[DCLF] slot table: could not write {}", path.string());
				});
				return true;
			}
			// "dclf:shadow-min-texels=<texels>" sets the sun cascades' size cull, 0 for off.
			if (const auto* texels = ArgumentOf(command, "dclf:shadow-min-texels=")) {
				SceneRenderer::Draws::shadowMinTexels.store(std::strtof(texels, nullptr), std::memory_order_relaxed);
				return true;
			}
			// "dclf:cull=off|frustum|occlusion" sets GPU culling's live mode.
			if (const auto* mode = ArgumentOf(command, "dclf:cull=")) {
				const std::string_view value = mode;
				a_toggles.cullMode = value == "occlusion" ? SceneRenderer::CullMode::Occlusion : value == "frustum" ? SceneRenderer::CullMode::Frustum :
				                                                                                                      SceneRenderer::CullMode::Off;
				return true;
			}
			// "dclf:pipeline=auto|gpu|cpu" applies with the revision that carries it.
			if (const auto* name = ArgumentOf(command, "dclf:pipeline=")) {
				if (const auto pipeline = SceneRenderer::PipelineOf(name))
					a_toggles.pipeline = *pipeline;
				else
					a_error = fmt::format("{}: not a pipeline (auto, gpu, cpu)", command);
				return true;
			}
			// "dclf:cpu-batch=<lanes>" applies from the next snapshot.
			if (const auto* lanes = ArgumentOf(command, "dclf:cpu-batch=")) {
				SceneRenderer::Draws::SetBatchLanes(CountOf(lanes));
				return true;
			}
			if (RunTextureStreamingCommand(command))
				return true;
			// "dclf:<toggle name>=<0|1>" sets a live toggle as the menu does.
			const auto equals = command.find('=');
			const auto name = command.substr(5, equals == std::string::npos ? std::string::npos : equals - 5);
			if (name != SceneRenderer::kPlainSnowSparkleName) {
				a_error = fmt::format("no DCLF command or toggle named '{}'", name);
				return false;
			}
			a_toggles.plainSnowSparkle = equals != std::string::npos && command.substr(equals + 1) != "0";
			return true;
		}
	}

	void RegisterTestCommands()
	{
		Testing::RegisterCommandPrefix("dclf:", [](const std::string& a_name, const std::string& a_arg, std::string& a_error) {
			// Committing an unchanged set is no event, so commands that are no toggle do nothing here.
			auto toggles = SceneRenderer::Toggles::Get().Requested();
			const bool ran = RunDclfCommand(a_arg.empty() ? a_name : a_name + "=" + a_arg, toggles, a_error);
			SceneRenderer::Toggles::Get().Commit(toggles, "cs-test");
			return ran;
		});
		// Until frames draw under the requested toggles.
		Testing::RegisterWait("settled", [] {
			if (globals::state->IsFeatureDisabled("DrawcallLimitFix"))
				return true;
			const auto& requested = SceneRenderer::Toggles::Get().Requested();
			return SceneRenderer::Toggles::Get().Frame() == requested &&
			       SceneRenderer::Draws::GraphBuiltForCpu() == SceneRenderer::Draws::CpuPipelineForCell(requested, SceneRenderer::Draws::AttachedGraphConditions().interior);
		});
		Testing::RegisterExitReport([] {
			const auto moves = SceneRenderer::Extensions::TransformMoveStats();
			logger::info("[DCLF] transform moves at exit: {} spilled (allocated past the queue), {} dropped on a full queue", moves.spilled, moves.dropped);
		});
	}
}
