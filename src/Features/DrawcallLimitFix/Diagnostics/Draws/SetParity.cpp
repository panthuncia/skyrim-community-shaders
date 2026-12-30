// Set parity. The frame's set against what the GPU drew. Each colour epoch's visibility words are copied to the host after its draws,
// and compared with the CPU's side of that frame once they arrive. It reports members drawn by nobody, double draws, segment
// disagreements, claim mismatches, wrong culls and lost places. A frame the CPU drew has no such words: only its claims and records are checked.

#include "DrawsState.h"
#include "DrawsView.h"
#include "Features/DrawcallLimitFix/Features/Portals/DrawnView.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalPrograms.h"
#include "Features/DrawcallLimitFix/Features/Portals/PortalViews.h"
#include "Features/DrawcallLimitFix/Features/Portals/Portals.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Observers.h"
#include "SceneRenderer/Extensions/CullInputs.h"
#include "SceneRenderer/Observe/DrawEvents.h"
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

		/** @brief The CPU's side of a frame, kept until the frame's copy is read. */
		struct SetParityFrame
		{
			std::optional<ColourCopies::Ticket> ticket;  // the copy still out
			// The GPU's visibility words, by object. Empty when the CPU drew the frame, or when its copy was lost.
			std::vector<std::uint32_t> words;
			std::uint32_t frame = 0;                // the scene step, which the GPU's words carry
			std::uint64_t render = 0;               // the render's ordinal: steps skip the numbers game halves take, so only this tells consecutive renders
			std::vector<std::uint8_t> objectState;  // MainPayload::objectState
			// Per object. Bit 0 in the main set, bit 1 bound, bit 2 alpha tested, bit 3 kObjectMember disagrees with the set,
			// bit 4 a deferred range's object, which only the colour segment culls.
			std::vector<std::uint8_t> flags;
			std::vector<const RE::BSGeometry*> geometry;
			// Keeps every named geometry alive until the readback.
			HeldTables<"draw check readback"> tables;
			std::vector<std::uint32_t> frustumWords;
			// The queries the GPU's cull answered, by object (PortalQueries.hlsli): the bound, program and flags it really used.
			std::vector<std::uint32_t> queries;
			// What a frustum rejection is judged again with: the depth epoch's camera, and the walk's portal program words.
			std::array<float, 16> cullViewProj{};
			std::vector<std::uint32_t> programWords;
			// The draws were built from an older scene than the frame's, whose claims say nothing of them.
			bool otherTables = false;
			// Per object, its phases in the frame's claims. The main claim must equal the set.
			std::vector<std::uint8_t> claims;
		};

		struct SetParityCounts
		{
			std::uint32_t frames = 0, framesWithDamage = 0, skipped = 0;
			std::uint32_t depthOnly = 0, colourOnly = 0, colourUnpublished = 0, memberUndrawn = 0, memberCulled = 0;
			std::uint32_t colourDrawnTotal = 0, depthDrawnTotal = 0;
			std::uint64_t judged = 0;  // objects with a GPU verdict of their frame
			std::uint32_t alphaDepthOnly = 0, alphaColourOnly = 0, alphaMemberUndrawn = 0;
			// Double draws outside the set, and records whose kObjectMember disagrees with the set.
			std::uint32_t outsideDrawn = 0, recordDisagrees = 0;
			std::uint32_t samples = 0;
			// The frustum's rejections, judged again on the CPU with the GPU's queries. Each is culled there too, in view there and
			// flagged, of an object with no place yet, or unjudged.
			std::uint32_t cullsAgreed = 0, wrongCulls = 0, notPlaced = 0, cullsUnjudged = 0;
			// Members whose row had a place and is empty again.
			std::uint32_t lostPlace = 0, lostPlaceSamples = 0;
			std::uint32_t otherTables = 0;  // frames with SetParityFrame::otherTables
			// Main claims outside the set are drawn by nobody. Unclaimed members are drawn twice.
			std::uint32_t claimedOutside = 0, unclaimedMembers = 0, claimSamples = 0;
		};

		/** @brief Render thread. */
		struct SetParityState
		{
			std::deque<SetParityFrame> frames;           // one per frame in flight
			std::optional<ColourCopies::Ticket> ticket;  // the committed epoch's copy
			// The last depth epoch's culling camera with the eye folded in, since set parity projects absolute bounds, and whether it culled.
			std::array<float, 16> depthViewProj{};
			bool depthCulled = false;
			SetParityCounts counts;
			// A resident geometry's last render, and whether its row had a place since it became resident.
			struct Place
			{
				std::uint64_t render = 0;
				bool placed = false;
			};
			ankerl::unordered_dense::map<const RE::BSGeometry*, Place> places;
		};
		SetParityState& ParityState()
		{
			// Never destroyed, so nothing is released at exit.
			static auto* state = new SetParityState();
			return *state;
		}

		/** @brief What an object is to a build, from MainPayload::objectState. */
		std::uint8_t BuildStateOf(const std::vector<std::uint8_t>& a_states, std::size_t a_object)
		{
			return a_object < a_states.size() ? a_states[a_object] : kObjectStateAbsent;
		}

		std::string StateName(const std::vector<std::uint8_t>& a_states, std::size_t a_object)
		{
			switch (const auto state = BuildStateOf(a_states, a_object)) {
			case kObjectStateDrawable:
				return "drawable";
			case kObjectStateDecal:
				return "decal";
			case kObjectStateUnbound:
				return "without bindings";
			case kObjectStateWaiting:
				return "not in the set";
			case kObjectStateUndrawable:
				return "in the set but not drawable";
			case kObjectStateAbsent:
				return "absent";
			default:
				return fmt::format("state {}", state);
			}
		}
	}

	void GrowSetParityCopies(const MainVersionsSealed& a_sealed) { SetParityCopies().Grow(a_sealed.resources, a_sealed.sealed); }

	void AppendSetParityPass(const MainGraphPasses& a_passes) { SetParityCopies().AppendPass(a_passes.resources, a_passes.epoch, a_passes.out); }

	void ReadSetParityCopies(const CullLatchWritten& a_written)
	{
		auto* host = RenderGraphRuntime::Get().Host();
		auto& state = ParityState();
		// The depth pass culls with the same camera and flags.
		float folded[16];
		Draws::FoldCullEye(a_written.latch.viewProj, a_written.latch.cullEye, folded);
		std::copy(std::begin(folded), std::end(folded), state.depthViewProj.begin());
		state.depthCulled = a_written.latch.cullFlags != 0;
		if (!host)
			return;
		const auto run = org::host::CurrentRun(*host);
		for (auto& waiting : state.frames) {
			if (!waiting.ticket || waiting.ticket->lease != run.lease)
				continue;
			if (!ColourCopies::Read(*waiting.ticket, [&](std::span<const std::span<const std::uint32_t>> a_words) {
					waiting.words.assign(a_words[0].begin(), a_words[0].end());
					waiting.frustumWords.assign(a_words[1].begin(), a_words[1].end());
					waiting.queries.assign(a_words[2].begin(), a_words[2].end());
				}))
				++state.counts.skipped;
			waiting.ticket.reset();
		}
		state.ticket = SetParityCopies().TicketOf(run, a_written);
	}

	void CheckSetParity(const MainEpochDone& a_epoch)
	{
		if (!a_epoch.afterDepth)
			return;
		auto& state = ParityState();
		auto& setParityFrames = state.frames;
		auto& counts = state.counts;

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
			for (std::size_t o = 0; o < snapshot.flags.size(); ++o) {
				const std::uint32_t word = o < words.size() ? words[o] : 0u;
				const bool current = drawnByGpu && (word >> Draws::kVisibilityStampShift) == stamp;
				const std::uint32_t verdict = current ? (word & Draws::kVisibilityVerdictMask) : ~0u;
				const bool depthDrawn = current && (word & Draws::kVisibilityDepthDrawn);
				const bool colourDrawn = current && (word & Draws::kVisibilityColourDrawn);
				const std::uint8_t flags = snapshot.flags[o];
				const auto* geometry = snapshot.geometry[o];  // held by snapshot.tables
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
				const bool colourOnly = BuildStateOf(snapshot.objectState, o) == kObjectStateDecal || forward || (flags & 16);
				// Phase 1 stamps the objects it found inside the frustum. Without the stamp the frustum rejected the object.
				const std::uint32_t frustumWord = frustum && o < frustumWords ? frustum[o] : 0u;
				const bool passedFrustum = (frustumWord & Draws::kFrustumStampMask) == stamp;
				counts.recordDisagrees += (flags & 8) ? 1 : 0;
				if (!member && (depthDrawn || colourDrawn)) {
					++counts.outsideDrawn;
					if (counts.samples++ < 40)
						logger::info("[DCLF] set parity, frame {}: drawn outside the set - object {} '{}' ({}{})", snapshot.frame, o, GeometryName(geometry),
							depthDrawn ? "depth" : "", colourDrawn ? " colour" : "");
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
					// Judge a frustum rejection again on the CPU, with the query the GPU answered. The engine's bound and flags may be newer.
					// The program also culls behind occluders and outside portals. In view there means the GPU's cull was wrong.
					if (verdict == Draws::kVisibilityRejectedFinal && frustum && !colourOnly && !passedFrustum) {
						int judged = -1;
						std::string why;
						if (query && placed) {
							if (query[5] & kQueryCornerTested) {
								judged = CornersOutside(snapshot.cullViewProj, asked) ? 0 : 1;
								why = "corner test";
							} else if (!snapshot.programWords.empty()) {
								judged = PortalViews::Visible(snapshot.programWords, query[4], asked.data(), asked[3], query[5], why);
							}
						}
						if (judged == 0) {
							++counts.cullsAgreed;
						} else if (judged < 0) {
							++(query && !placed ? counts.notPlaced : counts.cullsUnjudged);
						} else if (counts.wrongCulls++ < 24) {
							logger::info("[DCLF] set parity, frame {}: culled by the frustum, in view on the CPU ({}) - object {} '{}': bound ({:.0f} {:.0f} {:.0f}) r {:.0f}; build {}",
								snapshot.frame, why, o, GeometryName(geometry), asked[0], asked[1], asked[2], asked[3], StateName(snapshot.objectState, o));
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
					if (geometry && counts.claimSamples++ < 12) {
						const auto& tables = *snapshot.tables;
						const std::uint32_t partner = tables.IsLayer(static_cast<std::uint32_t>(o)) ? tables.layerBase[o] : o < tables.layerOf.size() ? tables.layerOf[o] :
						                                                                                                                                kNoObjectSlot;
						logger::info("[DCLF] set parity, frame {}: {} - object {} '{}' (claims {:#x}{}){}", snapshot.frame,
							claimed ? "claimed, not in the set: drawn by nobody" : "in the set, not claimed", o,
							geometry->name.c_str(), snapshot.claims[o],
							partner == kNoObjectSlot ? std::string() :
													   fmt::format(", {} {} {}", tables.IsLayer(static_cast<std::uint32_t>(o)) ? "layer of" : "base of", partner,
														   partner < snapshot.flags.size() && (snapshot.flags[partner] & 1) ? "in the set" : "not in the set"),
							depthDrawn || colourDrawn ? ", drawn by DCLF" : "");
					}
				}
				// A row stays empty until the engine's first world update of the object. After that it always has a place.
				if (geometry && drawnByGpu && !forward && (flags & 2)) {
					auto& place = state.places[geometry];
					if (place.render + 1 != snapshot.render)
						place.placed = false;
					if (query && member && place.placed && !placed) {
						++counts.lostPlace;
						if (counts.lostPlaceSamples++ < 12)
							logger::info("[DCLF] set parity, frame {}: object {} '{}' lost its place: its row is empty again", snapshot.frame, o,
								geometry->name.c_str());
					}
					place.placed = place.placed || placed;
					place.render = snapshot.render;
				}
				if (!kind)
					continue;
				damaged = true;
				if (counts.samples++ < 40) {
					static constexpr const char* kVerdicts[] = { "occluded (retest)", "visible", "rejected", "no verdict" };
					logger::info("[DCLF] set parity, frame {}: {} - object {} '{}'{}: verdict {}, build {}, {}{}{}", snapshot.frame, kind, o,
						GeometryName(geometry), alpha ? " (alpha tested)" : "", current ? kVerdicts[verdict] : "not this frame's",
						StateName(snapshot.objectState, o),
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
				logger::info(
					"[DCLF] set parity over {} frames: the frustum's rejections judged on the CPU with the GPU's queries: {} culled there too, {} in view{}, "
					"{} not placed yet, {} not judged; {} lost their place{}{}",
					counts.frames, counts.cullsAgreed, counts.wrongCulls, counts.wrongCulls ? " <- WRONG CULLS" : "", counts.notPlaced, counts.cullsUnjudged,
					counts.lostPlace, counts.lostPlace ? " <- LOST PLACE" : "",
					!counts.judged ? kNothingJudged : counts.wrongCulls || counts.lostPlace ? "" :
																							  " <- OK");
				logger::info(
					"[DCLF] set parity over {} frames: the main claims against the set: {} claimed outside it (drawn by nobody), {} members "
					"not claimed ({} frames not compared: they drew an older scene than the claims'){}",
					counts.frames, counts.claimedOutside, counts.unclaimedMembers, counts.otherTables, counts.claimedOutside || counts.unclaimedMembers ? " <- CLAIMS" : " <- OK");
				counts = {};
				// Forget geometries that are gone, so the map stays bounded.
				std::erase_if(state.places, [&](const auto& a_entry) { return a_entry.second.render + 8 < snapshot.render; });
			}
		}

		// Keep this frame's CPU side until its words are in.
		if (setParityFrames.size() >= 8)
			return;
		SetParityFrame snapshot;
		// The frame the epochs drew, not the one the payloads were built in ahead.
		snapshot.frame = Scene::FrameView::Get().SceneStep();
		snapshot.render = Scene::FrameView::Get().RenderSerial();
		snapshot.objectState = a_epoch.payload.objectState;
		// The scene the draws were built from. While a newer scene's builds are prepared, the frame's own tables are ahead of it.
		// Only a publication's tables: the coordinator's own are not the render thread's to hold.
		snapshot.tables = Scene::FrameView::Get().AcceptedTables();
		if (!snapshot.tables)
			return;
		if (const auto* draws = DrawsView::Get().InstalledDraws(); draws && draws->tables) {
			snapshot.otherTables = draws->tables.get() != snapshot.tables.get();
			snapshot.tables = draws->tables;
		}
		snapshot.cullViewProj = state.depthViewProj;
		snapshot.ticket = std::exchange(state.ticket, std::nullopt);
		if (!snapshot.ticket && !Draws::CpuFrame())
			++counts.skipped;
		const auto& tables = *snapshot.tables;
		const std::size_t objects = tables.objects.size();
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
		if (state.depthCulled) {
			// Without a walk, a header with no programs: every bound is the frustum's.
			const auto drawn = ::DCLF::Portals::DrawnPrograms();
			snapshot.programWords = drawn ? drawn->words : std::vector<std::uint32_t>(kPortalHeaderBytes / 4, 0u);
		}
		// The claims this frame draws from, by geometry.
		if (const auto set = snapshot.otherTables ? nullptr : Scene::FrameView::Get().FrameClaims()) {
			snapshot.claims.assign(objects, 0);
			for (std::size_t o = 0; o < objects; ++o)
				if (snapshot.geometry[o])
					snapshot.claims[o] = set->PhasesOf(snapshot.geometry[o]);
		}
		setParityFrames.push_back(std::move(snapshot));
	}
}
