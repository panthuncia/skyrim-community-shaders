#include "RenderGraph/Frame/PostChain.h"
#include "Snapshot/FrameCamera.h"

#include "Deferred.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "Features/Upscaling.h"
#include "Features/VolumetricLighting/VolumetricLightingPasses.h"
#include "Globals.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/Native.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "State.h"
#include "Utils/Game.h"
#include "Utils/Runtime.h"
#include "Utils/VersionedRelocation.h"

#include <algorithm>
#include <array>

namespace RenderGraph::Frame::PostChain
{
	namespace
	{
		// Engine globals the chain reads, each the value the engine's own test reads (SE 1.5.97 / AE 1.6.1170).
		// The refraction effect's IsActive: set where refraction geometry draws and cleared by the effect, both on the render side.
		constexpr REL::RelocationID kRefractionDrawn{ 528346, 415292 };
		// ImageSpaceEffectHDR::Render (100465 / 107183) state. The last-level parity flips on each render.
		constexpr REL::RelocationID kLuminanceStopAt2{ 513488, 391336 };
		constexpr REL::RelocationID kLuminanceStopOverride{ 528106, 415051 };
		constexpr REL::RelocationID kLuminanceParity{ 528109, 415054 };

		constexpr std::uintptr_t kBloomRadius = 0xcc;  // the ImageSpaceManager's bloom radius, a float; the same on SE and AE

		constexpr std::uint32_t kDownsampleTarget = 26;  // kHDR_DOWNSAMPLE0, whose size sets the luminance chain's level count

		template <class T>
		T Global(const REL::RelocationID& a_id)
		{
			return *reinterpret_cast<const T*>(a_id.address());
		}

		struct State
		{
			bool inChain = false;  // while RunWorld runs
			// UpdateJitter's index into the State tables.
			std::uint32_t jitterIndex = 0;
			bool jitterIndexRead = false;
			PostFields lastChain;  // of the last frame that drew the chain
		};

		State& Get()
		{
			static State state;
			return state;
		}
	}

