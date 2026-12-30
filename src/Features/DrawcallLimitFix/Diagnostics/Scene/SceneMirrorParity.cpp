// The game half captures a slice of tracked objects live, and the next pass compares it with the mirror after its events. A differing
// field is "evented" when an event without values named the object since its last capture, "late" when the next batch names it, and
// "missed" when nothing does: no hook sees its writer.

#if !defined(CS_NO_DCLF_DIAGNOSTICS)

#	include "SceneObservers.h"
#	include "SceneRenderer/EngineAccess/SceneClock.h"
#	include "Utils/Zones.h"

#	include <ORGModuleServices/Async/LatestSlot.h>

#	include "Features/DrawcallLimitFix/Diagnostics/PlayerParity.h"
#	include "Features/DrawcallLimitFix/Diagnostics/Scene/SceneView.h"
#	include "Features/DrawcallLimitFix/SceneRendererNames.h"
#	include "SceneRenderer/Extensions/Registry.h"
#	include "SceneRenderer/Extensions/Views.h"
#	include "SceneRenderer/Observe/Hooks.h"
#	include "SceneRenderer/Observe/Observation.h"
#	include "SceneRenderer/Scene/Coordinator/Internal.h"

#	include <fmt/ranges.h>

#	include <numeric>

namespace DCLF::Diagnostics
{
	namespace
	{
		using V = SceneView;

		/** @brief A slice for the game half to capture. It drops the held geometries. */
		struct MirrorProbeRequest
		{
			std::vector<RE::NiPointer<RE::BSGeometry>> geometries;
		};

		/** @brief A slice captured live, with each record's owning reference form ID, 0 above any reference's root. */
		struct MirrorProbe
		{
			SceneCapture::Records records;
			ankerl::unordered_dense::map<const void*, std::uint32_t> owners;
			// Sorted. The engine hides and shows these nodes around views within a frame, so their hidden bit is not compared.
			std::vector<const void*> frameLocalHidden;
			std::size_t left = 0;  // the slice's geometries the time budget left out
		};

		/** @brief The coordinator's, but for what passes to and from the game half. */
		struct MirrorParityState
		{
			// The next slice's position and the frame it was asked in, then what events named: in this pass, and since the last check.
			std::size_t probeCursor = 0;
			std::uint32_t probeFrame = ~0u;
			std::unique_ptr<MirrorProbe> batchProbe, probe;
			SceneMirror::KeySet passKeys, eventKeys;
			SceneMirror::FieldMap eventFields;
			// To the game half, one slice at a time, and back.
			RenderGraph::Frame::EventQueue<std::shared_ptr<MirrorProbeRequest>, 16> probeRequests;
			org::async::LatestSlot<MirrorProbe> probePosted;
			std::atomic<bool> probeAsked{ false };
			struct Pending
			{
				std::uint8_t type = 0;
				std::uint32_t fields = 0;
				std::string what;
				std::uint32_t flagBits = 0;  // for a node, the flag bits that differ
				std::uint32_t owner = 0;     // MirrorProbe::owners
			};
			ankerl::unordered_dense::map<std::uintptr_t, Pending> pending;  // by SceneMirror::Key
			// Objects an event named since their last capture. A field differing on one of them has a hook.
			SceneMirror::KeySet named;
			struct Tally
			{
				std::uint64_t probes = 0, checked = 0, absent = 0;
				MirrorCounts evented{}, late{}, missed{};
				std::string firstAbsent, firstMissed, firstEvented;
				// Per type and field, the first missed object. Per node flag bit, how often it differed.
				std::array<std::array<std::string, SceneMirror::kMaxFields>, SceneMirror::kTypes> firstMissedBy;
				std::array<std::uint64_t, 32> flagBitsMissed{}, flagBitsEvented{};
			} tally;
		};

		MirrorParityState& MirrorState()
		{
			static MirrorParityState state;
			return state;
		}

