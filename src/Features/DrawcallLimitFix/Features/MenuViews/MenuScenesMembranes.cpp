// The world's and first person's membranes: the passes of effect data on Lighting shapes, computed as the menu scenes' are
// (MenuScenesNative.cpp). The world's are drawn into kMAIN at the end of the opaque pass, first person's by its colour epoch between its
// opaque and its blended draws. The game half copies what they read into the frame ticket.

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/DrawcallLimitFix/Features/Fades/FadeWriters.h"
#include "Features/DrawcallLimitFix/Features/FirstPerson/FirstPersonView.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuScenes.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuViews.h"
#include "SceneRenderer/EngineAccess/Capture/EffectDataShapes.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/Capture/SceneEvents.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/Family/DrawHelpers.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Extensions/MaterialPorts.h"
#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Extensions/Views.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Handoff/ShadowViews.h"
#include "SceneRenderer/Render/Direct/Cull.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Render/IndirectDraws.h"
#include "SceneRenderer/Render/Resources/GpuLayouts.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/Tables.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "SceneRenderer/Shading/MaterialPort.h"
#include "Snapshot/ShadowCameras.h"

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Globals.h"
#include "RenderGraph/Native/WorldPass.h"
#include "SceneRenderer/Render/Dropped.h"
#include "Snapshot/EngineReads.h"
#include "State.h"
#include "Utils/Logging.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

namespace DCLF::Features::MenuViews::Scenes::Native
{
	namespace
	{
		/** @brief A view's membrane refusals, each reason logged once, and the first render with draws. */
		struct MembraneLog
		{
			const char* what;  // whose membranes, for the log
			std::vector<std::string> refused;
			std::vector<std::string> skipped;
			bool leftOutLogged = false;
			bool drawnLogged = false;

			/** @brief Logs a_why once: a reason a frame draws none, with the frame's effect count. */
			void Skipped(const char* a_why, std::size_t a_shapes)
			{
				if (std::ranges::find(skipped, std::string(a_why)) != skipped.end())
					return;
				skipped.emplace_back(a_why);
				logger::info("[DCLF] {} membranes: a frame draws none: {} ({} shapes with effect data)", what, a_why, a_shapes);
			}

			/** @brief Logs a membrane left out for a reason not logged before. */
			void Refuse(const RE::BSGeometry& a_geometry, const char* a_why, const std::string& a_detail)
			{
				const char* name = a_geometry.name.c_str() ? a_geometry.name.c_str() : "?";
				if (LeftOut(a_why)) {
					if (!std::exchange(leftOutLogged, true))
						logger::info("[DCLF] {} membranes: {} is left out of this frame: {} ({})", what, name, a_why, a_detail);
					return;
				}
				NoteDropped("membranes", a_why, name);
				if (std::ranges::find(refused, std::string(a_why)) != refused.end() || refused.size() >= 32)
					return;
				refused.emplace_back(a_why);
				logger::warn("[DCLF] {} membranes: {} is not drawn: {} ({}); further membranes refused for this reason are not logged", what, name, a_why, a_detail);
			}

			/** @brief Logs the first frame with draws: a_draws of a_found membranes, which a_taken says were handed on. */
			void Drawn(std::size_t a_found, std::size_t a_draws, bool a_taken)
			{
				if (a_draws && !std::exchange(drawnLogged, true))
					logger::info("[DCLF] {} membranes: the first render with membranes: {} draws of {} geometries{}", what, a_draws, a_found,
						a_taken ? "" : " (its client cannot take them; nothing drawn)");
			}
		};

		MembraneLog& WorldLog()
		{
			static MembraneLog log{ .what = "world" };
			return log;
		}

		MembraneLog& FirstPersonLog()
		{
			static MembraneLog log{ .what = "first-person" };
			return log;
		}

