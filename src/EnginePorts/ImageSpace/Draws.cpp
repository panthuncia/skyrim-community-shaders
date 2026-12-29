// The effect scopes the hooks open, the shape the steps register for, and the step an engine draw becomes.

#include "EnginePorts/ImageSpace/Draws.h"
#include "EnginePorts/Constants/EngineConstants.h"
#include "EnginePorts/ImageSpace/ChainSteps.h"
#include "EnginePorts/ImageSpace/Core.h"
#include "EnginePorts/ImageSpace/MenuSteps.h"
#include "EnginePorts/ImageSpace/NativePost.h"
#include "EnginePorts/ImageSpace/NativeSteps.h"
#include "EnginePorts/ImageSpace/StartSteps.h"
#include "EnginePorts/ImageSpace/StepSource.h"
#include "EnginePorts/ImageSpace/Steps.h"
#include "EnginePorts/ImageSpace/WorldSteps.h"
#include "Globals.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/PostChain.h"
#include "RenderGraph/Frame/Variables.h"
#include "RenderGraph/FrameAnchors.h"
#include "Snapshot/EngineReads.h"
#include "State.h"
#include "Utils/Logging.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace RenderGraph::Engine::ImageSpace
{
	namespace
	{
		Frame::Vars::ImageSpaceShape EngineShapeNow()
		{
			Frame::Vars::ImageSpaceShape shape;
			// The manager makes some effects late, and each one makes a pass possible. None means it is not made yet.
			for (std::size_t i = 0; i < kEffects.size(); ++i)
				shape.effects += ShaderOf(i) ? 1u : 0u;
			if (!shape.effects)
				return shape;
			shape.luminanceLevels = Frame::PostChain::LuminanceLevels();
			shape.saoLevels = EngineSaoLevels();
			shape.taaWater = TaaWaterNow();
			shape.sao = SaoWanted();
			WaterShapeNow(shape);
			for (const auto blend : kShapeBlends) {
				D3D11_BLEND_DESC desc{};
				shape.states += BlendDescOf(blend, desc) ? 1u : 0u;
			}
			return shape;
		}

		const char* NoStepNow()
		{
			const auto& current = *IS().current;
			if (!current.covered)
				return "an effect CS does not cover";
			if (!current.refusal.empty())
				return current.refusal.data();
			const auto& info = kEffects[current.effect];
			// ISAlphaBlend's step finds its textures itself.
			if (info.id != Effects::ISAlphaBlend && (info.geometry || info.latched || info.vertexStage))
				return "a geometry or loaded-texture effect without a step";
			if (MenuStepNow(current.effect))
				return nullptr;
			return "outside every CS step";
		}

		/**
		* @brief The render targets that base Render (AE 107732) leaves in the shadow state: the effect's first texture (ImageSpaceEffect +0x48 ->
		* ImageSpaceTexture +0x8), and nothing else bound. The Scaleform displays and the end-of-frame copies read them later.
		*/
		void KeepRenderTargets(const RE::BSImagespaceShader* a_shader)
		{
			const auto* effect = static_cast<const RE::ImageSpaceEffect*>(a_shader);
			const auto* const* textures = *reinterpret_cast<RE::ImageSpaceTexture* const* const*>(reinterpret_cast<const std::byte*>(effect) + 0x48);
			if (!textures || !textures[0])
				return;
			NativePost::KeepTargets(static_cast<std::int32_t>(textures[0]->renderTarget));
		}
	}

	void WaterShapeNow(Frame::Vars::ImageSpaceShape& a_shape)
	{
		a_shape.displacementSize = 0;
		if (auto* displacement = REX::W32::AsReal(CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetRuntimeData().renderTargets[RE::RENDER_TARGET::kWATER_DISPLACEMENT].texture)) {
			D3D11_TEXTURE2D_DESC desc{};
			displacement->GetDesc(&desc);
			a_shape.displacementSize = desc.Width;
		}
		a_shape.flowCopySize = 0;
		if (auto* flow = FlowCopyTexture()) {
			D3D11_TEXTURE2D_DESC desc{};
			flow->GetDesc(&desc);
			a_shape.flowCopySize = desc.Width;
		}
		a_shape.flowMap = reinterpret_cast<std::uint64_t>(FlowMapTexture());
		const auto* block = NativePost::NativeBlock();
		a_shape.heightmapSteps = block ? block->heightmapSteps : Block{}.heightmapSteps;
	}

	bool TaaWaterNow()
	{
		// Without inputs in the snapshot the last raised value stays.
		const auto* inputs = SnapshotInputs();
		return inputs && inputs->read ? inputs->taaWater : RaisedShape().taaWater;
	}

	bool SaoWanted()
	{
		// Without world settings, as on a loading screen, the last raised value stays.
		const auto* world = SnapshotWorld();
		return world ? world->saoOn : RaisedShape().sao;
	}

	void RaiseShape(std::string_view a_writer)
	{
		const auto shape = EngineShapeNow();
		if (!Frame::Vars::Set(Frame::Vars::EngineImageSpace(), shape, a_writer))
			return;
		logger::info(
			"[ORG] ImageSpace: the engine's shape changed ({}): luminance {}, SAO {}, displacement {}, flow copies {}, effects {}, states {}, "
			"heightmap steps {}, TAA water {}, SAO on {}",
			a_writer, shape.luminanceLevels, shape.saoLevels, shape.displacementSize, shape.flowCopySize, shape.effects, shape.states, shape.heightmapSteps,
			shape.taaWater, shape.sao);
		// So the composites' programs build before their first revision.
		WantMenuPrograms(shape);
	}

	Frame::Vars::ImageSpaceShape RaisedShape()
	{
		return Frame::Vars::Written(Frame::Vars::EngineImageSpace());
	}

	void DeclareSteps()
	{
		DeclareWorldSteps();
		DeclareChainSteps();
		DeclareStartSteps();
		DeclareMenuSteps();
	}

	void NoPassDraw(const RE::BSImagespaceShader* a_shader, bool a_compute, std::string_view a_why)
	{
		const auto& shadow = CS_ENGINE_READ(ShadowState, RecordTime, RE::BSGraphics::RendererShadowState::GetSingleton())->GetRuntimeData();
		std::string inputs;
		for (std::uint32_t slot = 0; slot < kMaxSlots; ++slot) {
			auto* view = REX::W32::AsReal(a_compute ? shadow.CSTexture[slot] : shadow.PSTexture[slot]);
			if (!view)
				continue;
			const auto input = InputOfView(view);
			inputs += fmt::format("{}t{} {}", inputs.empty() ? "" : ", ", slot, input >= 0 ? NameForLog(input) : std::string("a loaded texture"));
		}
		const char* name = a_shader && a_shader->name ? a_shader->name : "an unnamed ImageSpace shader";
		Frame::Driver::NoteTapError(Frame::Driver::TapError::NoPass, Frame::SegmentId::Count,
			fmt::format("{} {} has no CS pass ({}; {} rt{}, reads {}); it draws nothing", name, a_compute ? "dispatch" : "draw", a_why, a_compute ? "u0 of" : "into",
				a_compute ? TargetOfUav(REX::W32::AsReal(shadow.CSUAV[0])) : static_cast<std::int32_t>(shadow.renderTargets[0]), inputs.empty() ? std::string("nothing") : inputs));
	}

	std::string_view Ineligible(const void* a_geometry, bool a_geometryEffect)
	{
		if (!Constants::Active())
			return "the render graph is not active";
		auto* manager = CS_ENGINE_READ(ImageSpace, RecordTime, RE::ImageSpaceManager::GetSingleton());
		if (!manager)
			return "no ImageSpaceManager";
		// RenderEffect draws the quad at +0x48, or the dynamic resolution one at +0x50 when +0x58 is set (SE 99027, AE 105676).
		if (a_geometryEffect)
			return {};
		// Checks the quad, not the flag: the upsample draws the full quad while the flag is set.
		const auto* base = reinterpret_cast<const std::byte*>(manager);
		const auto* full = *reinterpret_cast<void* const*>(base + 0x48);
		const auto* dynamic = *reinterpret_cast<void* const*>(base + 0x50);
		if (a_geometry == full)
			return {};
		if (a_geometry == dynamic)
			return "dynamic resolution's quad";
		return "a geometry other than the full-screen quad";
	}

	void EnterScope(bool a_keepOpen)
	{
		if (!Usable())
			return;
		BeginFrame();
		auto& state = IS();
		if (state.scopeDepth++ == 0)
			state.keepOpen = a_keepOpen;
	}

	void LeaveScope()
	{
		auto& state = IS();
		if (state.scopeDepth == 0)
			return;
		// A lens flare scope leaves its batch open, so the frame's sprites run in one pass. The composites' scope runs it.
		if (--state.scopeDepth == 0 && FrameAnchors::IsRenderOwner() && !state.keepOpen)
			Flush();
	}

	void RenderStep(const RE::BSImagespaceShader* a_shader, const void* a_param)
	{
		auto& native = NativeSteps::Get();
		native.sprite = {};
		native.rowsAt = {};
		KeepRenderTargets(a_shader);
		const auto effect = IS().current->effect;
		if (IS().current->covered && kEffects[effect].rastersNothing)
			return;
		const char* why = NoStepNow();
		if (!why)
			why = NativeSteps::BuildRows(*a_shader, a_param, native.rows);
		if (why) {
			NoPassDraw(a_shader, false, why);
			return;
		}
		// As base Render (AE 107732) does around its draw. An effect's own work can live there.
		auto* shader = const_cast<RE::BSImagespaceShader*>(a_shader);
		shader->PreRender();
		{
			const ArmedStep armed(effect, a_shader);
			TakeMenuStep(effect);
		}
		shader->PostRender();
	}
}