	void RunWorld(std::uint32_t a_target)
	{
		auto& state = Get();
		state.inChain = true;
		// The world stages end here at the latest, in frame order, so the post+UI stage, which opens last, takes the chain's taps.
		for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(SegmentId::Ui); ++segment)
			(void)FrameAnchors::TapPoint(static_cast<SegmentId>(segment));
		Engine::ImageSpace::WorldPostProcess(a_target);
		state.inChain = false;
	}

	void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final)
	{
		Engine::ImageSpace::OnEndOfFrame(true, a_source, a_final);
		Engine::ImageSpace::WorldEndOfFrame(a_source, a_final);
		Engine::ImageSpace::OnEndOfFrame(false, 0, 0);
		// The post chain's steps end here. A later tap at their anchors, such as a menu scene's tonemap, is not the world's.
		FrameAnchors::EndWorldSteps(SegmentId::Ui);
	}

	std::array<float, 2> UpdateJitter(RE::BSGraphics::State* a_state)
	{
		// BSGraphics::State (AE 411479): the table index at +0xC0, x and y tables of eight at +0xC4 and +0xE4 (SE 8 bytes lower, AE 1.7.104
		// 16 higher), the screen size at +0x24 / +0x28. The engine's UpdateJitter (AE 77518, SE 75709) reads the same. SE's layout was
		// matched statically.
		auto& state = Get();
		auto* base = reinterpret_cast<std::byte*>(a_state);
		const auto at = [&](std::uintptr_t a_offset) { return reinterpret_cast<float*>(base + a_offset); };
		const std::uintptr_t table = Util::VersionedRelocation::Select<std::uintptr_t>(0xB8, 0xC0, 0xD0);
		auto* index = reinterpret_cast<std::uint32_t*>(base + table);
		// CS's own index from the first call on. The engine's starts it, so the sequence continues where the engine left it.
		if (!std::exchange(state.jitterIndexRead, true))
			state.jitterIndex = *index;
		std::array<float, 2> jitter{};
		if (Util::GetTemporal()) {
			state.jitterIndex = (state.jitterIndex + 1) & 7;
			const auto width = static_cast<float>(*reinterpret_cast<const std::uint32_t*>(base + 0x24));
			const auto height = static_cast<float>(*reinterpret_cast<const std::uint32_t*>(base + 0x28));
			const float x = *at(table + 4 + state.jitterIndex * 4);
			const float y = *at(table + 0x24 + state.jitterIndex * 4);
			jitter = { (x + x - 1.0f) / width, (y + y - 1.0f) / height };
		}
		return jitter;
	}

	PostFields Read()
	{
		PostFields fields;
		// What the game decides comes from the snapshot, as the effects CS draws do. Refraction's slot is render state: its geometry turns it
		// on. The adaptation resets by the snapshot's count.
		const auto* in = Engine::ImageSpace::SnapshotInputs();
		if (!in || !in->read)
			return fields;
		fields.read = true;
		fields.ldr = in->usesLdr;
		fields.slots = in->eof ? static_cast<std::uint8_t>(in->gameSlots | (Global<bool>(kRefractionDrawn) ? 2u : 0u)) : std::uint8_t(0);
		fields.hdr = in->hdr;
		fields.effects11 = globals::state && globals::state->PeekTonemapOwner() == ::State::TonemapOwner::kEffects11;
		fields.bloom = static_cast<std::uint8_t>(std::clamp(static_cast<std::int32_t>(in->At(kBloomRadius)) - 1, 0, 6));
		fields.taa = Util::GetTemporal();
		// Upscaling turns the engine's TAA on just before the end-of-frame effects and off after, so the flag at Begin says nothing.
		auto& upscaling = globals::features::upscaling;
		// The adopted revision's method, so the evaluate switches in with its build and textures.
		const auto method = upscaling.FrameUpscaleMethod();
		if (upscaling.loaded)
			fields.taa = !Upscaling::IsUpscalerSuspended() && method == Upscaling::UpscaleMethod::kTAA;
		fields.upscaler = upscaling.loaded && !Upscaling::IsUpscalerSuspended() &&
		                  (method == Upscaling::UpscaleMethod::kDLSS || method == Upscaling::UpscaleMethod::kFSR || method == Upscaling::UpscaleMethod::kXeSS);
		return fields;
	}

	OneShot& MenuBackground()
	{
		static OneShot background("the menu background's copy",
			[] { return FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGET::kMENUBG)).Version(); });
		return background;
	}

	bool InChain()
	{
		return Get().inChain;
	}

	std::uint32_t LuminanceLevels()
	{
		const auto& size = RE::BSGraphics::RenderTargetManager::GetSingleton()->GetRenderTargetProperties(kDownsampleTarget);
		const std::int32_t least = Global<bool>(kLuminanceStopAt2) && !Global<bool>(kLuminanceStopOverride) ? 2 : 1;
		std::int32_t width = static_cast<std::int32_t>(size.width), height = static_cast<std::int32_t>(size.height);
		std::uint32_t levels = 0;
		while ((least < width || least < height) && levels < 32) {
			width = std::max((width + 3) / 4, least);
			height = std::max((height + 3) / 4, least);
			++levels;
		}
		return levels;
	}

	std::uint32_t LuminanceParity()
	{
		return static_cast<std::uint32_t>(Global<std::int32_t>(kLuminanceParity)) & 1u;
	}

	std::uint32_t VolumetricParity()
	{
		// CS's VL counter: the engine's VL render does not run.
		return VolumetricLightingPasses::NativeParity();
	}

	void OnBegin(Description& a_frame)
	{
		// A frame without the chain keeps the last one's fields. The post+UI stage's schedules are recorded ahead from them when a build
		// attaches behind a menu, and the first world frame after the menu runs those. Recorded for a chain that is off, they
		// would hold only its gated passes.
		auto& last = Get().lastChain;
		if (a_frame.kind == Kind::World || (a_frame.kind == Kind::FrozenWorld && a_frame.capture)) {
			if (const auto now = Read(); now.read)
				last = now;
		}
		a_frame.post = last;
	}

	WorldFields ReadWorld()
	{
		WorldFields fields;
		const auto* world = Engine::ImageSpace::SnapshotWorld();
		const auto* inputs = Engine::ImageSpace::SnapshotInputs();
		if (!world || !inputs || !inputs->read)
			return fields;
		fields.ssr = world->ssrOn;
		if (world->ssrDownsample && world->ssrDivider > 1)
			fields.ssrDownsample = world->ssrDivider == 4 ? 2 : 1;
		fields.ssrBlur = world->ssrBlur;
		// The native scope stages the same steps (NativeWorld's SsaoSteps).
		fields.saoDraws = Engine::ImageSpace::SaoDraws(*world);
		fields.saoFocus = inputs->FocusFromDepth();
		fields.saoTemporal = world->saoTemporal;
		const bool fog = world->saoFog && world->portalFog;
		fields.saoForm = static_cast<std::uint8_t>(fields.saoDraws ? (fog ? 1 : 0) : (fog ? 2 : 3));
		fields.saoComposite = Engine::ImageSpace::WorldCompositeDraws(*world);
		return fields;
	}
}