		/**
		 * @brief The inputs the world's membranes are computed from: the per-frame block's eye (posAdjust) and previous eye, which the
		 * world's rows are relative to, the world scene node's fog, and the frame camera. The fog is the frame's technique inputs'
		 * (FrameGlobals, the game half's).
		 */
		Inputs SampleWorldInputs()
		{
			Inputs in;
			const auto& frame = Snapshot::FrameCamera::Main();
			const auto& eye = frame.GetCameraPosAdjust();
			const auto& previous = frame.GetCameraPreviousPosAdjust();
			in.eye = { eye.x, eye.y, eye.z };
			in.previousEye = { previous.x, previous.y, previous.z };
			in.technique = FrameGlobals::Current().technique;
			in.camera = Snapshot::FrameCamera::View();
			// The driver's RenderWorld writes no shadow state, so the world pass's viewport, the render size and the depth window it draws
			// in, comes from CS's frame.
			static_assert(sizeof(globals::FrameBuffer) == kFrameBytes, "the per-frame block is 45 rows");
			in.frameBlock = std::as_bytes(std::span(&frame, 1));
			in.viewport = Family::FrameViewport(kMainTarget, static_cast<std::int32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN), 0,
				::RenderGraph::Engine::Native::WorldPass::InShiftWindow());
			return in;
		}

		/**
		 * @brief The inputs first person's membranes are computed from: the block and eyes its depth epoch took this frame
		 * (FirstPerson::FirstPersonFrame), so that a shell lies on the arms its colour draws, and its depth range in front of the world's.
		 */
		Inputs SampleFirstPersonInputs()
		{
			auto in = SampleWorldInputs();
			const auto& frame = FirstPerson::FrameState();
			static_assert(std::tuple_size_v<decltype(frame.perFrame)> >= kFrameBytes, "first person's block starts with the per-frame block");
			in.frameBlock = std::span<const std::byte>(frame.perFrame).first(kFrameBytes);
			globals::FrameBuffer block;
			std::memcpy(&block, in.frameBlock.data(), kFrameBytes);
			const auto& eye = block.CameraPosAdjust;
			const auto& previous = block.CameraPreviousPosAdjust;
			in.eye = { eye.x, eye.y, eye.z };
			in.previousEye = { previous.x, previous.y, previous.z };
			in.viewport.depthRange = { 0.0f, IndirectDraws::Get().ViewDepthRange(FirstPerson::gView) };
			return in;
		}

		/**
		 * @brief A membrane as the game half copies it (TicketPart::Membranes): the geometry, held for its buffers, and the
		 * values MembraneFacts reads that the game changes. The render half reads only this copy.
		 */
		struct MembraneCopy
		{
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::BSTSmartPointer<RE::BSEffectShaderData> heldData;                                          // holds the effect data's textures
			alignas(RE::BSEffectShaderData) std::array<std::byte, sizeof(RE::BSEffectShaderData)> data{};  // its values this update
			RE::NiPointer<RE::NiSourceTexture> normalTexture, diffuseTexture;
			std::array<float, 4> textureTransform{};
			float scale = 1.0f;  // the geometry's world scale
			RE::NiBound worldBound, fadeBound;
			std::uint64_t flags = 0;
			bool material = false, fade = false, alpha = false;
			std::uint16_t alphaFlags = 0;
			std::uint8_t alphaThreshold = 0;
			bool skinned = false;
			bool fadedOut = false;  // under a node whose last fade event left it faded out (WrittenFadeHides)
			ShapeFacts shape;       // the buffers the render half draws, held so RaceMenu's swap of a skin cannot free them first
		};

		/** @brief A game update's membranes (TicketPart::Membranes). */
		struct MembraneCapture
		{
			std::vector<MembraneCopy> world, firstPerson;  // first person's are those under its skeleton, which its view draws
			std::size_t shapes = 0;                        // the listed shapes, shown or not
		};

		/** @brief The facts a copied membrane gives: pointers into a_copy. Its place is its scene object's (PlaceOf). */
		MembraneFacts FactsOf(const MembraneCopy& a_copy)
		{
			MembraneFacts f;
			f.geometry = a_copy.geometry.get();
			f.data = reinterpret_cast<const RE::BSEffectShaderData*>(a_copy.data.data());  // lifetime-ok: a_copy's own bytes
			f.bound = a_copy.worldBound;
			f.flags = a_copy.flags;
			f.lighting = true;
			f.material = a_copy.material;
			f.fadeBound = a_copy.fade ? &a_copy.fadeBound : nullptr;
			f.normalTexture = a_copy.normalTexture.get();
			f.diffuseTexture = a_copy.diffuseTexture.get();
			f.textureTransform = a_copy.textureTransform;
			f.alpha = a_copy.alpha;
			f.alphaFlags = a_copy.alphaFlags;
			f.alphaThreshold = a_copy.alphaThreshold;
			f.shape = &a_copy.shape;
			return f;
		}