		/** @brief Settles the last probe's pending differences as late or missed first. */
		void Check(const SceneMirror& a_mirror, const MirrorProbe& a_probe)
		{
			auto& m = MirrorState();
			auto& t = m.tally;
			auto& pending = m.pending;
			auto& named = m.named;
			for (auto& [pendingKey, p] : pending) {
				const void* key = reinterpret_cast<const void*>(pendingKey & ~std::uintptr_t(7));
				const auto fields = m.eventFields.find(pendingKey);
				const bool late = m.eventKeys.contains(key) || (fields != m.eventFields.end() && (fields->second & p.fields) == p.fields);
				auto& into = late ? t.late[p.type] : t.missed[p.type];
				for (std::uint32_t f = 0; f < SceneMirror::kMaxFields; ++f)
					if (p.fields & (1u << f)) {
						++into[f];
						if (!late && t.firstMissedBy[p.type][f].empty()) {
							t.firstMissedBy[p.type][f] = p.what;
							// A property or alpha has no name, so name a geometry that uses it.
							if (p.type == 2 || p.type == 3)
								for (const auto& [geometryKey, geometry] : V::mirrorGeometries(a_mirror))
									if (p.type == 2 ? (geometry.property == key || geometry.layerProperty == key) : geometry.alpha == key) {
										const auto* node = a_mirror.Node(geometryKey);
										t.firstMissedBy[p.type][f] += fmt::format(" (geometry {} '{}')", geometryKey, node ? node->name.c_str() : "");
										break;
									}
						}
					}
				if (late)
					continue;
				for (std::uint32_t b = 0; b < 32; ++b)
					t.flagBitsMissed[b] += (p.flagBits >> b) & 1u;
				if (PlayerParity::Active())
					PlayerParity::NoteMissed(key, p.owner, p.type, p.fields, p.what);
				if (t.firstMissed.empty())
					t.firstMissed = std::move(p.what);
			}
			pending.clear();
			++t.probes;
			auto compare = [&](std::uint8_t a_type, const auto& a_live, const auto* a_mirror, auto a_fields, const char* a_name, std::uint32_t a_flagBits) {
				++t.checked;
				if (!a_mirror) {
					if (t.absent++ == 0)
						t.firstAbsent = fmt::format("{} {} '{}'", SceneMirror::kTypeNames[a_type], a_live.key, a_name ? a_name : "");
					return;
				}
				std::uint32_t differ = a_mirror->Differ(a_live);
				if (a_type == 0 && std::ranges::binary_search(a_probe.frameLocalHidden, a_live.key))
					differ &= ~SceneCapture::NodeRecord::kHidden;
				if (!differ)
					return;
				std::string what = fmt::format("{} {} '{}': {}", SceneMirror::kTypeNames[a_type], a_live.key, a_name ? a_name : "", a_fields(differ));
				if constexpr (std::is_same_v<std::decay_t<decltype(a_live)>, SceneCapture::NodeRecord>) {
					if (differ & (SceneCapture::NodeRecord::kFadeNear | SceneCapture::NodeRecord::kFadeFar | SceneCapture::NodeRecord::kFadeType))
						what += fmt::format(" (near {} -> {}, far {} -> {}, type {} -> {}; captured frame {} thread {}, updated frame {}, probed frame {})", a_mirror->fadeNear,
							a_live.fadeNear, a_mirror->fadeFar, a_live.fadeFar, a_mirror->fadeType, a_live.fadeType, a_mirror->capturedFrame, a_mirror->thread,
							a_mirror->updatedFrame, a_live.capturedFrame);
					if (differ & SceneCapture::NodeRecord::kFlags)
						what += fmt::format(" (flags {:#x} -> {:#x})", a_mirror->flags, a_live.flags);
					if (differ & (SceneCapture::NodeRecord::kFadeCurrent | SceneCapture::NodeRecord::kFadeLevel | SceneCapture::NodeRecord::kFadeDoor))
						what += fmt::format(" (current fade {} -> {}, LOD level {} -> {}, screen door {} -> {}; captured frame {} thread {}, updated frame {}, probed frame {})",
							a_mirror->currentFade, a_live.currentFade, a_mirror->fadeLevel, a_live.fadeLevel, a_mirror->fadeDoor, a_live.fadeDoor, a_mirror->capturedFrame,
							a_mirror->thread, a_mirror->updatedFrame, a_live.capturedFrame);
					if (differ & (SceneCapture::NodeRecord::kBody | SceneCapture::NodeRecord::kFade109))
						what += fmt::format(" (body {} -> {}, +0x109 {:#x} -> {:#x}; captured frame {} thread {}, updated frame {})", a_mirror->body, a_live.body, a_mirror->fade109,
							a_live.fade109, a_mirror->capturedFrame, a_mirror->thread, a_mirror->updatedFrame);
				}
				if constexpr (std::is_same_v<std::decay_t<decltype(a_live)>, SceneCapture::AlphaRecord>)
					what += fmt::format(" (flags {:#x} -> {:#x}, threshold {} -> {})", a_mirror->flags, a_live.flags, a_mirror->threshold, a_live.threshold);
				if constexpr (std::is_same_v<std::decay_t<decltype(a_live)>, SceneCapture::PropertyRecord>) {
					const char* writer = a_mirror->writer == 1 ? "a capture" : a_mirror->writer == 2 ? "an update" :
					                                                                                   "?";
					if (differ & SceneCapture::PropertyRecord::kFlags)
						what += fmt::format(" (flags {:#x} -> {:#x}, bits {:#x}; captured frame {} thread {} sequence {}, last written by {} at frame {}; now frame {} sequence {})",
							a_mirror->flags, a_live.flags, a_mirror->flags ^ a_live.flags, a_mirror->capturedFrame, a_mirror->thread, a_mirror->sequence,
							writer,
							a_mirror->writtenFrame, SceneRenderer::SceneClock::Step(),
							SceneCapture::NextSequence());
					if (differ & (SceneCapture::PropertyRecord::kAlphaValue | SceneCapture::PropertyRecord::kProjected | SceneCapture::PropertyRecord::kLandBlend))
						what += fmt::format(" (alpha {} -> {}, projected [{}] -> [{}], land blend [{}] -> [{}]; captured frame {} thread {}, last written by {} at frame {}; now frame {})",
							a_mirror->alpha, a_live.alpha, fmt::join(a_mirror->projected, " "), fmt::join(a_live.projected, " "), fmt::join(a_mirror->landBlend, " "),
							fmt::join(a_live.landBlend, " "), a_mirror->capturedFrame, a_mirror->thread, writer,
							a_mirror->writtenFrame, SceneRenderer::SceneClock::Step());
				}
				if (named.contains(a_live.key)) {
					for (std::uint32_t b = 0; b < 32; ++b)
						t.flagBitsEvented[b] += (a_flagBits >> b) & 1u;
					for (std::uint32_t f = 0; f < SceneMirror::kMaxFields; ++f)
						if (differ & (1u << f))
							++t.evented[a_type][f];
					if (t.firstEvented.empty())
						t.firstEvented = what;
					return;
				}
				auto& p = pending[reinterpret_cast<std::uintptr_t>(a_live.key) | a_type];
				p.type = a_type;
				p.fields |= differ;
				p.flagBits |= a_flagBits;
				if (const auto owner = a_probe.owners.find(a_live.key); owner != a_probe.owners.end())
					p.owner = owner->second;
				if (p.what.empty())
					p.what = what;
			};
			for (const auto& n : a_probe.records.nodes) {
				const auto* mirrored = a_mirror.Node(n.key);
				compare(0, n, mirrored, SceneMirror::Fields<SceneCapture::NodeRecord>, n.name.c_str(), mirrored ? (mirrored->flags ^ n.flags) : 0u);
			}
			for (const auto& g : a_probe.records.geometries) {
				const auto* node = a_mirror.Node(g.key);
				compare(1, g, a_mirror.Geometry(g.key), SceneMirror::Fields<SceneCapture::GeometryRecord>, node ? node->name.c_str() : nullptr, 0u);
			}
			for (const auto& p : a_probe.records.properties)
				compare(2, p, a_mirror.Property(p.key), SceneMirror::Fields<SceneCapture::PropertyRecord>, nullptr, 0u);
			for (const auto& a : a_probe.records.alphas)
				compare(3, a, a_mirror.Alpha(a.key), SceneMirror::Fields<SceneCapture::AlphaRecord>, nullptr, 0u);
		}

