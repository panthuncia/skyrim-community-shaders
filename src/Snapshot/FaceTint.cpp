#include "Snapshot/FaceTint.h"

#include "EnginePorts/CodeCheck.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/FrameClock.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/Holders.h"
#include "Snapshot/Publication.h"
#include "Utils/VersionedRelocation.h"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Snapshot::FaceTint
{
	namespace
	{
		namespace Tripwire = RenderGraph::Engine::Tripwire;

		// The job AE 27040 / SE 26454 makes (0x288 bytes): sixteen ImageSpaceTextures (the masks), the ImageSpaceShaderParam at +0x200
		// (ISAlphaBlend's colours), the head's NiSourceTexture at +0x280.
		constexpr std::size_t kJobMasks = 16, kJobParam = 0x200, kJobHead = 0x280;

		bool installed = false;
		std::atomic<std::uint64_t> g_done{ 0 };  // the newest serial the render side copied, read by the capture

		struct Game
		{
			std::vector<std::shared_ptr<Bake>> pending;  // serial order
			std::uint64_t serial = 0;
			std::deque<std::string> history;  // the last kHistory bakes' layers, for a capture (Text)
		};
		constexpr std::size_t kHistory = 32;
		Game& GameSide()
		{
			// Never destroyed: a pending bake holds engine textures, which must not be released while the process ends.
			static auto& game = *new Game;
			return game;
		}

		struct Render
		{
			std::uint64_t staged = 0, stagedFrame = 0, done = 0;
		};
		Render& RenderSide()
		{
			static Render render;
			return render;
		}

		struct Stats
		{
			std::atomic<std::uint64_t> queued{ 0 }, drawn{ 0 }, copied{ 0 }, waits{ 0 };
		};
		Stats stats;

		/** @brief Frees a job as UpdatePending does: the head's reference, the param, the masks, then the job's memory. */
		void FreeJob(std::byte* a_job)
		{
			reinterpret_cast<RE::NiPointer<RE::NiSourceTexture>*>(a_job + kJobHead)->reset();
			using ParamDestructor = void(void*);
			static REL::Relocation<ParamDestructor> destroyParam{ REL::RelocationID(100194, 106900) };
			destroyParam(a_job + kJobParam);
			auto* masks = reinterpret_cast<RE::ImageSpaceTexture*>(a_job);
			for (std::size_t i = 0; i < kJobMasks; ++i)
				std::destroy_at(masks + i);
			RE::free(a_job);
		}

		/** @brief The head's texture (unwrapped) when it is a 2D texture of the tint target's size, RGBA8, one mip. Else null and why not. */
		ID3D11Texture2D* UsableHeadTexture(const RE::NiSourceTexture& a_head, std::uint32_t a_width, std::uint32_t a_height, std::string& a_why)
		{
			const auto* data = a_head.rendererTexture;
			if (!data) {
				a_why = "it has no renderer texture";
				return nullptr;
			}
			if (!data->texture) {
				a_why = "its renderer texture has no D3D11 texture";
				return nullptr;
			}
			auto* resource = Tripwire::Unwrap(data->texture);
			if (!resource) {
				a_why = "its D3D11 texture is a native handle with nothing to unwrap";
				return nullptr;
			}
			D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
			resource->GetType(&dimension);
			if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
				a_why = fmt::format("its D3D11 texture is not 2D (dimension {})", static_cast<int>(dimension));
				return nullptr;
			}
			auto* texture = static_cast<ID3D11Texture2D*>(resource);
			D3D11_TEXTURE2D_DESC desc{};
			texture->GetDesc(&desc);
			if (desc.Width != a_width || desc.Height != a_height || desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM || desc.MipLevels != 1 || desc.ArraySize != 1) {
				a_why = fmt::format("its texture is {}x{}, format {}, {} mips, {} layers", desc.Width, desc.Height, static_cast<int>(desc.Format), desc.MipLevels,
					desc.ArraySize);
				return nullptr;
			}
			return texture;
		}

		/** @brief The player's own face texture, once the race menu made one. */
		RE::NiPointer<RE::NiSourceTexture>& PlayerTexture()
		{
			// Never destroyed, as GameSide's.
			static auto& kept = *new RE::NiPointer<RE::NiSourceTexture>;  // holder: FaceTint.PlayerTexture
			return kept;
		}

		[[maybe_unused]] const bool g_playerTextureHolder = Holders::Register({ .name = "FaceTint.PlayerTexture", .bound = Holders::Bound::Process, .side = Holders::Side::Game, .count = [] { return Holders::Count{ .items = PlayerTexture() ? 1u : 0u }; }, .limit = "one", .varies = "whether the race menu was open", .holds = "the player's own face tint texture" });

		/**
		* @brief The texture a job with no head draws for, or null. The race menu's tint changes (SE 51521, AE 52396) queue such a job and
		* point the player's face material at a new NiSourceTexture named kPlayerFaceTint, whose only view is kPLAYER_FACEGEN_TINT's: the
		* engine's face reads the shared target. That target only holds a bake until the next one, so the face gets one texture
		* of its own, which stays the material's through every later change.
		*/
		RE::NiSourceTexture* PlayerFaceTint(std::uint32_t a_width, std::uint32_t a_height)
		{
			auto& kept = PlayerTexture();
			auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton());
			auto* root = player ? player->Get3D1(false) : nullptr;
			if (!root)
				return nullptr;
			bool found = false;
			RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
				auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
				auto* base = property ? property->material : nullptr;
				if (!base || base->GetFeature() != RE::BSShaderMaterial::Feature::kFaceGen)
					return RE::BSVisit::BSVisitControl::kContinue;
				auto* material = static_cast<RE::BSLightingShaderMaterialFacegen*>(base);
				if (!material->tintTexture || material->tintTexture->name != kPlayerFaceTint)
					return RE::BSVisit::BSVisitControl::kContinue;
				if (!kept) {
					auto* made = reinterpret_cast<RE::BSGraphics::Texture*>(globals::game::renderer->CreateRenderTexture(a_width, a_height));
					if (!made)
						RenderGraph::Fatal("face tint", "CreateRenderTexture made no texture for the player's face in the race menu");
					material->tintTexture->rendererTexture = made;
					kept = material->tintTexture;
				} else if (material->tintTexture != kept)
					material->tintTexture = kept;
				found = true;
				return RE::BSVisit::BSVisitControl::kContinue;
			});
			return found ? kept.get() : nullptr;
		}

		/** @brief A bake's layers with an opacity above 0, a row each: its mask and what native has of it, and its colour. */
		std::string LayersText(const Bake& a_bake, const std::byte* a_job, const RE::NiSourceTexture& a_target, const char* a_kind)
		{
			const auto* masks = reinterpret_cast<const RE::ImageSpaceTexture*>(a_job);
			const auto bake = fmt::format("{}\t{}\t{}\t{}", a_bake.serial, a_kind, static_cast<const void*>(&a_target), a_target.name.c_str());
			std::string text;
			for (std::size_t i = 0; i < kJobMasks && (i + 1) * sizeof(float[4]) <= a_bake.rows.size; ++i) {
				float colour[4];
				std::memcpy(colour, a_bake.rows.bytes.data() + i * sizeof(colour), sizeof(colour));
				if (colour[3] <= 0.0f)
					continue;
				const auto* mask = masks[i].texture.get();
				std::string state = "no view";
				if (auto* view = a_bake.views[i]) {
					winrt::com_ptr<ID3D11Resource> resource;
					view->GetResource(resource.put());
					D3D11_TEXTURE2D_DESC desc{};
					if (const auto texture = resource.try_as<ID3D11Texture2D>())
						texture->GetDesc(&desc);
					state = fmt::format("{}x{}, format {}, {} mips", desc.Width, desc.Height, static_cast<int>(desc.Format), desc.MipLevels);
				}
				text += fmt::format("{}\t{}\t{}\t{}\t{:.3f} {:.3f} {:.3f}\t{:.3f}\n", bake, i, mask ? mask->name.c_str() : "none", state, colour[0], colour[1], colour[2], colour[3]);
			}
			return text.empty() ? bake + "\t-\tno layer\t-\t-\t0\n" : text;
		}

		/**
		* @brief A job's bake: its masks, its rows, and the head's own texture as the result. UpdatePending gave the head a new
		* texture instead, but Drawcall Limit Fix keeps the view a material named when it was captured, so a new texture would
		* never be drawn and the face would read the empty texture the head was made with.
		*
		* A head that PrepareHeadPartForShaders did not make (another plugin's, say) can lack a usable texture. It is given a new one
		* from CreateRenderTexture, as PrepareHeadPartForShaders makes it, and is added to a_replaced so the materials naming it are
		* captured again. Its old renderer texture is left alive: the plugin that gave it to the head may hold it too, and materials
		* captured with it are drawn until they have been captured again, which nothing reports here.
		*/
		std::shared_ptr<Bake> MakeBake(std::byte* a_job, std::vector<RE::NiPointer<RE::NiSourceTexture>>& a_replaced)
		{
			auto* head = reinterpret_cast<RE::NiPointer<RE::NiSourceTexture>*>(a_job + kJobHead)->get();
			const auto& properties = RE::BSGraphics::RenderTargetManager::GetSingleton()->GetRenderTargetProperties(RE::RENDER_TARGET::kPLAYER_FACEGEN_TINT);
			// A plugin can queue a job of its own after a menu tint change, for the texture the player's face material names. That is the
			// texture PlayerFaceTint takes the material away from, so the job draws for the one the face keeps, or it would never show.
			const bool menuTexture = head && head->name == kPlayerFaceTint && (!head->rendererTexture || !head->rendererTexture->texture);
			bool playerFace = !head;
			if (playerFace || menuTexture)
				if (auto* face = PlayerFaceTint(properties.width, properties.height)) {
					head = face;
					playerFace = true;
				}
			// Nothing reads the result of a job with no head outside the race menu.
			if (!head)
				return nullptr;
			auto bake = std::make_shared<Bake>();
			bake->serial = ++GameSide().serial;
			bake->head = EngineRef(head);
			if (playerFace)
				bake->playerFace.reset(head);
			const auto* masks = reinterpret_cast<const RE::ImageSpaceTexture*>(a_job);
			for (std::size_t i = 0; i < kJobMasks; ++i) {
				const auto& mask = masks[i];
				// A slot naming a render target or a depth texture reads the null texture, as the step's own staging does.
				if (!mask.texture || static_cast<std::int32_t>(mask.renderTarget) >= 0 || static_cast<std::int32_t>(mask.unk0C) >= 0)
					continue;
				bake->masks[i] = EngineRef(mask.texture.get());
				const auto* data = mask.texture->rendererTexture;
				bake->views[i] = data ? Tripwire::Unwrap(data->resourceView) : nullptr;
			}
			if (const char* why = RenderGraph::Engine::ImageSpace::BuildTintRows(a_job + kJobParam, bake->rows))
				RenderGraph::Fatal("face tint", fmt::format("a face tint job's rows: {}", why));
			auto* renderer = globals::game::renderer;
			auto* source = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kPLAYER_FACEGEN_TINT].texture;
			if (!source)
				RenderGraph::Fatal("face tint", "kPLAYER_FACEGEN_TINT has no texture");
			std::string why;
			auto* destination = UsableHeadTexture(*head, properties.width, properties.height, why);
			if (!destination) {
				const std::string name = head->name.empty() ? std::string("(unnamed)") : std::string(head->name.c_str());
				logger::warn("[Snapshot] face tint bake {}: the head '{}' ({}) has no usable tint texture: {}; it is given a new {}x{} one",
					bake->serial, name, static_cast<const void*>(head), why, properties.width, properties.height);
				auto* made = reinterpret_cast<RE::BSGraphics::Texture*>(renderer->CreateRenderTexture(properties.width, properties.height));
				if (!made)
					RenderGraph::Fatal("face tint", fmt::format("bake {}: CreateRenderTexture made no texture for the head '{}'", bake->serial, name));
				head->rendererTexture = made;
				a_replaced.emplace_back(head);
				destination = UsableHeadTexture(*head, properties.width, properties.height, why);
				if (!destination)
					RenderGraph::Fatal("face tint", fmt::format("bake {}: the texture CreateRenderTexture made for the head '{}' is not usable: {}", bake->serial, name, why));
			}
			bake->destination.copy_from(destination);
			bake->source.copy_from(Tripwire::Unwrap(source));
			auto& history = GameSide().history;
			history.push_back(LayersText(*bake, a_job, *head, playerFace ? "player's face" : "head"));
			if (history.size() > kHistory)
				history.pop_front();
			return bake;
		}

		/** @brief The game half, in every capture: done bakes are let go, then the engine's queue becomes bakes. */
		void CaptureBlock(Builder& a_builder)
		{
			auto& game = GameSide();
			const auto done = g_done.load(std::memory_order_acquire);
			std::size_t finished = 0;
			std::vector<RE::NiPointer<RE::NiSourceTexture>> replaced;
			for (; finished < game.pending.size() && game.pending[finished]->serial <= done; ++finished) {
				logger::info("[Snapshot] face tint bake {} done", game.pending[finished]->serial);
				// Only now, so the face keeps its last colours until its own texture holds the new ones.
				if (game.pending[finished]->playerFace)
					replaced.push_back(game.pending[finished]->playerFace);
			}
			game.pending.erase(game.pending.begin(), game.pending.begin() + static_cast<std::ptrdiff_t>(finished));

			// The queue's lock is the one AE 27040 and UpdatePending take. Loader threads that fill the queue spin on it, so the jobs are only
			// taken out under it. They belong to whoever took them off the queue.
			static REL::Relocation<RE::BSSpinLock*> lock{ REL::RelocationID(515577, 401752) };
			static REL::Relocation<RE::BSTArray<std::byte*>*> queue{ REL::RelocationID(515574, 401749) };
			std::vector<std::byte*> jobs;
			lock->Lock();
			jobs.assign(queue->begin(), queue->end());
			queue->clear();
			lock->Unlock();
			for (auto* job : jobs) {
				if (!job)
					continue;
				if (auto bake = MakeBake(job, replaced)) {
					logger::info("[Snapshot] face tint bake {} queued", bake->serial);
					game.pending.push_back(std::move(bake));
					stats.queued.fetch_add(1, std::memory_order_relaxed);
				}
				FreeJob(job);
			}
			if (tintsReplaced)
				tintsReplaced(std::move(replaced));

			Block block;
			block.bakes.assign(game.pending.begin(), game.pending.end());
			a_builder.Set(block);
		}

		/** @brief In place of a call of FaceGen::UpdatePending (SE 26455, AE 27041): nothing. The capture drains its queue instead. */
		struct SkipUpdatePending
		{
			static void thunk() {}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		/**
		* @brief Points a call of the engine's UpdatePending at SkipUpdatePending. Another plugin's hook on the call is skipped with it, which
		* is logged; any other call there is fatal.
		*/
		void RemoveCall(const char* a_what, std::uintptr_t a_site)
		{
			RenderGraph::Engine::CodeCheck::RequireSkippingCall("face tint", a_what, a_site, REL::RelocationID(26455, 27041).address(), "while CS draws the game");
			stl::write_thunk_call<SkipUpdatePending>(a_site);
		}
	}

	Bake::~Bake() = default;

	void InstallHooks()
	{
		RemoveCall("Main::DrawFrame's FaceGen::UpdatePending", REL::RelocationID(35556, 36555).address() + REL::Relocate(0x15D, 0x162));
		RemoveCall("the loading loop's FaceGen::UpdatePending",
			REL::RelocationID(38085, 39039).address() + Util::VersionedRelocation::Select(0x19F, 0x19F, 0x1A5));
		Snapshot::RegisterCapture(&CaptureBlock);
		installed = true;
		logger::info("[Snapshot] face tint bakes: the queue is drained in the capture and drawn by CS at world frames; the engine's UpdatePending calls are off (native)");
	}

	void RenderFrame()
	{
		if (!installed || RenderGraph::Frame::Driver::Current().kind != RenderGraph::Frame::Kind::World)
			return;
		const auto* block = Snapshot::CurrentBlock<Block>();
		auto& render = RenderSide();
		const auto frame = RenderGraph::FrameClock::BeginFrame();
		const auto find = [&](std::uint64_t a_serial) -> const Bake* {
			if (block)
				for (const auto& bake : block->bakes)
					if (bake->serial == a_serial)
						return bake.get();
			return nullptr;
		};
		// The bake drawn in an earlier frame: that frame's pre-depth stage is submitted, so the copy reads what it drew.
		if (render.staged && frame > render.stagedFrame) {
			if (const auto* bake = find(render.staged)) {
				// The copy's extent is the source's, so a smaller destination would be written past its end.
				D3D11_TEXTURE2D_DESC to{}, from{};
				bake->destination->GetDesc(&to);
				bake->source->GetDesc(&from);
				if (to.Width != from.Width || to.Height != from.Height || to.Format != from.Format || to.MipLevels != from.MipLevels || to.ArraySize != from.ArraySize)
					RenderGraph::Fatal("face tint", fmt::format("bake {}: the head's texture ({}x{}, format {}, {} mips) does not match kPLAYER_FACEGEN_TINT's ({}x{}, format {}, {} mips)",
														bake->serial, to.Width, to.Height, static_cast<int>(to.Format), to.MipLevels, from.Width, from.Height,
														static_cast<int>(from.Format), from.MipLevels));
				globals::d3d::context->CopyResource(bake->destination.get(), bake->source.get());
				stats.copied.fetch_add(1, std::memory_order_relaxed);
			}
			render.done = std::exchange(render.staged, 0);
			g_done.store(render.done, std::memory_order_release);
		}
		if (!block || render.staged)
			return;
		// One bake a frame: they share kPLAYER_FACEGEN_TINT.
		for (const auto& bake : block->bakes) {
			if (bake->serial <= render.done)
				continue;
			if (RenderGraph::Engine::ImageSpace::StageFaceTint(bake->views, bake->rows)) {
				render.staged = bake->serial;
				render.stagedFrame = frame;
				stats.drawn.fetch_add(1, std::memory_order_relaxed);
			} else {
				stats.waits.fetch_add(1, std::memory_order_relaxed);
			}
			break;
		}
	}

	std::string TakeStatsLine()
	{
		if (!installed)
			return {};
		return fmt::format("face tint bakes queued {}, drawn {}, copied {} ({} frames waited for the step or a mask)", stats.queued.exchange(0), stats.drawn.exchange(0),
			stats.copied.exchange(0), stats.waits.exchange(0));
	}

	std::string Text()
	{
		if (!installed)
			return "the face tint hooks are not installed\n";
		std::string text = "bake\tkind\ttarget\ttarget name\tlayer\tmask\tmask texture\tcolour\topacity\n";
		for (const auto& bake : GameSide().history)
			text += bake;
		text += fmt::format("\nbakes made {}, done {}\n\nactor\t3D\tshape\ttint texture\tname\tnative texture\n", GameSide().serial, g_done.load(std::memory_order_acquire));
		const auto faces = [&](const RE::Actor& a_actor, RE::NiAVObject* a_root, const char* a_which) {
			if (!a_root)
				return;
			RE::BSVisit::TraverseScenegraphGeometries(a_root, [&](RE::BSGeometry* a_geometry) {
				const auto* property = a_geometry->GetGeometryRuntimeData().shaderProperty.get();
				const auto* base = property ? property->material : nullptr;
				if (!base || base->GetFeature() != RE::BSShaderMaterial::Feature::kFaceGen)
					return RE::BSVisit::BSVisitControl::kContinue;
				const auto* tint = static_cast<const RE::BSLightingShaderMaterialFacegen*>(base)->tintTexture.get();
				const auto* data = tint ? tint->rendererTexture : nullptr;
				text += fmt::format("{:08X}\t{}\t{}\t{}\t{}\t{}\n", a_actor.GetFormID(), a_which, a_geometry->name.c_str(), static_cast<const void*>(tint),
					tint ? tint->name.c_str() : "none", static_cast<const void*>(data ? data->texture : nullptr));
				return RE::BSVisit::BSVisitControl::kContinue;
			});
		};
		if (auto* player = CS_ENGINE_READ(Player, CapturePoint, RE::PlayerCharacter::GetSingleton())) {
			faces(*player, player->Get3D1(false), "third");
			faces(*player, player->Get3D1(true), "first");
		}
		if (auto* lists = CS_ENGINE_READ(Data, CapturePoint, RE::ProcessLists::GetSingleton()))
			for (const auto& handle : lists->highActorHandles)
				if (const auto actor = handle.get())
					faces(*actor, actor->Get3D1(false), "third");
		return text;
	}
}