		/** @brief Copies a_geometry's membrane facts into a_out on the game half. False when it makes no membrane pass. */
		bool CopyMembrane(RE::BSGeometry& a_geometry, MembraneCopy& a_out)
		{
			// Qualified: the copy's FactsOf above hides the geometry's.
			const auto live = Native::FactsOf(a_geometry);
			if (!MembranePassOf(live))
				return false;
			const auto& runtime = a_geometry.GetGeometryRuntimeData();
			const auto* property = netimmerse_cast<const RE::BSLightingShaderProperty*>(runtime.shaderProperty.get());
			a_out.geometry.reset(&a_geometry);
			a_out.heldData = property->effectData;
			std::memcpy(a_out.data.data(), live.data, sizeof(RE::BSEffectShaderData));
			if (const auto* material = static_cast<const RE::BSLightingShaderMaterialBase*>(property->material)) {  // lifetime-ok: the property holds its material
				a_out.normalTexture = material->normalTexture;
				a_out.diffuseTexture = material->diffuseTexture;
			}
			a_out.textureTransform = live.textureTransform;
			a_out.scale = a_geometry.world.scale;
			a_out.worldBound = a_geometry.worldBound;
			a_out.flags = live.flags;
			a_out.material = live.material;
			a_out.fade = live.fadeBound != nullptr;
			if (live.fadeBound)
				a_out.fadeBound = *live.fadeBound;
			a_out.alpha = live.alpha;
			a_out.alphaFlags = live.alphaFlags;
			a_out.alphaThreshold = live.alphaThreshold;
			a_out.shape = ShapeFactsOf(a_geometry);
			a_out.skinned = runtime.skinInstance != nullptr;
			return true;
		}

		enum class Shown
		{
			No,
			World,
			FirstPerson,  // under its skeleton
		};

		/**
		 * @brief Where a_geometry is shown, by its parents: not under a hidden one, one that faded away or an unselected switch child. The first-person skeleton
		 * counts whatever its own hidden bit says: the game hides it between its passes, and its view's set tells whether it is drawn.
		 * @param a_fadedOut Set when one of its parents has faded out, as far as the fade events that came back say.
		 */
		Shown ShownIn(const RE::BSGeometry& a_geometry, const RE::NiAVObject* a_firstPerson, bool& a_fadedOut)
		{
			const RE::NiAVObject* child = nullptr;
			std::uint32_t depth = 0;
			for (const RE::NiAVObject* at = &a_geometry; at && depth < SceneRenderer::Engine::kMaxParentDepth; child = at, at = at->parent, ++depth) {  // lifetime-ok: the main thread, on a held shape: a detach clears the parent
				if (FadedAway(*at))
					return Shown::No;
				if (at == a_firstPerson)
					return Shown::FirstPerson;
				if (at->GetFlags().any(RE::NiAVObject::Flag::kHidden))
					return Shown::No;
				a_fadedOut = a_fadedOut || Fades::WrittenFadeHides(*at);
				if (const auto* switchNode = child ? netimmerse_cast<const RE::NiSwitchNode*>(at) : nullptr) {
					const auto index = switchNode->GetSwitchRuntimeData().index;
					const auto& children = const_cast<RE::NiSwitchNode*>(switchNode)->GetChildren();
					if (index < 0 || static_cast<std::size_t>(index) >= children.size() || children[static_cast<std::uint16_t>(index)].get() != child)
						return Shown::No;
				}
			}
			return Shown::World;
		}