		void OnCaptureApplied(const MirrorCaptureApplied& a_event)
		{
			auto& named = MirrorState().named;
			const auto forget = [&named](const auto& a_records) {
				for (const auto& record : a_records)
					named.erase(record.key);
			};
			forget(a_event.records.nodes);
			forget(a_event.records.geometries);
			forget(a_event.records.properties);
			forget(a_event.records.alphas);
		}

		void OnDetached(const MirrorDetached& a_event)
		{
			auto& named = MirrorState().named;
			for (const auto* geometry : a_event.geometries)
				named.erase(geometry);
			for (const void* node : a_event.nodes)
				named.erase(node);
		}

		void OnUpdateApplied(const MirrorUpdateApplied& a_event)
		{
			if (a_event.key)
				MirrorState().eventFields[SceneMirror::Key(a_event.key, a_event.type)] |= a_event.fields;
		}

		void OnEventsCollecting(const EventsCollecting&)
		{
			// Taken before the drains, so every event older than its capture is in this batch or an earlier one.
			auto& m = MirrorState();
			m.batchProbe = m.probePosted.Take();
		}

		void OnEventsApplied(const MirrorEventsApplied& a_event)
		{
			auto& m = MirrorState();
			const auto engineChannels = Extensions::RegisteredEngineChannels();
			for (std::size_t k = 0; k < a_event.channelKeys.size(); ++k)
				if (engineChannels[k].namesKeys)
					for (const void* key : a_event.channelKeys[k])
						m.passKeys.insert(key);
			if (m.batchProbe)
				m.probe = std::move(m.batchProbe);
		}

