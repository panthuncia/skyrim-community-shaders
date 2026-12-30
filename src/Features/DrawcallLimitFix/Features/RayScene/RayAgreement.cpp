// The agreement check: rays through the depth pass's pixels against the depth it left, and the structures' census. It says whether
// the ray scene holds what the main view draws, where it draws it.

#include "SceneRenderer/Render/Main/Resources.h"

#include "Features/DrawcallLimitFix/Features/FirstPerson/FirstPersonView.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayPoses.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayScene.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayStructures.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayVerify.h"
#include "SceneRenderer/Extensions/Commits.h"
#include "SceneRenderer/Extensions/PassContext.h"
#include "SceneRenderer/Extensions/SceneResources.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Gpu/SetupPrograms.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/Tables.h"

#include "RenderGraph/Fatal.h"
#include "RenderGraph/Native/WorldPass.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Holders.h"

#include <OpenRenderGraph/Host/HostAccess.h>
#include <Render/PassBuilders.h>
#include <Render/RunReadback.h>
#include <Render/RunSlots.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace DCLF::Features::RayScene
{
	// A name of its own, because a unity build puts other files' anonymous namespaces beside this one.
	namespace AgreementCheck
	{
		constexpr float kNearDistance = 1024.0f;
		// At 1920x1080, and in proportion at other sizes.
		constexpr double kMostFront = 200.0, kFrontPixels = 1920.0 * 1080.0;
		constexpr double kMostAlphaEdge = 2.0;           // percent of the surface pixels
		constexpr double kMostAlphaEdgeLod = 4.0;        // likewise, with object LOD in view: at its distance a tree's needles are smaller than a pixel
		constexpr double kMostAlphaEdgeTrees = 5.0;      // percent of the pixels of trees and plants, on top of the others' share
		constexpr std::size_t kFramesPerUndrawn = 10;    // at least, for each frame that never reached the GPU
		constexpr double kLeastSkinShare = 0.002;        // of the pixels: fewer say nothing about a pose
		constexpr double kLeastLandShare = 0.05;         // likewise
		constexpr double kLeastTreeLodShare = 0.005;     // likewise
		constexpr double kMostTreeLodFront = 10.0;       // percent of its pixels: far planes a few pixels wide, whose edges the raster blurs and Tree Wind bends
		constexpr double kLeastPlaced = 99.9;            // percent of a kind of surface's pixels
		constexpr double kLeastFirstPersonMatch = 99.0;  // likewise
		constexpr double kLeastGrassMatch = 65.0;        // likewise, near it
		constexpr double kLeastMovingMatch = 99.9;       // percent of the pixels whose ray hits a moving object that nothing hides

		/** @brief RayAgreementCS.hlsl's constants. */
		struct AgreementConstants
		{
			std::array<float, 16> clipToEye{};
			std::array<float, 3> eye{};
			std::uint32_t placements = 0;
			std::uint32_t size[2] = {};
			std::uint32_t depth = 0, results = 0;
			std::uint32_t stamp = 0;
			float nearDistance = kNearDistance;
			std::uint32_t begin = 0, frame = 0;
			std::uint32_t surface = 0;
			float depthRange = 1.0f;
			std::uint32_t pad[2] = {};
		};
		static_assert(sizeof(AgreementConstants) == 128);

		const SetupPrograms::Compute kProgram{ "DCLF ray scene",
			[] { return ComputeProgram::Desc{ .source = "DrawcallLimitFix/Features/RayScene/RayAgreementCS.hlsl", .constantWords = sizeof(AgreementConstants) / 4 }; }, &Verifying };

		// Words of the results. Must match RayAgreementCS.hlsl.
		enum Word : std::uint32_t
		{
			kStamp,
			kPixels,
			kMatch,
			kFront,
			kEdge,
			kRasterOnly,
			kSky,
			kNearPixels,
			kNearMatch,
			kSampleTotal,
			kActiveInstances,
			kMissingInstances,
			kWaitingInstances,
			kMovingInstances,
			kAlphaEdge,
			kCutoutMatch,
			kMovingPixels,
			kMovingMatch,
			kTileRays,
			kTileHits,
			kFadingPixels,
			kRangedMatch,
			kLodPixels,
			kLodMatch,
			kSkinPixels,
			kSkinMatch,
			kSkinEdge,
			kSwayPixels,
			kSwayMatch,
			kSwayEdge,
			kLandPixels,
			kLandMatch,
			kForeign,         // the rays that ask for solid surfaces, and hit another kind
			kSurfacePixels,   // those of the kind asked for, whose ray nothing solid stops first
			kSurfacePlaced,   // where the object's row puts the triangle
			kSurfaceMatch,    // where the depth is
			kSurfaceNormals,  // with a normal on the triangle's side
			kSurfaceOpacity,  // the sum, in 1 / 255
			kSurfaceRaster,   // pixels with a depth of the camera's viewport
			kSurfaceActive,
			kSurfaceMissing,
			kTreeLodPixels,  // whose ray hits tree LOD, in front of what the raster drew or at it
			kTreeLodMatch,
			kTreeLodActive,
			kTreeLodFront  // in front of what the raster drew, and not in kFront
		};

		enum class Kind : std::uint8_t
		{
			Static,   // everything the main view has is there
			Movers,   // moving objects are where the raster has them. The structures need not be settled.
			Walk,     // the parts of the object LOD shapes that are drawn are there, while they change. Likewise not settled.
			Skins,    // skins and faces have the pose the raster drew, in every one of the frames. Not settled either.
			Sway,     // likewise trees and plants, in the wind
			Land,     // LOD land is lowered where the raster lowers it
			TreeLod,  // the crossed planes of the tree LOD are where the raster has them
			Budget,   // the nearest objects are there, within the budget
			// One kind of surface that a ray must ask for (Surface): it is in view, where its rows put it, and other rays do not find it.
			Blended,
			Effects,
			Water,
			ShadowOnly,
			FirstPerson,  // and it is where the depth has it
			Grass         // likewise, within what the wind moves it
		};
		constexpr std::array<std::string_view, 14> kKindNames{ "static", "movers", "walk", "skins", "sway", "land", "tree-lod", "budget", "blended", "effects", "water", "shadow-only", "first-person", "grass" };  // by Kind
		constexpr Surface SurfaceOf(Kind a_kind) { return a_kind < Kind::Blended ? Surface::Solid : static_cast<Surface>(static_cast<std::uint32_t>(a_kind) - static_cast<std::uint32_t>(Kind::Blended) + 1); }
		static_assert(SurfaceOf(Kind::Effects) == Surface::Effect && SurfaceOf(Kind::Grass) == Surface::Grass);
		constexpr std::string_view NameOf(Kind a_kind) { return kKindNames[static_cast<std::size_t>(a_kind)]; }
		/** @brief Whether a check holds only for a scene that nothing changes. */
		constexpr bool NeedsSettled(Kind a_kind) { return a_kind == Kind::Static || a_kind == Kind::Land || a_kind >= Kind::TreeLod; }
		/** @brief Whether a check judges the worst of several frames. */
		constexpr bool TakesFrames(Kind a_kind) { return a_kind == Kind::Skins || a_kind == Kind::Sway; }

		constexpr std::uint32_t kReadbackRegions = 64;  // checked frames out at a time: a whole burst, however many frames the results take
		constexpr std::uint32_t kCounters = 48, kSamples = 8, kSampleWords = 5;
		constexpr std::uint32_t kWords = kCounters + kSamples * kSampleWords;

		/** @brief The agreement pass's work in one colour epoch, over the same frame's depth run. */
		struct Check
		{
			std::uint32_t region = 0;           // of the readback
			Surface surface = Surface::Solid;   // the one asked for besides
			float depthRange = 1.0f;            // the largest depth of the camera's viewport
			std::shared_ptr<const Run> run;     // the depth epoch's
			BodyCensus bodies;                  // the run's, but for what the choice of the poses adds (WithPoses)
			std::array<float, 16> clipToEye{};  // of the depth pass's camera, by rows
			std::array<float, 3> eye{};         // relative to the run's anchor
			std::array<float, 2> ratio{ 1.0f, 1.0f };
			mutable std::atomic<bool> recorded{ false };  // its readback was recorded
			mutable std::atomic<bool> ended{ false };     // the GPU is done with the epoch, or it was let go
		};

		/** @brief Lives as long as a checked colour epoch's execution, and keeps the depth epoch's, so nothing it traces is freed. */
		struct CheckExecution
		{
			std::shared_ptr<const Check> check;
			std::shared_ptr<const void> depth;
			~CheckExecution() { check->ended.store(true, std::memory_order_release); }
		};

		struct Result
		{
			std::uint32_t stamp = 0;           // the depth run's
			BodyCensus bodies;                 // as that run had them
			std::vector<std::uint32_t> words;  // empty: the frame's colour epoch did not reach the GPU, so there is no picture to compare
		};

		struct Checks
		{
			std::shared_ptr<org::Buffer> results;
			std::shared_ptr<org::RunReadback> readback;
			org::RunSlots<Check> runs;
		};
		Api::SceneResourcesId checksId;  // install

		struct Ask
		{
			Kind kind = Kind::Static;
			double leastMatch = 0.0;   // percent of the pixels that are not sky, of the near ones for "budget", of the
									   // pixels whose ray hits a skin that nothing hides for "skins", and likewise for "sway", "land" and "tree-lod". For a kind
									   // of surface, percent of all pixels that show it
			std::uint32_t frames = 1;  // one after the other
			std::vector<Result> results;
			bool traced = false;  // its frames were asked for
		};
		std::optional<Ask> ask;  // render thread
		TileHits tileHits;       // likewise

		// Render thread. The frames that are checked.
		struct Trace
		{
			std::uint32_t left = 0;                  // that still get a check
			Surface surface = Surface::Solid;        // Check::surface of those
			std::shared_ptr<Check> check;            // from the depth epoch's commit to the colour epoch's
			std::shared_ptr<const void> depth;       // likewise: keeps what the depth run uses
			std::deque<std::shared_ptr<Check>> out;  // those whose results are waited for, oldest first
			bool Done() const { return !left && !check && out.empty(); }
		};
		Trace& trace = *new Trace;  // never destroyed, as the structures it may keep

		// Render thread. For the log: how long meshes have waited to be built.
		struct Backlog
		{
			std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
			std::uint32_t runs = 0, most = 0;
			std::uint64_t peakBytes = 0;
		};
		std::optional<Backlog> backlog;

		struct State
		{
			std::shared_ptr<const Resources> resources;
			std::shared_ptr<const Checks> checks;
			std::shared_ptr<const ComputeProgram> program;
		};
		struct Frame
		{
			std::shared_ptr<const State> state;
			std::uint32_t width = 0, height = 0;
		};
		struct Bindings
		{
			org::DeclaredViewToken depth, results, frame;
		};

		bool Skips(const Frame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.state->checks->runs.Find(a_recording.Run());
		}

		class AgreementPass final : public org::TypedRenderGraphPass<AgreementPass, Frame, Bindings>
		{
		public:
			static constexpr bool kRecordOnWorker = true;

			AgreementPass(std::shared_ptr<const State> a_state, std::shared_ptr<Draws::Resources> a_main) :
				state(std::move(a_state)), main(std::move(a_main)) {}

			Bindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				a_builder.AccelerationStructureRead(*state->resources->top);
				// A trace reads the bottom level structures too, though the shader names only the top level one.
				a_builder.AccelerationStructureRead(state->resources->buildPage);
				(void)a_builder.ShaderResource(*state->resources->objects);
				FrameValues::Get().DeclareReads(a_builder, FrameValues::kReadPlacements);
				return { a_builder.ShaderResource(main->nativeDepth).View(), a_builder.UnorderedAccess(state->checks->results).View(),
					a_builder.ShaderResource(state->resources->frame).View() };
			}
			void Revision(std::vector<std::uint64_t>&) const {}
			Frame Prepare(const Bindings&, const org::PassPrepareContext&) const { return { state, main->width, main->height }; }
			static bool SkipsAtExecution(const Bindings&, const Frame& a_frame, const org::PassRecordContext& a_recording) { return Skips(a_frame, a_recording); }

			static void Record(const Bindings& a_bindings, const Frame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto check = a_frame.state->checks->runs.Find(a_recording.Run());
				if (!check)
					return;
				AgreementConstants constants{ .clipToEye = check->clipToEye, .eye = check->eye, .placements = check->run->placementsIndex, .size = { static_cast<std::uint32_t>(a_frame.width * check->ratio[0] + 0.5f), static_cast<std::uint32_t>(a_frame.height * check->ratio[1] + 0.5f) }, .depth = a_recording.Index(a_bindings.depth), .results = a_recording.Index(a_bindings.results), .stamp = check->run->stamp, .begin = 1, .frame = a_recording.Index(a_bindings.frame), .surface = static_cast<std::uint32_t>(check->surface), .depthRange = check->depthRange };
				const auto dispatch = [&](std::uint32_t a_x, std::uint32_t a_y) {
					a_frame.state->program->Dispatch(a_recording, std::span(reinterpret_cast<const std::uint32_t*>(&constants), sizeof(constants) / 4), a_x, a_y, 1);
				};
				dispatch((kWords + 63) / 64, 1);
				const rhi::GlobalBarrier barrier = rhi::FullMemoryBarrier();
				a_recording.Commands().Barriers({ {}, {}, { &barrier, 1 } });
				constants.begin = 0;
				dispatch((constants.size[0] + 7) / 8, (constants.size[1] + 7) / 8);
			}

		private:
			std::shared_ptr<const State> state;
			std::shared_ptr<Draws::Resources> main;
		};

		struct CopyBindings
		{
			org::ResourceBindingToken results;
		};
		class AgreementReadbackPass final : public org::TypedRenderGraphPass<AgreementReadbackPass, Frame, CopyBindings>
		{
		public:
			static constexpr bool kRecordOnWorker = true;

			AgreementReadbackPass(std::shared_ptr<const State> a_state, std::shared_ptr<Draws::Resources>) :
				state(std::move(a_state)) {}

			CopyBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				return { a_builder.CopySource(state->checks->results) };
			}
			void Revision(std::vector<std::uint64_t>&) const {}
			Frame Prepare(const CopyBindings&, const org::PassPrepareContext&) const { return { state }; }
			static bool SkipsAtExecution(const CopyBindings&, const Frame& a_frame, const org::PassRecordContext& a_recording) { return Skips(a_frame, a_recording); }
			static void Record(const CopyBindings& a_bindings, const Frame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto check = a_frame.state->checks->runs.Find(a_recording.Run());
				if (!check)
					return;
				a_frame.state->checks->readback->RecordCopy(a_recording.Commands(), check->region, 0, a_recording.Resolve(a_bindings.results).GetHandle(), 0, kWords * 4);
				check->recorded.store(true, std::memory_order_release);
			}

		private:
			std::shared_ptr<const State> state;
		};

		double Percent(std::uint64_t a_part, std::uint64_t a_whole) { return a_whole ? 100.0 * static_cast<double>(a_part) / static_cast<double>(a_whole) : 0.0; }

		void LogSamples(const SceneTables& a_tables, const std::vector<std::uint32_t>& a_words)
		{
			for (std::uint32_t i = 0; i < kSamples; ++i) {
				const auto* sample = a_words.data() + kCounters + i * kSampleWords;
				if (!sample[1])
					continue;
				const std::uint32_t slot = sample[1] - 1;
				const bool known = slot < a_tables.objects.size() && IsLive(a_tables, slot) && a_tables.objects[slot].pipelineIndex < a_tables.pipelines.size();
				const auto* pipeline = known ? &a_tables.pipelines[a_tables.objects[slot].pipelineIndex] : nullptr;
				logger::info("[RayScene] agreement: in front at {},{}: slot {} at {:.1f}, the raster at {:.1f} (flags {:08X}, technique {}, raster {:08X}; a cutout's least alpha margin {:.2f}, mip {:.1f})", sample[0] & 0xFFFF,
					sample[0] >> 16, slot, std::bit_cast<float>(sample[2]), std::bit_cast<float>(sample[3]), known ? static_cast<std::uint32_t>(a_tables.objects[slot].flags) : 0u,
					pipeline ? (pipeline->pixelDescriptor >> 24) & 0x3F : 0u, pipeline ? pipeline->rasterFlags : 0u, (sample[4] & 0xFF) / 255.0f, ((sample[4] >> 8) & 0xFF) / 16.0f);
				if (known && IsDeformed(a_tables, slot)) {
					const auto& geometry = a_tables.geometries[a_tables.objects[slot].geometryIndex];
					logger::info("[RayScene] agreement: slot {} is deformed: {} bone rows at {}, stream row {}, drawn ranges {:X}, {} vertices of {} bytes, layout {:016X}", slot,
						BlendsBones(a_tables, slot) ? a_tables.boneRows[slot] : 0u, a_tables.boneOffset[slot], static_cast<std::int32_t>(a_tables.streamRow[slot]), a_tables.drawnRanges[slot],
						VerticesOf(geometry), geometry.vertexStride, geometry.vertexDesc);
				}
			}
		}

		/** @brief Percent of the pixels whose ray hits a skin, or a tree, that nothing hides. */
		double SkinMatch(const std::vector<std::uint32_t>& a_words) { return Percent(a_words[kSkinMatch], a_words[kSkinPixels]); }
		double SwayMatch(const std::vector<std::uint32_t>& a_words) { return Percent(a_words[kSwayMatch], a_words[kSwayPixels]); }
		double FrameMatch(Kind a_kind, const std::vector<std::uint32_t>& a_words) { return a_kind == Kind::Skins ? SkinMatch(a_words) : a_kind == Kind::Sway ? SwayMatch(a_words) :
		                                                                                                                                                       0.0; }

		void Judge(const Ask& a_ask, const Census& a_census, const Result& a_result, std::string a_failed)
		{
			constexpr double kMB = 1024.0 * 1024.0;
			const auto& a_words = a_result.words;
			const auto& bodies = a_result.bodies;
			const std::uint32_t surface = a_words[kPixels] - a_words[kSky];
			const double match = Percent(a_words[kMatch], surface), nearMatch = Percent(a_words[kNearMatch], a_words[kNearPixels]);
			const std::uint32_t built = a_census.built + a_census.compacting + a_census.ready;
			const std::uint32_t eligible = a_census.verdicts[0];
			std::string failed = std::move(a_failed);
			const auto need = [&](bool a_holds, std::string_view a_what) {
				if (!a_holds)
					failed += fmt::format("{}{}", failed.empty() ? "; failed: " : ", ", a_what);
			};
			need(a_words[kPixels] != 0, "no pixels");
			need(!a_words[kForeign], "a surface that was not asked for");
			need(a_words[kFront] <= kMostFront * a_words[kPixels] / kFrontPixels, "front");
			need(100.0 * a_words[kTreeLodFront] <= kMostTreeLodFront * a_words[kTreeLodPixels], "tree LOD in front");
			need(eligible > 0 && a_words[kActiveInstances] > 0, "no instances");
			need(built > 0, "no structures");
			need(!a_census.refused, "refused");
			need(100.0 * a_words[kAlphaEdge] <= (a_ask.kind == Kind::Walk || a_ask.kind == Kind::Land || a_ask.kind == Kind::TreeLod ? kMostAlphaEdgeLod : kMostAlphaEdge) * surface + kMostAlphaEdgeTrees * a_words[kSwayPixels], "alpha edge");
			if (a_ask.kind == Kind::Movers) {
				need(a_words[kMovingInstances] > 0, "nothing moves");
				need(a_words[kMovingPixels] > 0, "no moving pixels");
				need(Percent(a_words[kMovingMatch], a_words[kMovingPixels]) >= kLeastMovingMatch, "moving match");
				need(match >= a_ask.leastMatch, "match");
			} else if (a_ask.kind == Kind::Walk) {
				need(a_census.severalRanges > 0, "no object of several ranges");
				need(a_words[kLodMatch] > 0, "no object LOD in view");
				need(!a_census.uncoveredFrames, "a hole while ranges changed");
				need(a_census.rangeChanges > 0, "no ranges changed");
				need(match >= a_ask.leastMatch, "match");
			} else if (a_ask.kind == Kind::Skins) {
				need(a_words[kSkinPixels] >= kLeastSkinShare * a_words[kPixels], "too few pixels of deformed objects");
				need(SkinMatch(a_words) >= a_ask.leastMatch, "skin match");
				need(!bodies.late, "an object that waits for its rows or first build");
				need(!bodies.noRoom, "a deformed object without a structure");
			} else if (a_ask.kind == Kind::Sway) {
				need(a_words[kSwayPixels] >= kLeastSkinShare * a_words[kPixels], "too few pixels of trees");
				need(bodies.swaying > 0, "no tree has a structure of its own");
				need(SwayMatch(a_words) >= a_ask.leastMatch, "sway match");
				need(!bodies.noRoom, "a deformed object without a structure");
			} else if (a_ask.kind == Kind::Land) {
				need(a_words[kLandPixels] >= kLeastLandShare * a_words[kPixels], "too few pixels of LOD land");
				need(Percent(a_words[kLandMatch], a_words[kLandPixels]) >= a_ask.leastMatch, "land match");
			} else if (a_ask.kind == Kind::TreeLod) {
				need(a_words[kTreeLodPixels] >= kLeastTreeLodShare * a_words[kPixels], "too few pixels of tree LOD");
				need(Percent(a_words[kTreeLodMatch], a_words[kTreeLodPixels]) >= a_ask.leastMatch, "tree LOD match");
				need(!a_words[kMissingInstances], "missing");
			} else if (a_ask.kind == Kind::Budget) {
				need(a_census.pending > 0, "nothing over the budget");
				need(a_words[kNearPixels] != 0, "no near pixels");
				need(nearMatch >= a_ask.leastMatch, "near match");
				need(a_census.arenaBytes + a_census.buildUsed <= BudgetBytes(), "budget");
			} else if (SurfaceOf(a_ask.kind) != Surface::Solid) {
				need(a_words[kSurfacePixels] && Percent(a_words[kSurfacePixels], a_words[kPixels]) >= a_ask.leastMatch, "too few pixels of the surface");
				need(!a_words[kSurfaceMissing], "missing");
				need(Percent(a_words[kSurfacePlaced], a_words[kSurfacePixels]) >= kLeastPlaced, "placed");
				if (a_ask.kind == Kind::FirstPerson)
					need(Percent(a_words[kSurfaceMatch], a_words[kSurfacePixels]) >= kLeastFirstPersonMatch, "at the depth");
				if (a_ask.kind == Kind::Grass)
					need(Percent(a_words[kSurfaceMatch], a_words[kSurfacePixels]) >= kLeastGrassMatch, "at the depth");
			} else {
				need(built == a_census.geometries, "built");
				need(!a_words[kMissingInstances], "missing");
				need(a_census.ready == built, "compacted");
				need(!a_census.pending, "pending");
				need(match >= a_ask.leastMatch, "match");
			}
			std::string surfaceText;
			if (const auto asked = SurfaceOf(a_ask.kind); asked != Surface::Solid) {
				const std::uint32_t pixels = a_words[kSurfacePixels];
				surfaceText = fmt::format("; {}: {} px of the picture, {} placed ({:.2f}%), {} at the depth ({:.2f}%), normals {:.2f}%, mean opacity {:.2f}, {} active, {} missing", RayScene::NameOf(asked), pixels,
					a_words[kSurfacePlaced], Percent(a_words[kSurfacePlaced], pixels), a_words[kSurfaceMatch], Percent(a_words[kSurfaceMatch], pixels), Percent(a_words[kSurfaceNormals], pixels),
					pixels ? a_words[kSurfaceOpacity] / 255.0 / pixels : 0.0, a_words[kSurfaceActive], a_words[kSurfaceMissing]);
				if (asked == Surface::FirstPerson)
					surfaceText += fmt::format(", {} px with a depth of the first person", a_words[kSurfaceRaster]);
				if (asked == Surface::Grass)
					surfaceText += fmt::format(", {} meshes of {} triangles, {:.1f} MB of structures", a_census.grass.meshes, a_census.grass.triangles, a_census.grass.bytes / kMB);
			}
			const auto line = fmt::format(
				"[RayScene] VERIFY {} {}: match {:.2f}% (least {:.2f}%), near match {:.2f}%, bvhFront {} px, edge {} px, alphaEdge {} px, rasterOnly {} px, fading {} px, sky {} px of {}, "
				"cutouts match {} px, movers match {} of {} px, ranges match {} px, object LOD match {} of {} px; instances {} eligible, {} active, {} missing, {} without their texture, {} moving; blas {} of {} built, {} compacted, {} refused, pendingOverBudget {}; {:.1f} MB built, {:.1f} MB compacted, "
				"{:.1f} of {:.1f} MB of pages, {:.1f} MB in the build page; skins match {} of {} px ({:.2f}%, the worst of {} frames), skinEdge {} px, {} deformed objects, {} posed, {} still, {} with an old pose, {} without a structure, {} vertices, {} triangles, {:.1f} MB of structures, {:.1f} MB of positions; sway match {} of {} px ({:.2f}%), swayEdge {} px, {} rigid trees sway, {} rest; LOD land match {} of {} px; tree LOD match {} of {} px ({:.2f}%), {} px in front, {} of its trees, {} meshes of {} triangles; object LOD {} structures ({} structures of several ranges), {:.1f} MB compacted; {} range changes, {} stand-ins now, {} by runs, {} holes; {} px of surfaces not asked for{}{}",
				failed.empty() ? "PASS" : "FAIL", NameOf(a_ask.kind), match, a_ask.leastMatch, nearMatch, a_words[kFront], a_words[kEdge], a_words[kAlphaEdge], a_words[kRasterOnly],
				a_words[kFadingPixels], a_words[kSky], a_words[kPixels], a_words[kCutoutMatch], a_words[kMovingMatch], a_words[kMovingPixels], a_words[kRangedMatch], a_words[kLodMatch], a_words[kLodPixels], eligible, a_words[kActiveInstances], a_words[kMissingInstances],
				a_words[kWaitingInstances], a_words[kMovingInstances], built, a_census.geometries, a_census.ready, a_census.refused, a_census.pending,
				a_census.builtBytes / kMB, a_census.compactedBytes / kMB, a_census.arenaUsed / kMB, a_census.arenaBytes / kMB, a_census.buildUsed / kMB,
				a_words[kSkinMatch], a_words[kSkinPixels], SkinMatch(a_words), a_ask.frames, a_words[kSkinEdge], bodies.objects, bodies.posed, bodies.still, bodies.late, bodies.noRoom, bodies.vertices, bodies.triangles,
				bodies.structureBytes / kMB, bodies.positionBytes / kMB, a_words[kSwayMatch], a_words[kSwayPixels], SwayMatch(a_words), a_words[kSwayEdge], bodies.swaying, bodies.resting, a_words[kLandMatch], a_words[kLandPixels], a_words[kTreeLodMatch], a_words[kTreeLodPixels], Percent(a_words[kTreeLodMatch], a_words[kTreeLodPixels]), a_words[kTreeLodFront], a_words[kTreeLodActive], a_census.treeLod.meshes, a_census.treeLod.triangles, a_census.objectLods, a_census.severalRanges, a_census.objectLodBytes / kMB, a_census.rangeChanges, a_census.standIns, a_census.standInFrames, a_census.uncoveredFrames, a_words[kForeign], surfaceText, failed);
			if (failed.empty())
				logger::info("{}", line);
			else
				logger::error("{}", line);
		}

		void LogFrames(Kind a_kind, const std::vector<Result>& a_results)
		{
			std::string line;
			for (const auto& result : a_results)
				line += fmt::format(" {:.2f}", FrameMatch(a_kind, result.words));
			logger::info("[RayScene] agreement: {} match by frame:{}", NameOf(a_kind), line);
			std::string front;
			for (std::size_t i = 0; i < a_results.size(); ++i)
				if (a_results[i].words[kFront])
					front += fmt::format(" {} px in frame {},", a_results[i].words[kFront], i + 1);
			if (!front.empty())
				logger::info("[RayScene] agreement: in front of the raster:{} of {}", front, a_results.size());
		}

		/** @brief The objects must be in view, or nothing is asked of the check. */
		void SetFirstPersonCamera(Check& a_check, const Run& a_run)
		{
			const auto& frame = FirstPerson::FrameState();
			if (frame.depthFrame != SceneRenderer::Scene::FrameView::Get().SceneStep())
				return;
			// The drawn view projection, by rows and with its jitter: ViewProj of VS_PerFrame.
			std::array<float, 16> clip{};
			std::memcpy(clip.data(), frame.perFrame.data() + 8 * 16, sizeof(clip));
			a_check.clipToEye = ::Snapshot::FrameCamera::Inverse(clip);
			a_check.eye = { frame.eye.x - a_run.anchor[0], frame.eye.y - a_run.anchor[1], frame.eye.z - a_run.anchor[2] };
			a_check.depthRange = IndirectDraws::Get().ViewDepthRange(FirstPerson::gView);
		}

		void SetCamera(Check& a_check, const Run& a_run)
		{
			const auto& block = ::Snapshot::FrameCamera::Main();
			std::array<float, 16> clip{};
			std::memcpy(clip.data(), &block.GetCameraViewProj(), sizeof(clip));
			a_check.clipToEye = ::Snapshot::FrameCamera::Inverse(clip);
			const auto eye = ::Snapshot::FrameCamera::DrawnEye();
			a_check.eye = { eye.x - a_run.anchor[0], eye.y - a_run.anchor[1], eye.z - a_run.anchor[2] };
			const auto& ratio = block.GetDynamicResolutionParams1();
			a_check.ratio = { ratio.x, ratio.y };
			// As the main draws take it.
			a_check.depthRange = ::RenderGraph::Engine::Native::WorldPass::DepthRange(true)[1];
		}

		/** @brief After the ray scene's commit, which made the run. */
		void CommitDepth(const Api::CommitContext& a_commit)
		{
			// The last frame's colour epoch never came.
			if (trace.check) {
				trace.check->ended.store(true, std::memory_order_release);
				trace.out.push_back(std::exchange(trace.check, nullptr));
				trace.depth.reset();
			}
			std::uint32_t region = 0;
			while (std::ranges::any_of(trace.out, [&](const auto& a_out) { return a_out->region == region; }))
				++region;
			if (!trace.left || region >= kReadbackRegions)
				return;
			auto last = NewestRun(a_commit.frame);
			if (!last.run)
				return;
			--trace.left;
			trace.check = std::make_shared<Check>();
			trace.check->region = region;
			trace.check->surface = trace.surface;
			trace.check->bodies = TakeCensus().bodies;
			SetCamera(*trace.check, *last.run);
			trace.check->run = std::move(last.run);
			trace.depth = std::move(last.owner);
		}

		void CommitColour(const Api::CommitContext& a_commit)
		{
			auto check = std::exchange(trace.check, nullptr);
			auto depth = std::exchange(trace.depth, nullptr);
			const auto* checks = Extensions::SceneResourcesOf<Checks>(a_commit.scene, checksId);
			auto* host = RenderGraphRuntime::Get().Host();
			if (!check || !checks || !host)
				return;
			if (check->surface == Surface::FirstPerson)
				SetFirstPersonCamera(*check, *check->run);
			trace.out.push_back(check);
			auto execution = std::make_shared<CheckExecution>();
			execution->check = check;
			execution->depth = std::move(depth);
			a_commit.executionOwners.push_back(std::move(execution));
			checks->runs.Store(org::host::CurrentRun(*host), std::shared_ptr<const Check>(std::move(check)));
		}

		/** @brief Takes the results the GPU is done with, in order. */
		void TakeResults(const Checks& a_checks)
		{
			while (!trace.out.empty() && trace.out.front()->ended.load(std::memory_order_acquire)) {
				const auto check = std::move(trace.out.front());
				trace.out.pop_front();
				const std::uint32_t stamp = check->run->stamp;
				Result result{ stamp, WithPoses(check->bodies, *check->run), {} };
				const bool recorded = check->recorded.load(std::memory_order_acquire);
				if (recorded) {
					result.words.resize(kWords);
					a_checks.readback->ReadRegion(check->region, [&](const std::byte* a_bytes) { std::memcpy(result.words.data(), a_bytes, result.words.size() * 4); });
				}
				if (!recorded || result.words[kStamp] != stamp) {
					logger::info("[RayScene] agreement: no answer for run {}: {}", stamp, recorded ? fmt::format("the GPU never wrote it, the last was run {}", result.words[kStamp]) : "its colour epoch was let go");
					result.words.clear();
				}
				ask->results.push_back(std::move(result));
			}
		}

		void NoteBacklog(const Census& a_census)
		{
			if (a_census.pending) {
				if (!backlog)
					backlog.emplace();
				++backlog->runs;
				backlog->most = std::max(backlog->most, a_census.pending);
				backlog->peakBytes = std::max(backlog->peakBytes, a_census.arenaBytes);
			} else if (const auto ended = std::exchange(backlog, std::nullopt)) {
				const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - ended->since).count();
				if (seconds >= 1.0)
					logger::info("[RayScene] caught up: at most {} meshes waited, for {} runs and {:.1f} s; at most {:.1f} MB of pages", ended->most, ended->runs, seconds, ended->peakBytes / 1048576.0);
			}
		}

		/** @brief Once the structures settled, one frame with the agreement pass answers the check. */
		void Commit(const Api::CommitContext& a_commit)
		{
			if (a_commit.kind == Api::CommitKind::Colour)
				CommitColour(a_commit);
			if (a_commit.kind != Api::CommitKind::Depth)
				return;
			CommitDepth(a_commit);
			const auto census = TakeCensus();
			NoteBacklog(census);
			if (!ask)
				return;
			const auto* checks = Extensions::SceneResourcesOf<Checks>(a_commit.scene, checksId);
			if (!checks) {
				logger::error("[RayScene] VERIFY FAIL {}: the ray scene is unavailable", NameOf(ask->kind));
				ask.reset();
				return;
			}
			if (!ask->traced) {
				if (trace.Done() && (!NeedsSettled(ask->kind) || census.settled)) {
					trace.left = ask->frames;
					trace.surface = SurfaceOf(ask->kind);
					ask->traced = true;
				}
				return;
			}
			TakeResults(*checks);
			if (!trace.Done())
				return;
			// Asked again when no frame was drawn, or when the scene moved on while the run was out: what it saw was not settled.
			const bool drawn = std::ranges::any_of(ask->results, [](const Result& a_result) { return !a_result.words.empty(); });
			if (!drawn || (NeedsSettled(ask->kind) && !census.settled)) {
				ask->traced = false;
				ask->results.clear();
				return;
			}
			std::string failed;
			for (std::size_t i = 1; i < ask->results.size(); ++i)
				if (ask->results[i].stamp != ask->results[i - 1].stamp + 1) {
					failed = fmt::format("; failed: frames left out between runs {} and {}", ask->results[i - 1].stamp, ask->results[i].stamp);
					break;
				}
			if (const auto undrawn = std::erase_if(ask->results, [](const Result& a_result) { return a_result.words.empty(); })) {
				logger::info("[RayScene] agreement: {} of the frames were not drawn", undrawn);
				if (undrawn * kFramesPerUndrawn > ask->results.size())
					failed += fmt::format("{}too many frames not drawn", failed.empty() ? "; failed: " : ", ");
			}
			const auto& worst = *std::ranges::min_element(ask->results, {}, [&](const Result& a_result) { return FrameMatch(ask->kind, a_result.words); });
			if (TakesFrames(ask->kind)) {
				LogFrames(ask->kind, ask->results);
				const auto& front = *std::ranges::max_element(ask->results, {}, [](const Result& a_result) { return a_result.words[kFront]; });
				if (&front != &worst)
					LogSamples(a_commit.tables, front.words);
			}
			tileHits = { worst.words[kTileRays], worst.words[kTileHits] };
			LogSamples(a_commit.tables, worst.words);
			Judge(*ask, census, worst, std::move(failed));
			ask.reset();
		}

		/** @brief A check that is out goes with the world. */
		void EndWorld()
		{
			trace = {};
			backlog.reset();
			DropPoseCheck();
		}
		[[maybe_unused]] const bool g_checkHolders = ::Snapshot::Holders::Register({ .name = "DCLF.RayScene.Checks", .bound = ::Snapshot::Holders::Bound::World, .side = ::Snapshot::Holders::Side::Render, .count = [] { return ::Snapshot::Holders::Count{ .items = trace.out.size() + (trace.check ? 1 : 0) }; }, .holds = "a frame the agreement check compares, with its depth run", .end = &EndWorld, .endSide = ::Snapshot::Holders::Side::Render, .order = ::Snapshot::Holders::EndOrder::IndirectDraws });

		std::shared_ptr<void> SetupChecks(Api::SceneResourcesSetup& a_setup)
		{
			if (!Available(a_setup.device))
				return nullptr;
			auto made = std::make_shared<Checks>();
			made->results = a_setup.StructuredBuffer(kWords, 4, "RayScene::Agreement", true);
			made->readback = org::RunReadback::CreateRegions("RayScene::AgreementReadback", kWords * 4, kReadbackRegions, ::RenderGraph::FatalHandler("DCLF ray scene"));
			a_setup.Plain(made->results);
			return made;
		}

		std::shared_ptr<const void> Setup(const Api::PassSetup& a_setup)
		{
			auto resources = ResourcesOf(a_setup.scene);
			auto checks = Extensions::SharedSceneResourcesOf<Checks>(a_setup.scene, checksId);
			if (!resources || !checks)
				return nullptr;
			auto state = std::make_shared<State>();
			state->resources = std::move(resources);
			state->checks = std::move(checks);
			state->program = kProgram.Get();
			return state;
		}

		template <class Pass>
		std::shared_ptr<org::RenderPass> Make(const Api::PassContext& a_context)
		{
			auto state = a_context.State<State>();
			return state ? std::make_shared<Pass>(std::move(state), a_context.Main()) : nullptr;
		}

		template <class Pass>
		void RegisterPass(Api::InstallContext& a_context, std::string_view a_key, std::string_view a_name, Api::PassKind a_kind)
		{
			a_context.RegisterPass({ .key = a_key, .passName = a_name, .kind = a_kind, .make = &Make<Pass>, .setup = Verifying() ? &Setup : nullptr, .cpuPipeline = true, .recordAtExecution = true, .gpuLate = true, .present = &Verifying });
		}
	}

	void RegisterAgreement(Api::InstallContext& a_context)
	{
		AgreementCheck::RegisterPass<AgreementCheck::AgreementPass>(a_context, "ray-scene.agreement", "cs.dclf.ray-scene.agreement", Api::PassKind::Compute);
		AgreementCheck::RegisterPass<AgreementCheck::AgreementReadbackPass>(a_context, "ray-scene.agreement-readback", "cs.dclf.ray-scene.agreement-readback", Api::PassKind::Copy);
		if (!Verifying())
			return;
		AgreementCheck::checksId = a_context.RegisterSceneResources({ .name = "ray scene agreement", .setup = &AgreementCheck::SetupChecks });
		a_context.RegisterCommitHook({ .name = "ray scene agreement", .commit = &AgreementCheck::Commit });
	}

	bool AskVerify(const std::string& a_arg, std::string& a_error)
	{
		const auto colon = a_arg.find(':');
		const auto name = a_arg.substr(0, colon);
		using AgreementCheck::Kind;
		if (name == "poses") {
			double mostIdle = 1.0;
			std::uint32_t frames = 60;
			if (colon != std::string::npos) {
				const auto* const end = a_arg.data() + a_arg.size();
				auto [at, error] = std::from_chars(a_arg.data() + colon + 1, end, mostIdle);
				if (error == std::errc{} && at != end && *at == ':')
					at = std::from_chars(at + 1, end, frames).ptr;
				if (error != std::errc{} || at != end || !frames) {
					a_error = fmt::format("'{}' has no share after its colon", a_arg);
					return false;
				}
			}
			AskPoseCheck(mostIdle, frames);
			return true;
		}
		const auto kind = std::ranges::find(AgreementCheck::kKindNames, name);
		AgreementCheck::Ask made{ .kind = static_cast<Kind>(kind - AgreementCheck::kKindNames.begin()) };
		if (kind == AgreementCheck::kKindNames.end()) {
			a_error = fmt::format("'{}' is not a ray scene check: static[:<least match %>], movers[:<least match %>], walk[:<least match %>], skins[:<least match %>[:<frames>]], sway[:<least match %>[:<frames>]], land[:<least match %>], poses[:<most posed for nothing %>[:<frames>]], tree-lod[:<least match %>], budget[:<least near match %>], blended, effects, water, shadow-only, first-person or grass[:<least share of the picture in %>]", a_arg);
			return false;
		}
		if (colon != std::string::npos) {
			const auto* const end = a_arg.data() + a_arg.size();
			const auto [at, error] = std::from_chars(a_arg.data() + colon + 1, end, made.leastMatch);
			const char* last = at;
			if (error == std::errc{} && at != end && *at == ':' && AgreementCheck::TakesFrames(made.kind))
				last = std::from_chars(at + 1, end, made.frames).ptr;
			if (error != std::errc{} || last != end || !made.frames) {
				a_error = fmt::format("'{}' has no share after its colon", a_arg);
				return false;
			}
		}
		AgreementCheck::ask = std::move(made);
		return true;
	}

	TileHits LastTileHits() { return AgreementCheck::tileHits; }

	bool VerifyAnswered() { return !AgreementCheck::ask && PoseCheckAnswered(); }
}