		/**
		 * @brief The game half (TicketPart::Membranes): the shown shapes with effect data (EffectDataShapes.h), copied, whoever gave it to
		 * them: a shader effect or a plugin. Frustum culling is the render half's, with the frame camera. First person's parts take none,
		 * as its own draws don't. Whichever thread lets a capture go, its references are dropped on the engine lane.
		 */
		std::shared_ptr<const void> CaptureMembranes()
		{
			const auto list = EffectDataShapes::Take();
			// The shapes whose data has a block-out texture. It can come and go while the data stays, and it decides how the shape itself is
			// drawn (DeriveForward), so its record is taken again then.
			static ankerl::unordered_dense::set<const RE::BSGeometry*> hosts;
			if (!list) {
				hosts.clear();
				return nullptr;
			}
			// A shape that left the list may be freed, and another made at its address.
			static std::uint64_t version = 0;
			if (std::exchange(version, list->version) != list->version) {
				ankerl::unordered_dense::set<const RE::BSGeometry*> listed;
				for (const auto& shape : list->shapes)
					if (hosts.contains(shape.get()))
						listed.insert(shape.get());
				hosts = std::move(listed);
			}
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			const auto* firstPerson = player ? player->Get3D(true) : nullptr;
			CS_ENGINE_READ_MARK(Scene, CapturePoint);
			const std::shared_ptr<MembraneCapture> out(new MembraneCapture, [](MembraneCapture* a_capture) {
				SceneRenderer::EngineReleases::PushOwner(std::shared_ptr<MembraneCapture>(a_capture));
			});
			out->shapes = list->shapes.size();
			for (const auto& shape : list->shapes) {
				const auto* lighting = netimmerse_cast<const RE::BSLightingShaderProperty*>(shape->GetGeometryRuntimeData().shaderProperty.get());
				if (!lighting || !lighting->effectData) {
					EffectDataShapes::NoteCleared(*list, *shape);
					continue;
				}
				if (const bool host = lighting->effectData->blockOutTexture != nullptr; host != hosts.contains(shape.get())) {
					if (host)
						hosts.insert(shape.get());
					else
						hosts.erase(shape.get());
					Scene::PushPropertyUpdate(shape->GetGeometryRuntimeData().shaderProperty.get(), SceneCapture::PropertyRecord::kEffectData);
				}
				MembraneCopy copy;
				const auto shown = ShownIn(*shape, firstPerson, copy.fadedOut);
				if (shown != Shown::No && CopyMembrane(*shape, copy))
					(shown == Shown::FirstPerson ? out->firstPerson : out->world).push_back(std::move(copy));
			}
			return out;
		}

		/** @brief a_geometry's object slot in a_tables, or ~0u. Render thread. */
		std::uint32_t ObjectSlotOf(const SceneTables& a_tables, const RE::BSGeometry* a_geometry)
		{
			// Objects keep their slots, so the last frame's is nearly always right and the column is searched only for a new glow.
			static ankerl::unordered_dense::map<const RE::BSGeometry*, std::uint32_t> known;
			const auto& objects = a_tables.objectGeometry;
			if (const auto it = known.find(a_geometry); it != known.end() && it->second < objects.size() && objects[it->second] == a_geometry)
				return it->second;
			const auto found = std::ranges::find(objects, a_geometry);
			if (found == objects.end())
				return ~0u;
			if (known.size() >= 1024)
				known.clear();
			return known[a_geometry] = static_cast<std::uint32_t>(found - objects.begin());
		}

		/**
		 * @brief Whether the world's draws leave out a_slot's object because its fade node faded out: past its fade distance, or by its
		 * fadeAmount. This asks the fade stage's newest answer. This render's may still be on its way, and then a shell goes one render
		 * after its body. While the GPU decides the fades the stage steps only the actors. The shell of any other root goes by a_captured,
		 * what the fade events had written to its nodes at the capture, a few renders after its body.
		 */
		bool FadedOut(const SceneTables& a_tables, std::uint32_t a_slot, bool a_captured)
		{
			const auto frame = Direct::LatestCullFrame();
			const auto list = SceneRenderer::Extensions::RootListOf(a_tables);
			const auto root = list.RootOf(a_slot);
			if (root >= list.rows.size())
				return false;
			// Not stepped by the stage, or listed since then.
			if (!frame || root >= frame->rootWords.size() || root >= frame->rootGenerations.size() ||
				frame->rootGenerations[root] != list.rows[root].generation)
				return a_captured;
			const auto word = frame->rootWords[root];
			if (word & Direct::kRootServiced)
				return !(word & Direct::kRootDrawn);
			// Out of view in that render: its fade is where it was left.
			if (root >= frame->rootStates.size())
				return a_captured;
			return (word & Direct::kRootListed) && !(frame->rootStates[root].currentFade > 0.0f);
		}