		void PostProbeRequest(const Scene::Coordinator& a_store)
		{
			// The request holds each geometry, since its entry may let go before the capture.
			auto& m = MirrorState();
			const auto& tracked = V::tracked(a_store);
			const std::uint32_t sceneFrame = V::sceneFrame(a_store);
			if (tracked.empty() || m.probeFrame == sceneFrame || m.probeAsked.load(std::memory_order_acquire))
				return;
			m.probeFrame = sceneFrame;
			constexpr std::size_t kSlice = 256;
			auto request = std::make_shared<MirrorProbeRequest>();
			request->geometries.reserve(std::min(kSlice, tracked.size()));
			auto it = tracked.begin() + static_cast<std::ptrdiff_t>(std::min(m.probeCursor, tracked.size()));
			for (std::size_t n = 0; n < std::min(kSlice, tracked.size()); ++n, ++it) {
				if (it == tracked.end())
					it = tracked.begin();
				if (it->second.geometry)
					request->geometries.push_back(it->second.geometry);
			}
			m.probeCursor = static_cast<std::size_t>(it - tracked.begin());
			m.probeAsked.store(true, std::memory_order_release);
			m.probeRequests.Push(std::move(request));
		}

		void OnCheckPoint(const On<ScenePoint::MirrorCheckPoint>&)
		{
			auto& m = MirrorState();
			// The monitor just turned on, so what was kept is stale.
			if (PlayerParity::TakeReset()) {
				m.pending.clear();
				m.named.clear();
				m.probe.reset();
				m.batchProbe.reset();
				(void)m.probePosted.Take();
				m.probeAsked.store(false, std::memory_order_release);
				m.passKeys.clear();
				m.eventKeys.clear();
				m.eventFields.clear();
				return;
			}
			// In every pass, since a capture in a later one clears a name. An event names many objects outside the world.
			const auto& mirror = V::mirror(Scene::Coordinator::Get());
			for (const void* key : m.passKeys)
				if (mirror.Recorded(key))
					m.named.insert(key);
			m.eventKeys.insert(m.passKeys.begin(), m.passKeys.end());
			m.passKeys.clear();
			if (m.probe) {
				DCLF_ZONE("CS.DCLF.Scene.MirrorParity");
				Check(mirror, *m.probe);
				m.eventKeys.clear();
				m.eventFields.clear();
				// The next slice starts with what this one left out.
				const auto count = V::tracked(Scene::Coordinator::Get()).size();
				if (const auto left = m.probe->left; left && count)
					m.probeCursor = (m.probeCursor % count + count - left % count) % count;
				m.probe.reset();
				PlayerParity::NoteCheck();
			}
			// Most passes bring no probe. Their events still explain a difference that waits for the next check.
			if (m.pending.empty()) {
				m.eventKeys.clear();
				m.eventFields.clear();
			}
			PostProbeRequest(Scene::Coordinator::Get());
		}

