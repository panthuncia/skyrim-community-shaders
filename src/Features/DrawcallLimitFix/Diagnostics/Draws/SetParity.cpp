// Set parity. The frame's set against what the GPU drew. Each colour epoch's visibility words are copied to the host after its draws,
// and compared with the CPU's side of that frame once they arrive. It reports members drawn by nobody, double draws, segment
// disagreements, claim mismatches and gaps. A frame the CPU drew has no such words: only its claims and records are checked.

#include "DrawsState.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/Features/Portals/DrawnView.h"
#include "Features/DrawcallLimitFix/Features/Portals/Portals.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Extensions/CullInputs.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Observe/DrawEvents.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/Epochs/GraphConditions.h"
#include "SceneRenderer/Render/Shadow/ShadowBuild.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"

#include <OpenRenderGraph/Host/HostAccess.h>

namespace DCLF::Diagnostics
{
	namespace
	{
		/** @brief The visibility words, the frustum stamps, then the cull's queries. */
		ColourCopies& SetParityCopies()
		{
			// Never destroyed: graphs and recordings hold its readbacks.
			static auto* copies = new ColourCopies("cs.dclf.set-parity-copy", [](const Draws::Resources& a_resources) {
				return std::vector<ColourCopies::Source>{ { a_resources.visibility, nullptr }, { a_resources.frustum, nullptr },
					{ Extensions::CullBindingBuffer(Api::CullBindingSlot::MemberQueries, *a_resources.scene), nullptr } };
			});
			return *copies;
		}

		/** @brief BuildDrawsCS's Culled on the CPU: every corner of the bound's box is outside one plane. */
		bool CornersOutside(const std::array<float, 16>& m, const std::array<float, 4>& a_bound)
		{
			std::uint32_t outside = 0x3F;  // -x, +x, -y, +y, near, far
			for (std::uint32_t corner = 0; corner < 8; ++corner) {
				const float r = a_bound[3];
				const float p[3] = { a_bound[0] + ((corner & 1) ? r : -r), a_bound[1] + ((corner & 2) ? r : -r), a_bound[2] + ((corner & 4) ? r : -r) };
				float clip[4];
				for (std::uint32_t row = 0; row < 4; ++row)
					clip[row] = m[row * 4] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3];
				std::uint32_t corners = 0;
				corners |= clip[0] < -clip[3] ? 1u : 0u;
				corners |= clip[0] > clip[3] ? 2u : 0u;
				corners |= clip[1] < -clip[3] ? 4u : 0u;
				corners |= clip[1] > clip[3] ? 8u : 0u;
				corners |= clip[2] < 0.0f ? 16u : 0u;
				corners |= clip[2] > clip[3] ? 32u : 0u;
				outside &= corners;
			}
			return outside != 0;
		}

		constexpr std::size_t kQueryWords = 8;                     // PortalQueries.hlsli: the bound, program, flags, destination, generation
		constexpr std::uint32_t kQueryCornerTested = 0x80000000u;  // the corner test alone answered the query

		/** @brief The root bound the fade stage tested a_root with in a_frame, against the live root node. */
		std::string RootBoundText(const Direct::CullFrame& a_frame, std::uint32_t a_root, std::uint32_t a_generation, const RE::NiAVObject* a_node)
		{
			if (a_root >= a_frame.rootBounds.size())
				return "no sampled bound";
			const auto& b = a_frame.rootBounds[a_root];
			std::string live;
			if (a_node) {
				const auto& bound = a_node->worldBound;
				const float dx = b.centre[0] - bound.center.x, dy = b.centre[1] - bound.center.y, dz = b.centre[2] - bound.center.z;
				live = fmt::format(", live node bound ({:.0f} {:.0f} {:.0f} r {:.0f}), centre off {:.0f}, radius off {:.0f}", bound.center.x, bound.center.y, bound.center.z,
					bound.radius, std::sqrt(dx * dx + dy * dy + dz * dz), b.radius - bound.radius);
			}
			return fmt::format("root bound ({:.0f} {:.0f} {:.0f} r {:.0f}), generation {}{}", b.centre[0], b.centre[1], b.centre[2], b.radius,
				b.generation == a_generation ? "current" : fmt::format("{} (stale, the row's is {})", b.generation, a_generation), live);
		}