		/**
		 * @brief Points a_facts at the scene object of a_copy's geometry: the vertex stage reads the placement and palettes the scene's own
		 * passes draw that object with in this render, so the glow passes its depth test. Both are the frame's blend of the last two poses
		 * (Motion Interpolation), which its upload job may still be writing: only the slot is known here. A dynamic shape's positions are
		 * copied. Null when placed, else why not.
		 */
		const char* PlaceOf(const MembraneCopy& a_copy, MembraneFacts& a_facts, EffectObjectRows& a_out, Run& a_run)
		{
			const auto& tables = Scene::FrameView::Get().GetTables();
			const auto slot = ObjectSlotOf(tables, a_copy.geometry.get());
			a_out.placements = FrameValues::Get().PlacementsIndex();
			// First person's own fade nodes are not the world camera's to fade.
			if (slot == ~0u || !a_out.placements || (a_run.view != View::FirstPersonMembrane && FadedOut(tables, slot, a_copy.fadedOut)))
				return kNotDrawn;
			a_out.slot = slot;
			if (a_copy.skinned) {
				a_out.palettes = FrameValues::Get().PalettesIndex();
				a_out.paletteRows = slot < tables.boneRows.size() ? tables.boneRows[slot] : 0u;
				if (!a_out.palettes || !a_out.paletteRows)
					return kNotDrawn;
				const auto at = PaletteRowsOf(tables.boneOffset[slot], a_out.paletteRows);
				a_out.currentPalette = at.current;
				a_out.previousPalette = at.previous;
			}
			a_facts.object = &a_out;
			if (a_copy.geometry->GetType().get() == RE::BSGeometry::Type::kDynamicTriShape) {
				const std::uint32_t stream = slot < tables.streamRow.size() ? tables.streamRow[slot] : ~0u;
				if (stream >= tables.streamRows.size() || !tables.streamRows[stream].vertices)
					return kNoPositions;
				const auto& positions = tables.streamRows[stream];
				a_facts.positionsAt = a_run.Append(std::as_bytes(std::span<const float>(positions.vertices, std::size_t(positions.count) * 4)));
			}
			return nullptr;
		}