		void OnProbePoint(const On<ScenePoint::MirrorProbePoint>&)
		{
			PlayerParity::NameOffenders();
			auto& m = MirrorState();
			// The newest slice alone.
			std::shared_ptr<MirrorProbeRequest> request;
			m.probeRequests.Drain([&request](std::shared_ptr<MirrorProbeRequest>&& a_request) { request = std::move(a_request); });
			if (!request)
				return;
			DCLF_ZONE("CS.DCLF.Ingest.ProbeMirror");
			// Each geometry's records and its ancestors' up to the world root, once each. The owner is the nearest reference above.
			auto probe = std::make_unique<MirrorProbe>();
			auto& records = probe->records;
			{
				std::vector<std::pair<const RE::NiAVObject*, bool>> cullHidden;
				Extensions::CollectCullHidden(cullHidden);
				for (const auto& [node, bit] : cullHidden)
					probe->frameLocalHidden.push_back(node);
				std::ranges::sort(probe->frameLocalHidden);
			}
			// An update that takes longer than its neighbours shows as uneven motion, so the rest is left to the next slice.
			constexpr auto kBudget = std::chrono::microseconds(500);
			const auto until = std::chrono::steady_clock::now() + kBudget;
			ankerl::unordered_dense::set<const void*> taken;
			for (std::size_t next = 0; next < request->geometries.size(); ++next) {
				if (next && std::chrono::steady_clock::now() >= until) {
					probe->left = request->geometries.size() - next;
					break;
				}
				const auto* geometry = request->geometries[next].get();
				if (!geometry || !SceneCapture::InWorld(geometry) || !taken.insert(geometry).second)
					continue;
				std::uint32_t owner = 0;
				const RE::NiAVObject* root = nullptr;
				for (const RE::NiAVObject* at = geometry; at && !owner; at = at->parent)
					if (const auto* reference = at->GetUserData()) {
						owner = reference->GetFormID();
						root = at;
					}
				const auto properties = records.properties.size(), alphas = records.alphas.size();
				SceneCapture::CaptureLeaf(*geometry, records, nullptr, nullptr, false);
				if (owner) {
					probe->owners.emplace(geometry, owner);
					for (auto i = properties; i < records.properties.size(); ++i)
						probe->owners.emplace(records.properties[i].key, owner);
					for (auto i = alphas; i < records.alphas.size(); ++i)
						probe->owners.emplace(records.alphas[i].key, owner);
				}
				bool owned = owner != 0 && root != geometry;
				for (const auto* ancestor = geometry->parent; ancestor && taken.insert(ancestor).second; ancestor = ancestor->parent) {
					records.nodes.push_back(SceneCapture::CaptureNode(*ancestor));
					if (owned)
						probe->owners.emplace(ancestor, owner);
					owned = owned && ancestor != root;
				}
			}
			m.probePosted.Post(std::move(probe));
			m.probeAsked.store(false, std::memory_order_release);
			WakeScenePass(SceneWake::Capture);
		}
	}

	std::string TakeMirrorParityLines()
	{
		auto& t = MirrorState().tally;
		if (!t.probes)
			return {};
		std::uint64_t missed = 0;
		for (const auto& type : t.missed)
			missed = std::accumulate(type.begin(), type.end(), missed);
		auto text = fmt::format("[DCLF] mirror parity: {} probes, {} records compared, {} absent from the mirror; {}; {}; {}{}{}{}{}\n", t.probes, t.checked, t.absent,
			MirrorFieldCounts("evented (an event without values):", t.evented), MirrorFieldCounts("late:", t.late), MirrorFieldCounts("missed (no event):", t.missed),
			t.absent || missed ? " <- MIRROR" : " <- OK", t.firstAbsent.empty() ? "" : "; first absent: " + t.firstAbsent,
			t.firstMissed.empty() ? "" : "; first missed: " + t.firstMissed, t.firstEvented.empty() ? "" : "; first evented: " + t.firstEvented);
		std::string bits;
		for (std::uint32_t b = 0; b < 32; ++b)
			if (t.flagBitsMissed[b] || t.flagBitsEvented[b])
				bits += fmt::format("{}bit {} {}/{}", bits.empty() ? "" : ", ", b, t.flagBitsMissed[b], t.flagBitsEvented[b]);
		if (!bits.empty())
			text += fmt::format("[DCLF] mirror parity, node flag bits that differed (missed/evented): {}\n", bits);
		for (std::size_t type = 0; type < SceneMirror::kTypes; ++type)
			for (std::uint32_t f = 0; f < SceneMirror::kMaxFields; ++f)
				if (!t.firstMissedBy[type][f].empty())
					text += fmt::format("[DCLF] mirror parity, first missed {} field {}: {}\n", SceneMirror::kTypeNames[type], f, t.firstMissedBy[type][f]);
		t = {};
		return text;
	}

	void InstallMirrorParity()
	{
		// Without CS_DCLF_PARITY the probe is the compatibility monitor's, and runs while the player has that on.
		const auto subscribe = []<class Event>(void (*a_observer)(const Event&)) {
			if (Observe().parity)
				Subscribe<Event>(a_observer);
			else
				SubscribeSwitchable<Event>(a_observer);
		};
		subscribe(OnCaptureApplied);
		subscribe(OnDetached);
		subscribe(OnUpdateApplied);
		subscribe(OnEventsCollecting);
		subscribe(OnEventsApplied);
		subscribe(OnCheckPoint);
		// Always on, so a slice asked for just before the monitor went off still lets go of its geometries.
		Subscribe<On<ScenePoint::MirrorProbePoint>>(OnProbePoint);
	}
}

#endif
