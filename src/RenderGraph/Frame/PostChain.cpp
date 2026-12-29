#include "RenderGraph/Frame/PostChain.h"
#include "Snapshot/FrameCamera.h"

#include "Deferred.h"
#include "EnginePorts/ImageSpace/ImageSpace.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "Features/PostProcessing.h"
#include "Features/Upscaling.h"
#include "Features/VolumetricLighting/VolumetricLightingPasses.h"
#include "Globals.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/OneShot.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/FrameAnchorsHost.h"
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
		// The globals the engine's own tests read (SE 1.5.97 / AE 1.6.1170), of ImageSpaceEffectHDR::Render (100465 / 107183).
		constexpr REL::RelocationID kLuminanceStopAt2{ 513488, 391336 };
		constexpr REL::RelocationID kLuminanceStopOverride{ 528106, 415051 };

		constexpr std::uint32_t kDownsampleTarget = 26;  // kHDR_DOWNSAMPLE0, whose size sets the luminance chain's level count

		template <class T>
		T Global(const REL::RelocationID& a_id)
		{
			return *reinterpret_cast<const T*>(a_id.address());
		}

		struct State
		{
			bool inChain = false;          // while RunWorld runs
			bool refractionDrawn = false;  // since the refraction effect last ran
			std::uint32_t jitterIndex = 0;  // UpdateJitter's, into the State tables
			bool jitterIndexRead = false;
			PostFields lastChain;  // of the last frame that drew the chain
		};

		State& Get()
		{
			static State state;
			return state;
		}
	}

	void NoteRefractionDrawn() { Get().refractionDrawn = true; }
	bool RefractionDrawn() { return Get().refractionDrawn; }
	void ClearRefractionDrawn() { Get().refractionDrawn = false; }

	void RunWorld(std::uint32_t a_target)
	{
		auto& state = Get();
		state.inChain = true;
		// The world stages end here at the latest, so the post+UI stage takes the chain's taps.
		for (std::uint32_t segment = 0; segment < static_cast<std::uint32_t>(SegmentId::Ui); ++segment)
			(void)FrameAnchors::TapPoint(static_cast<SegmentId>(segment));
		Engine::ImageSpace::WorldPostProcess(a_target);
		state.inChain = false;
	}

	void RunEndOfFrame(std::int32_t a_source, std::int32_t a_final)
	{
		Engine::ImageSpace::OnEndOfFrame(true, a_final);
		Engine::ImageSpace::WorldEndOfFrame(a_source, a_final);
		Engine::ImageSpace::OnEndOfFrame(false);
		// A later tap at these anchors, such as a menu scene's tonemap, is not the world's.
		FrameAnchors::EndWorldSteps(SegmentId::Ui);
	}

	std::array<float, 2> UpdateJitter(RE::BSGraphics::State* a_state)
	{
		// BSGraphics::State (AE 411479): the table index at +0xC0, x and y tables of eight at +0xC4 and +0xE4 (SE 8 bytes lower, AE 1.7.104
		// 16 higher), the screen size at +0x24 / +0x28, as in the engine's UpdateJitter (AE 77518, SE 75709).
		auto& state = Get();
		auto* base = reinterpret_cast<std::byte*>(a_state);
		const auto at = [&](std::uintptr_t a_offset) { return reinterpret_cast<float*>(base + a_offset); };
		const std::uintptr_t table = Util::VersionedRelocation::Select<std::uintptr_t>(0xB8, 0xC0, 0xD0);
		auto* index = reinterpret_cast<std::uint32_t*>(base + table);
		// CS's own index after the first call, which takes the engine's.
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
		// From the snapshot, except refraction's slot: it is render state that the drawn geometry turns on.
		const auto* in = Engine::ImageSpace::SnapshotInputs();
		if (!in || !in->read)
			return fields;
		fields.read = true;
		fields.ldr = in->usesLdr;
		fields.slots = in->eof ? static_cast<std::uint8_t>(in->gameSlots | (RefractionDrawn() ? 2u : 0u)) : std::uint8_t(0);
		if (globals::features::postProcessing.SkipsVanillaDoF())
			fields.slots &= static_cast<std::uint8_t>(~kDepthOfFieldSlot);
		fields.hdr = in->hdr;
		fields.effects11 = globals::state && globals::state->PeekTonemapOwner() == ::State::TonemapOwner::kEffects11;
		fields.bloom = static_cast<std::uint8_t>(std::clamp(static_cast<std::int32_t>(in->base.hdr.bloomBlurRadius) - 1, 0, 6));
		fields.taa = Util::GetTemporal();
		// Upscaling turns the engine's TAA on only around the end-of-frame effects.
		auto& upscaling = globals::features::upscaling;
		// The adopted revision's, so the evaluate switches in with its build and textures.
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

	std::uint32_t VolumetricParity()
	{
		return VolumetricLightingPasses::NativeParity();
	}

	void OnBegin(Description& a_frame)
	{
		// A frame without the chain keeps the last one's fields: a build attached behind a menu records the post+UI schedules ahead from them, and
		// the first world frame after the menu runs those.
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
		// NativeWorld's SsaoSteps stages the same.
		fields.saoDraws = Engine::ImageSpace::SaoDraws(*world);
		fields.saoFocus = inputs->FocusFromDepth();
		fields.saoTemporal = world->saoTemporal;
		const bool fog = world->saoFog && world->portalFog;
		fields.saoForm = static_cast<std::uint8_t>(fields.saoDraws ? (fog ? 1 : 0) : (fog ? 2 : 3));
		fields.saoComposite = Engine::ImageSpace::WorldCompositeDraws(*world);
		return fields;
	}
}