		std::string StateName(std::uint8_t a_state)
		{
			if (a_state == kObjectStateDrawable)
				return "drawable";
			if (a_state == kObjectStateDecal)
				return "decal";
			if (a_state == kObjectStateAbsent)
				return "absent";
			return a_state < kSkipNames.size() ? std::string("skipped: ") + kSkipNames[a_state] : fmt::format("state {}", a_state);
		}
	}

	void GrowSetParityCopies(const MainVersionsSealed& a_sealed) { SetParityCopies().Grow(a_sealed.resources, a_sealed.sealed); }

	void AppendSetParityPass(const MainGraphPasses& a_passes) { SetParityCopies().AppendPass(a_passes.resources, a_passes.epoch, a_passes.out); }

	void ReadSetParityCopies(const CullLatchWritten& a_written)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		if (a_written.depthOnly || !host)
			return;
		auto& diagnostics = DrawsState::Get();
		const auto run = org::host::CurrentRun(*host);
		for (auto& waiting : diagnostics.setParityFrames) {
			if (!waiting.ticket || waiting.ticket->lease != run.lease)
				continue;
			if (!ColourCopies::Read(*waiting.ticket, [&](std::span<const std::span<const std::uint32_t>> a_words) {
					waiting.words.assign(a_words[0].begin(), a_words[0].end());
					waiting.frustumWords.assign(a_words[1].begin(), a_words[1].end());
					waiting.queries.assign(a_words[2].begin(), a_words[2].end());
				}))
				++diagnostics.setParity.skipped;
			waiting.ticket.reset();
		}
		diagnostics.setParityTicket = SetParityCopies().TicketOf(run, a_written);
	}

	/**
	 * @brief With CS_DCLF_PARITY only. In order: judge the frames whose copies came in, print the counts every so often, remember this
	 * frame. It reads only, and never changes a draw.
	 */
	void CheckSetParity(const MainEpochDone& a_epoch)
	{
		if (a_epoch.depthOnly || !a_epoch.depth)
			return;
		const MainPayload& a_depth = *a_epoch.depth;
		const MainPayload& a_colour = a_epoch.payload;
		auto& diagnostics = DrawsState::Get();
		auto& setParityFrames = diagnostics.setParityFrames;
		auto& gapHistory = diagnostics.gapHistory;
		using SetParityFrame = DrawsState::SetParityFrame;
		// A gap's first frame, by what rejected it.
		static constexpr const char* kGapClasses[] = { "?", "the frustum", "an owned fade root", "the resident fade test",
			"past the frustum and fade (HZB or tree height)", "no frustum stamp", "no verdict this frame" };
		auto& counts = diagnostics.setParity;

		// The frames whose copies are in, oldest first.
		while (!setParityFrames.empty() && !setParityFrames.front().ticket) {
			auto snapshot = std::move(setParityFrames.front());
			setParityFrames.pop_front();
			const auto& words = snapshot.words;
			const bool drawnByGpu = !words.empty();
			const std::uint32_t stamp = snapshot.frame & Draws::kFrustumStampMask;
			const std::size_t frustumWords = snapshot.frustumWords.size();
			// No stamp of this frame at all means phase 1 wrote no feedback yet.
			const auto* frustum = std::any_of(snapshot.frustumWords.begin(), snapshot.frustumWords.begin() + std::min(frustumWords, snapshot.flags.size()),
									  [&](std::uint32_t a_word) { return (a_word & Draws::kFrustumStampMask) == stamp; }) ?
			                          snapshot.frustumWords.data() :
			                          nullptr;
			bool damaged = false;
			const Api::RootListView roots = snapshot.tables ? Extensions::RootListOf(*snapshot.tables) : Api::RootListView{};
			for (std::size_t o = 0; o < snapshot.flags.size(); ++o) {
				const std::uint32_t word = o < words.size() ? words[o] : 0u;
				const bool current = drawnByGpu && (word >> Draws::kVisibilityStampShift) == stamp;
				const std::uint32_t verdict = current ? (word & Draws::kVisibilityVerdictMask) : ~0u;
				const bool depthDrawn = current && (word & Draws::kVisibilityDepthDrawn);
				const bool colourDrawn = current && (word & Draws::kVisibilityColourDrawn);
				const std::uint8_t flags = snapshot.flags[o];
				const bool member = flags & 1;
				const bool alpha = flags & 4;
				counts.judged += current && verdict != 3;
				counts.depthDrawnTotal += depthDrawn;
				counts.colourDrawnTotal += colourDrawn;
				const char* kind = nullptr;
				// What the GPU's cull asked of the object this frame.
				const std::uint32_t* query = o * kQueryWords + 7 < snapshot.queries.size() && snapshot.queries[o * kQueryWords + 7] == stamp ? &snapshot.queries[o * kQueryWords] : nullptr;
				const std::array<float, 4> asked = query ? std::array{ std::bit_cast<float>(query[0]), std::bit_cast<float>(query[1]), std::bit_cast<float>(query[2]), std::bit_cast<float>(query[3]) } :
				                                           std::array<float, 4>{};
				// An empty row draws nothing. Rows start empty, and a hidden object's row keeps a radius.
				const bool placed = asked != std::array<float, 4>{};
				// The GPU builds no forward object, since the CPU draws that family in either pipeline. Its word says nothing.
				const bool forward = snapshot.tables && o < snapshot.tables->objects.size() && (snapshot.tables->objects[o].flags & kObjectForward);
				// A deferred range's object is in the colour segment only, like a decal.
				const bool colourOnly = (o < snapshot.colourState.size() && snapshot.colourState[o] == kObjectStateDecal) || forward || (flags & 16);
				counts.recordDisagrees += (flags & 8) ? 1 : 0;
				if (!member && (depthDrawn || colourDrawn)) {
					++counts.outsideDrawn;
					if (counts.samples++ < 40) {
						const auto* geometry = o < snapshot.geometry.size() ? snapshot.geometry[o] : nullptr;
						logger::info("[DCLF] set parity, frame {}: drawn outside the set - object {} '{}' ({}{})", snapshot.frame, o,
							geometry && geometry->name.c_str() ? geometry->name.c_str() : "?", depthDrawn ? "depth" : "", colourDrawn ? " colour" : "");
					}
				}
				// The depth segment draws no colour-only object, so one is only checked for being in the set and undrawn.
				if (!colourOnly && depthDrawn && !colourDrawn) {
					kind = "depth without colour";
					++counts.depthOnly;
					counts.alphaDepthOnly += alpha;
				} else if (!colourOnly && colourDrawn && !depthDrawn) {
					kind = verdict == 3 ? "colour without depth (no verdict this frame)" : "colour without depth";
					++counts.colourOnly;
					counts.colourUnpublished += verdict == 3;
					counts.alphaColourOnly += alpha;
				} else if (drawnByGpu && member && !colourDrawn && !forward) {
					// The frustum stamp is set for objects phase 1 found inside, with the fade drop in the top bit. Without the stamp the frustum
					// rejected it. With it and no drop, the HZB did.
					const std::uint32_t frustumWord = frustum && o < frustumWords ? frustum[o] : 0u;
					const bool passedFrustum = (frustumWord & Draws::kFrustumStampMask) == stamp;
					const bool fadeHidden = passedFrustum && (frustumWord & Draws::kFrustumFadeHidden);
					if (verdict == Draws::kVisibilityRejectedFinal && frustum && !colourOnly && (fadeHidden || !passedFrustum) && o < snapshot.inView.size() && snapshot.inView[o]) {
						// Rejected with its live bound in view. By the frustum means culling read a stale bound. By fade it is only
						// counted.
						++(fadeHidden ? counts.fadeHiddenInView : counts.rejectedInView);
						const auto* geometry = o < snapshot.geometry.size() ? snapshot.geometry[o] : nullptr;
						const bool alive = geometry != nullptr;  // held by snapshot.tables
						const bool skinned = alive && geometry->GetGeometryRuntimeData().skinInstance;
						counts.skinnedInView += skinned;
						// Judge a frustum rejection again on the CPU, with the query the GPU answered. The engine's bound and flags may be newer.
						// The program also culls behind occluders and outside portals. In view there means the GPU's cull was wrong.
						int cpuVerdict = -2;
						std::uint32_t cpuProgram = ~0u;
						std::string cpuWhy;
						if (!fadeHidden) {
							const auto* input = Extensions::MainCullInput();
							if (query && !placed) {
								cpuWhy = "not placed yet";
							} else if (query && (query[5] & kQueryCornerTested)) {
								cpuVerdict = CornersOutside(snapshot.cullViewProj, asked) ? 0 : 1;
								cpuWhy = "corner test";
							} else if (query && input && input->contribution.test && !snapshot.programWords.empty()) {
								const float centre[3]{ asked[0], asked[1], asked[2] };
								cpuProgram = query[4];
								cpuVerdict = input->contribution.test(snapshot.programWords, cpuProgram, centre, asked[3], query[5], cpuWhy);
							}
							if (cpuVerdict == 0)
								++counts.programCulled;
							else if (cpuVerdict == -2)
								++(query && !placed ? counts.notPlaced : counts.programUnjudged);
							else
								++counts.programInView;  // in view by the program, or by the frustum when there is no program
						}
						if (alive && (fadeHidden ? counts.fadeSamples++ < 24 : counts.inViewSamples++ < 24)) {
							const RE::TESObjectREFR* owner = nullptr;
							for (const RE::NiAVObject* node = geometry; node && !owner; node = node->parent)
								owner = node->GetUserData();
							const auto* base = owner ? owner->GetBaseObject() : nullptr;
							const std::uint32_t root = roots.RootOf(static_cast<std::uint32_t>(o));
							const auto* rootNode = static_cast<const RE::NiAVObject*>(roots.NodeOf(root));
							const auto* fadeNode = rootNode ? const_cast<RE::NiAVObject*>(rootNode)->AsFadeNode() : nullptr;
							const auto& b = snapshot.bound[o];
							const auto& live = geometry->worldBound;
							logger::info(
								"[DCLF] set parity, frame {}: rejected in view ({}) - object {} '{}'{} of {} '{}': bound at the snapshot ({:.0f} {:.0f} {:.0f}) r {:.0f}, "
								"now ({:.0f} {:.0f} {:.0f}) r {:.0f}; fade root {} '{}' (bits {:#x}, currentFade {:.3f}); colour build {}",
								snapshot.frame, fadeHidden ? "the fade test" : "the frustum", o, geometry->name.c_str() ? geometry->name.c_str() : "", skinned ? " (skinned)" : "",
								base ? RE::FormTypeToString(base->GetFormType()) : "no ref", base && base->GetName() ? base->GetName() : "", b[0], b[1], b[2], b[3], live.center.x,
								live.center.y, live.center.z, live.radius, root == kNoFadeRoot ? -1 : static_cast<std::int64_t>(root),
								rootNode && rootNode->name.c_str() ? rootNode->name.c_str() : "", root < roots.Size() ? roots.rows[root].bits : 0u,
								fadeNode ? fadeNode->GetRuntimeData().currentFade : -1.0f,
								StateName(o < snapshot.colourState.size() ? snapshot.colourState[o] : kObjectStateAbsent));
							if (!fadeHidden && cpuVerdict != -2) {
								const auto* input = Extensions::MainCullInput();
								logger::info("[DCLF] set parity, frame {}:   the CPU's program verdict: {} (program {}{}){}", snapshot.frame,
									cpuVerdict == 1 ? "in view" : cpuVerdict == 0 ? "culled" :
																					"no program",
									cpuProgram == ~0u ? -1 : static_cast<std::int64_t>(cpuProgram),
									input && cpuProgram == input->contribution.noProgram ? ", none" : "", cpuWhy.empty() ? "" : "; " + cpuWhy);
							}
							// The fade stage tests the root against its node's sampled bound.
							if (fadeHidden && root < roots.Size()) {
								const auto frame = Direct::LatestCullFrame();
								logger::info("[DCLF] set parity, frame {}:   its root's test input: {}; listed near {:.0f} far {:.0f}", snapshot.frame,
									frame ? RootBoundText(*frame, root, roots.rows[root].generation, rootNode) : std::string("no CPU cull frame"), roots.rows[root].nearDistance,
									roots.rows[root].farDistance);
							}
						}
					}
					if (verdict == 0 || verdict == 2) {
						++counts.memberCulled;  // GPU culling rejected it, as intended
					} else {
						kind = "in the set, drawn by nobody";
						++counts.memberUndrawn;
						counts.alphaMemberUndrawn += alpha;
					}
				}
				// A claim outside the set means nobody draws the object, since the water's and the menus' passes skip what is claimed.
				if (o < snapshot.claims.size() && ((snapshot.claims[o] & kSetMain) != 0) != member) {
					const bool claimed = (snapshot.claims[o] & kSetMain) != 0;
					++(claimed ? counts.claimedOutside : counts.unclaimedMembers);
					const auto* geometry = o < snapshot.geometry.size() ? snapshot.geometry[o] : nullptr;
					if (geometry && counts.claimSamples++ < 12) {
						const auto& tables = *snapshot.tables;
						const std::uint32_t partner = tables.IsLayer(static_cast<std::uint32_t>(o)) ? tables.layerBase[o] : o < tables.layerOf.size() ? tables.layerOf[o] :
						                                                                                                                                kNoObjectSlot;
						logger::info("[DCLF] set parity, frame {}: {} - object {} '{}' (claims {:#x}{}){}", snapshot.frame,
							claimed ? "claimed, not in the set: drawn by nobody" : "in the set, not claimed", o,
							geometry->name.c_str() ? geometry->name.c_str() : "", snapshot.claims[o],
							partner == kNoObjectSlot ? std::string() :
													   fmt::format(", {} {} {}", tables.IsLayer(static_cast<std::uint32_t>(o)) ? "layer of" : "base of", partner,
														   partner < snapshot.flags.size() && (snapshot.flags[partner] & 1) ? "in the set" : "not in the set"),
							depthDrawn || colourDrawn ? ", drawn by DCLF" : "");
					}
				}
				// Gap detector by geometry, since object indices are rebuilt every frame. A gap is 1 to 8 renders in the set and GPU-culled.
				if (const auto* geometry = drawnByGpu && !forward && o < snapshot.geometry.size() ? snapshot.geometry[o] : nullptr) {
					const bool kept = flags & 2;
					const std::uint8_t state = !kept ? 0 : (member && !colourDrawn) ? 2 :
					                                                                  1;
					auto& history = gapHistory[geometry];
					const bool contiguous = history.render + 1 == snapshot.render;
					if (!contiguous || !(history.last & 3)) {
						history.first = kept ? snapshot.render : 0;
						history.placed = false;
					}
					// A row stays empty until the engine's first world update of the object. After that it always has a place.
					if (query && member && history.placed && !placed) {
						++counts.lostPlace;
						if (counts.lostPlaceSamples++ < 12)
							logger::info("[DCLF] set parity, frame {}: object {} '{}' lost its place: its row is empty again", snapshot.frame, o,
								geometry->name.c_str() ? geometry->name.c_str() : "?");
					}
					history.placed = history.placed || placed;
					if (state == 1 && contiguous && history.last == 2 && history.run && history.run <= 8 && history.runDrawnBy) {
						++counts.gaps;
						++counts.gapsByLength[history.run == 1 ? 0 : history.run == 2 ? 1 :
																						2];
						++counts.gapsByClass[std::min<std::uint8_t>(history.runClass, 6)];
						counts.gapsRetest += history.runVerdict == 0;
						counts.gapsRejected += history.runVerdict == 2;
						counts.gapsInView += history.runInView;
						const auto age = snapshot.render - history.run - history.first;
						counts.gapsNew += age <= 60;
						counts.gapsBeforeOutside += history.runDrawnBy == 1;
						counts.gapsAfterOutside += !member;
						const RE::TESObjectREFR* owner = nullptr;
						for (const RE::NiAVObject* node = geometry; node && !owner; node = node->parent)
							owner = node->GetUserData();
						const auto* base = owner ? owner->GetBaseObject() : nullptr;
						const bool tree = base && base->GetFormType() == RE::FormType::Tree;
						counts.gapsTree += tree;
						if (counts.gapSamples++ < 12)
							logger::info(
								"[DCLF] set parity, frame {}: {}-frame gap - '{}' ({}{}), culled by {} (verdict {}{}), {} frames after it was first resident; "
								"before it {}, after it {}",
								snapshot.frame, history.run, geometry->name.c_str() ? geometry->name.c_str() : "?", base ? RE::FormTypeToString(base->GetFormType()) : "no ref",
								geometry->GetGeometryRuntimeData().skinInstance ? ", skinned" : "",
								kGapClasses[std::min<std::uint8_t>(history.runClass, 6)], history.runVerdict, history.runInView ? ", live bound in view" : "", age,
								history.runDrawnBy == 1 ? "outside the set" : "drawn by DCLF", member ? "drawn by DCLF" : "outside the set");
					}
					if (state == 2) {
						if (contiguous && history.last == 2) {
							history.run = static_cast<std::uint8_t>(std::min(history.run + 1, 255));
						} else {
							// What rejected the run's first frame.
							const std::uint32_t frustumWord = frustum && o < frustumWords ? frustum[o] : 0u;
							const bool passedFrustum = (frustumWord & Draws::kFrustumStampMask) == stamp;
							std::uint8_t cls = !current ? 6 : !frustum   ? 5 :
							                              !passedFrustum ? 1 :
							                                               4;
							if (passedFrustum && (frustumWord & Draws::kFrustumFadeHidden)) {
								const std::uint32_t root = roots.RootOf(static_cast<std::uint32_t>(o));
								cls = root < roots.Size() && roots.nodes[root] ? 2 : 3;
							}
							history.run = 1;
							history.runClass = cls;
							history.runVerdict = static_cast<std::uint8_t>(verdict & 3);
							history.runInView = o < snapshot.inView.size() && snapshot.inView[o];
							history.runDrawnBy = contiguous && history.last == 1 ? history.drawnBy : 0;
						}
					} else {
						history.run = 0;
					}
					if (state == 1)
						history.drawnBy = member ? 2 : 1;
					history.last = state;
					history.render = snapshot.render;
				}
				if (!kind)
					continue;
				damaged = true;
				if (counts.samples++ < 40) {
					const auto* geometry = o < snapshot.geometry.size() ? snapshot.geometry[o] : nullptr;
					const bool alive = geometry != nullptr;  // held by snapshot.tables
					static constexpr const char* kVerdicts[] = { "occluded (retest)", "visible", "rejected", "no verdict" };
					logger::info("[DCLF] set parity, frame {}: {} - object {} '{}'{}: verdict {}, depth build {}, colour build {}, {}{}{}", snapshot.frame, kind, o,
						alive ? geometry->name.c_str() : "?", alpha ? " (alpha tested)" : "", current ? kVerdicts[verdict] : "not this frame's",
						StateName(o < snapshot.depthState.size() ? snapshot.depthState[o] : kObjectStateAbsent),
						StateName(o < snapshot.colourState.size() ? snapshot.colourState[o] : kObjectStateAbsent),
						(flags & 2) ? "bound" : "not bound", member ? ", in the set" : "", (flags & 8) ? ", RECORD DISAGREES" : "");
				}
			}
			++counts.frames;
			counts.framesWithDamage += damaged;
			counts.otherTables += snapshot.otherTables;
			if (counts.frames == 300) {
				// No verdict at all: the CPU drew every frame, or no copy came in. Then only the claims and the records were checked.
				static constexpr const char* kNothingJudged = " <- NOTHING JUDGED: no GPU verdict was read";
				logger::info("[DCLF] set parity over {} frames ({} with damage, {} unread): depth without colour {} ({} alpha tested), colour without depth {} ({} alpha tested, {} with no verdict), in the set and drawn by nobody {} ({} alpha tested); in the set and GPU-culled {}; drawn outside the set {}; records disagreeing with the set {}; per frame {:.0f} depth draws, {:.0f} colour draws{}",
					counts.frames, counts.framesWithDamage, counts.skipped, counts.depthOnly, counts.alphaDepthOnly, counts.colourOnly, counts.alphaColourOnly,
					counts.colourUnpublished, counts.memberUndrawn, counts.alphaMemberUndrawn, counts.memberCulled, counts.outsideDrawn, counts.recordDisagrees,
					double(counts.depthDrawnTotal) / counts.frames, double(counts.colourDrawnTotal) / counts.frames,
					counts.depthOnly || counts.colourOnly || counts.memberUndrawn || counts.outsideDrawn || counts.recordDisagrees ? " <- SET PARITY" :
					!counts.judged                                                                                                 ? kNothingJudged :
																																	 " <- OK");
				// Counted only are fade rejections, frustum rejections the CPU also culls, and objects still without a place.
				// Flagged are frustum rejections the CPU has in view, and objects that lost their place.
				logger::info(
					"[DCLF] set parity over {} frames: members rejected with their live bound in view: {} by the frustum (the CPU on the GPU's queries: {} culled "
					"too, {} in view{}, {} not placed yet, {} not judged), {} by the fade test (roots faded out), {} of all of them skinned; {} lost their place{}{}",
					counts.frames, counts.rejectedInView, counts.programCulled, counts.programInView, counts.programInView ? " <- WRONG CULLS" : "",
					counts.notPlaced, counts.programUnjudged, counts.fadeHiddenInView, counts.skinnedInView, counts.lostPlace, counts.lostPlace ? " <- LOST PLACE" : "",
					!counts.judged ? kNothingJudged : counts.programInView || counts.lostPlace ? "" :
																								 " <- OK");
				logger::info(
					"[DCLF] set parity over {} frames: the main claims against the set: {} claimed outside it (drawn by nobody), {} members "
					"not claimed ({} frames not compared: they drew an older scene than the claims'){}",
					counts.frames, counts.claimedOutside, counts.unclaimedMembers, counts.otherTables, counts.claimedOutside || counts.unclaimedMembers ? " <- CLAIMS" : " <- OK");
				if (counts.gaps)
					logger::info(
						"[DCLF] set parity over {} frames: {} gaps (resident, drawn, in the set and GPU-culled for 1-8 frames, drawn again; counted, not flagged: an "
						"occlusion rejection is against this frame's depth): {} of one frame, {} of two, {} longer; {} occluded (retest), {} rejected; by the first gap "
						"frame's rejection: frustum {}, owned fade root {}, resident fade test {}, HZB or tree height {}, no frustum stamp {}, no verdict {}; {} with the live "
						"bound in view, {} within 60 frames of first resident, {} outside the set before, {} after; {} of them trees",
						counts.frames, counts.gaps, counts.gapsByLength[0], counts.gapsByLength[1], counts.gapsByLength[2], counts.gapsRetest, counts.gapsRejected,
						counts.gapsByClass[1], counts.gapsByClass[2], counts.gapsByClass[3], counts.gapsByClass[4], counts.gapsByClass[5], counts.gapsByClass[6],
						counts.gapsInView, counts.gapsNew, counts.gapsBeforeOutside, counts.gapsAfterOutside, counts.gapsTree);
				counts = {};
				// Forget geometries not seen for a while, so the history stays bounded.
				std::erase_if(gapHistory, [&](const auto& a_entry) { return a_entry.second.render + 8 < snapshot.render; });
			}
		}

		// Keep this frame's CPU side until its words are in, only when the depth build is this frame's too.
		if (&a_depth == &a_colour || setParityFrames.size() >= 8)
			return;
		SetParityFrame snapshot;
		// The frame the epochs drew, not the one the payloads were built in ahead.
		snapshot.frame = Scene::FrameView::Get().SceneStep();
		snapshot.render = Scene::FrameView::Get().RenderSerial();
		snapshot.depthState = a_depth.body->objectState;
		snapshot.colourState = a_colour.body->objectState;
		// The scene the draws were built from. While a newer scene's builds are prepared, the frame's own tables are ahead of it.
		// Only a publication's tables: the coordinator's own are not the render thread's to hold.
		snapshot.tables = Scene::FrameView::Get().AcceptedTables();
		if (!snapshot.tables)
			return;
		if (const auto& draws = DrawsView::Get().installedDraws; draws && draws->tables) {
			snapshot.otherTables = draws->tables.get() != snapshot.tables.get();
			snapshot.tables = draws->tables;
		}
		snapshot.cullViewProj = a_depth.cullViewProj;
		snapshot.ticket = std::exchange(diagnostics.setParityTicket, std::nullopt);
		if (!snapshot.ticket && !Draws::AttachedGraphConditions().cpuPipeline)
			++counts.skipped;
		const auto& tables = *snapshot.tables;
		const std::size_t objects = tables.objects.size();
		// A member that GPU culling kept and neither segment drew is drawn by nobody.
		snapshot.flags.assign(objects, 0);
		snapshot.geometry.assign(objects, nullptr);
		for (std::size_t o = 0; o < objects && o < tables.objectGeometry.size(); ++o) {
			const auto* geometry = tables.objectGeometry[o];
			snapshot.geometry[o] = geometry;
			const auto objectFlags = tables.objects[o].flags;
			std::uint8_t flags = 0;
			if (o < tables.setPhases.size() && (tables.setPhases[o] & kSetMain))
				flags |= 1;
			if (o < tables.residentSlot.size() && tables.residentSlot[o])
				flags |= 2;
			if (objectFlags & kObjectAlphaTest)
				flags |= 4;
			// The record the builds read must agree, since kObjectMember is the set's bit.
			if (((objectFlags & kObjectMember) != 0) != ((flags & 1) != 0))
				flags |= 8;
			if (Draws::MainMaskOf(tables, o) & Draws::kViewWater)
				flags |= 16;
			snapshot.flags[o] = flags;
		}
		// The engine's frustum verdict per member, using the same corner test as BuildDrawsCS's Culled.
		if (a_depth.culled) {
			snapshot.inView.assign(objects, 0);
			if (const auto* cull = Extensions::MainCullInput(); cull && cull->contribution.programWords) {
				const auto words = cull->contribution.programWords();
				snapshot.programWords.assign(words.begin(), words.end());
				::DCLF::Portals::UseDrawnPrograms(snapshot.programWords);
			}
			snapshot.bound.assign(objects, {});
			for (std::size_t o = 0; o < objects; ++o) {
				const auto* geometry = snapshot.geometry[o];
				if (!(snapshot.flags[o] & 1) || !geometry)
					continue;
				const auto& b = geometry->worldBound;
				snapshot.bound[o] = { b.center.x, b.center.y, b.center.z, b.radius };
				snapshot.inView[o] = !CornersOutside(snapshot.cullViewProj, snapshot.bound[o]);
			}
		}
		{
			// The claims this frame draws from, by geometry.
			if (const auto set = snapshot.otherTables ? nullptr : Scene::FrameView::Get().FrameClaims()) {
				snapshot.claims.assign(objects, 0);
				for (std::size_t o = 0; o < objects; ++o)
					if (snapshot.geometry[o])
						snapshot.claims[o] = set->PhasesOf(snapshot.geometry[o]);
			}
		}
		setParityFrames.push_back(std::move(snapshot));
	}
}