		/**
		 * @brief The run of a_view that draws a_geometries into a_targets, computed from a_in: the plain membranes, then the holes of the
		 * block-out textures, then those textures' membranes. A draw CS cannot compute is left out and logged. The main and the first-person
		 * accumulator don't sort by closest point (their +0x51 is 0).
		 */
		std::shared_ptr<Run> ComputeRun(View a_view, const Inputs& a_in, std::span<const MembraneCopy* const> a_geometries,
			const std::array<std::int32_t, kMaxColours>& a_targets, MembraneLog& a_log)
		{
			constexpr bool kClosestPoint = false;
			auto run = std::make_shared<Run>();
			run->view = a_view;
			std::uint32_t frame = ~0u;
			// The world's membranes draw before both passes that fog kMAIN. Those with holes draw after them and keep their own fog.
			// First person's draw after them too, at the arms.
			const std::uint32_t fog = a_view == View::WorldMembrane       ? EffectObjectRows::kNoVanilla | EffectObjectRows::kNoMedium :
			                          a_view == View::FirstPersonMembrane ? EffectObjectRows::kNoMedium :
			                                                                0u;
			struct Placed
			{
				MembraneFacts facts;
				EffectObjectRows object;
			};
			std::deque<Placed> cut;
			std::string detail;
			const auto add = [&](const MembraneFacts& a_facts, bool a_holes) {
				detail.clear();
				if (const char* why = a_holes ? AddHoles(a_in, a_facts, true, a_targets, *run, frame, detail) :
				                                AddMembrane(a_in, a_facts, true, kClosestPoint, a_targets, *run, frame, detail))
					a_log.Refuse(*a_facts.geometry, why, detail);
			};
			for (const auto* copy : a_geometries) {
				Placed placed{ .facts = FactsOf(*copy) };
				if (const char* why = PlaceOf(*copy, placed.facts, placed.object, *run)) {
					a_log.Refuse(*placed.facts.geometry, why, {});
					continue;
				}
				placed.object.fog = fog;
				if (CutsHoles(placed.facts)) {
					cut.push_back(placed);
					cut.back().facts.object = &cut.back().object;
				} else
					add(placed.facts, false);
			}
			for (const bool holes : { true, false })
				for (const auto& placed : cut)
					add(placed.facts, holes);
			return run;
		}
	}

	void RegisterMembranesCapture()
	{
		RegisterTicketPart(TicketPart::Membranes, &CaptureMembranes);
	}

	namespace
	{
		/** @brief Draws the world's membranes that cut holes (a_cut), or the others, as a_view's run. */
		void RenderWorld(View a_view, bool a_cut)
		{
			const auto* captured = static_cast<const MembraneCapture*>(TicketPartOf(TicketPart::Membranes));
			const auto chosen = [&](const MembraneCopy& a_copy) { return CutsHoles(FactsOf(a_copy)) == a_cut; };
			if (!captured || std::ranges::none_of(captured->world, chosen) || !SceneDraws::CanTake(a_view))
				return;
			const auto in = SampleWorldInputs();
			ShadowCameras::Planes planes;
			RE::NiTransform camera;
			camera.rotate = in.camera.rotation;
			camera.translate = in.camera.position;
			ShadowCameras::FrustumPlanes(in.camera.frustum, camera, planes);
			std::vector<const MembraneCopy*> geometries;
			for (const auto& copy : captured->world)
				if (chosen(copy) && !Family::Outside(copy.worldBound, planes))
					geometries.push_back(&copy);
			auto& log = WorldLog();
			if (geometries.empty())
				return log.Skipped("no geometry with a membrane pass in view", captured->shapes);
			// The world pass's forward targets: kMAIN, the motion vectors and this frame's normals target.
			const auto run = ComputeRun(a_view, in, geometries, { kMainTarget, kMotionVectorTarget, ::RenderGraph::Engine::Native::WorldPass::NormalsTarget() }, log);
			const auto draws = run->draws.size();
			bool taken = false;
			if (draws)
				taken = SceneDraws::Hand(run);
			else
				SceneDraws::Keep(std::move(run->owners));
			log.Drawn(geometries.size(), draws, taken);
		}
	}

	void RenderWorldMembranes()
	{
		RenderWorld(View::WorldMembrane, false);
	}

	void RenderWorldBlockOut()
	{
		RenderWorld(View::WorldBlockOut, true);
	}

	void RenderFirstPersonMembranes(const Api::ViewPointContext& a_context)
	{
		SceneDraws::StageFirstPerson(nullptr, *a_context.owners);
		const auto* captured = static_cast<const MembraneCapture*>(TicketPartOf(TicketPart::Membranes));
		if (!captured || captured->firstPerson.empty())
			return;
		// Only the parts first person's epochs draw. A hidden part, or one still joining, has no arm for its shell to lie on.
		const auto claims = Scene::FrameView::Get().FrameClaims();
		std::vector<const MembraneCopy*> geometries;
		for (const auto& copy : captured->firstPerson)
			if (claims && (claims->PhasesOf(copy.geometry.get()) & FirstPerson::kSetFirstPerson))
				geometries.push_back(&copy);
		auto& log = FirstPersonLog();
		if (geometries.empty())
			return log.Skipped("first person draws none of the parts with a membrane pass", captured->shapes);
		auto run = ComputeRun(View::FirstPersonMembrane, SampleFirstPersonInputs(), geometries, { kMainTarget, kMotionVectorTarget, -1 }, log);
		const auto draws = run->draws.size();
		if (draws)
			SceneDraws::StageFirstPerson(std::move(run), *a_context.owners);
		else
			SceneDraws::Keep(std::move(run->owners));
		log.Drawn(geometries.size(), draws, draws != 0);
	}
}
