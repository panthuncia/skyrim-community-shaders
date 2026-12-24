#include "VanillaBinding.h"
#include "Snapshot/EngineReads.h"

#include "Deferred.h"
#include "EnginePorts/Engine.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/CloudShadows.h"
#include "Features/PhysicalSky.h"
#include "Features/Skylighting.h"
#include "Features/TerrainBlending/ORGTerrainBlending.h"
#include "Features/TerrainShadows.h"
#include "Globals.h"
#include "RenderGraph/PublishedResources.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"

#include <array>
#include <winrt/base.h>

namespace VanillaBinding
{
	void BindSharedConstantBuffers(SharedBuffers a_buffers)
	{
		auto* state = globals::state;
		auto* context = globals::d3d::context;
		ID3D11Buffer* buffers[] = { state->permutationCB->CB(), state->sharedDataCB->CB(), state->featureDataCB->CB() };
		if (a_buffers == SharedBuffers::All)
			context->PSSetConstantBuffers(4, static_cast<UINT>(std::size(buffers)), buffers);
		else
			context->PSSetConstantBuffers(5, 2, buffers + 1);
		context->CSSetConstantBuffers(5, 2, buffers + 1);
	}

	namespace
	{
		// Held like the context's slot holds it, so the view lives while a graph pass may still look it up.
		winrt::com_ptr<ID3D11ShaderResourceView> lastSceneDepth;
		std::string_view lastSceneDepthId;

		constexpr std::string_view kZPrepassCopyId = "Engine::Depth::kPOST_ZPREPASS_COPY";
		constexpr std::array kSceneDepthIds{ ORGTerrainBlending::kBlendedDepth16Id, ORGTerrainBlending::kBlendedDepthId, kZPrepassCopyId };

		std::string_view SceneDepthIdOf(const ID3D11ShaderResourceView* a_view)
		{
			if (!a_view)
				return {};
			// Terrain Blending first: the engine's field can hold its blended depth.
			for (const auto id : kSceneDepthIds)
				if (PublishedResources::IsExportOf(a_view, id))
					return id;
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto* copy = renderer ? RenderGraph::Engine::Tripwire::Unwrap(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV) : nullptr;
			return a_view == copy ? kZPrepassCopyId : std::string_view{};
		}
	}

	void BindSceneDepth()
	{
		auto* srv = Util::GetCurrentSceneDepthSRV(true);
		lastSceneDepth.copy_from(srv);
		// Named now, while the view is the texture's current version.
		if (RenderGraph::Engine::GraphMode())
			lastSceneDepthId = SceneDepthIdOf(srv);
		globals::d3d::context->PSSetShaderResources(17, 1, &srv);
	}

	ID3D11ShaderResourceView* LastSceneDepth()
	{
		return lastSceneDepth.get();
	}

	std::string_view LastSceneDepthId()
	{
		return lastSceneDepthId;
	}

	std::span<const std::string_view> SceneDepthIds()
	{
		return kSceneDepthIds;
	}

	void BindSkyResources(const RE::BSRenderPass* a_pass)
	{
		if (!a_pass || !a_pass->shaderProperty)
			return;

		auto* state = globals::state;
		auto* context = globals::d3d::context;
		// The Sky vertex shader uses the per-draw Sun, Moon and Secunda flags for billboard sizing.
		auto* permutationBuffer = state->permutationCB->CB();
		context->VSSetConstantBuffers(4, 1, &permutationBuffer);

		const auto* skyProperty = static_cast<const RE::BSSkyShaderProperty*>(a_pass->shaderProperty);
		if (skyProperty->uiSkyObjectType != RE::BSSkyShaderProperty::SkyObject::SO_SUN_GLARE)
			return;

		auto* sharedBuffer = state->sharedDataCB->CB();
		context->VSSetConstantBuffers(5, 1, &sharedBuffer);
		// The glare's DSV is kMAIN in third person and the z-prepass copy in first person; D3D nulls an SRV of the bound DSV, so read the other
		const bool mainIsTarget = CS_ENGINE_READ(ShadowState, RecordTime, globals::game::shadowState)->GetRuntimeData().depthStencil == RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN;
		// Engine target fields can be tripwire handles: DXVK's context takes the wrapped view.
		auto* depthSRV = RenderGraph::Engine::Tripwire::Unwrap(CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetDepthStencilData().depthStencils[mainIsTarget ? RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY : RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].depthSRV);
		context->VSSetShaderResources(17, 1, &depthSRV);
	}

	void BindGrassResources()
	{
		// The graph modes draw no grass through the engine.
		if (RenderGraph::Engine::GraphMode())
			return;

		auto* state = globals::state;
		auto* context = globals::d3d::context;

		ID3D11Buffer* buffers[] = { state->permutationCB->CB(), state->sharedDataCB->CB(), state->featureDataCB->CB() };
		context->VSSetConstantBuffers(4, static_cast<UINT>(std::size(buffers)), buffers);

		BindGrassLighting(false);
	}

	void BindGrassLighting(bool a_compute)
	{
		auto* context = globals::d3d::context;
		const auto setShaderResources = a_compute ? &ID3D11DeviceContext::CSSetShaderResources : &ID3D11DeviceContext::VSSetShaderResources;
		const auto setSamplers = a_compute ? &ID3D11DeviceContext::CSSetSamplers : &ID3D11DeviceContext::VSSetSamplers;

		const auto bind = [&](UINT a_slot, const auto& a_texture) {
			ID3D11ShaderResourceView* srv = a_texture ? a_texture->srv.get() : nullptr;
			(context->*setShaderResources)(a_slot, 1, &srv);
		};

		auto& cloudShadows = globals::features::cloudShadows;
		auto& physicalSky = globals::features::physicalSky;
		auto& skylighting = globals::features::skylighting;
		auto& terrainShadows = globals::features::terrainShadows;

		ID3D11SamplerState* samplers[] = { globals::deferred->linearSampler, skylighting.linearWrapSampler.get() };
		(context->*setSamplers)(0, static_cast<UINT>(std::size(samplers)), samplers);

		// Matches CloudShadows::BindOcclusion, so grass drops stale clouds with everything else.
		bind(25, cloudShadows.captureWindow.IsCurrent(globals::state->frameCount) ? cloudShadows.texCubemapCloudOccCopy : nullptr);
		bind(50, skylighting.texProbeArray);
		bind(51, skylighting.texProbeCoverage);
		bind(52, skylighting.texZenithOcclusion);
		bind(53, skylighting.texShadowVisibility);
		bind(54, physicalSky.texDirLightTr);
		bind(60, terrainShadows.texShadowHeight);
		bind(69, physicalSky.texCloudShadowMean);
		bind(112, physicalSky.texShadowVolume);
	}

	void BindDrawResources()
	{
		if (!globals::shaderCache->IsEnabled())
			return;

		const auto* state = globals::state;
		const auto* shader = state->currentShader;
		if (!state->customPixelShader || !shader || shader->shaderType.get() != RE::BSShader::Type::ImageSpace)
			return;

		if (std::string_view(static_cast<const RE::BSImagespaceShader*>(shader)->name) == "BSImagespaceShaderReflectionsRayTracing") {
			auto* reflections = RenderGraph::Engine::Tripwire::Unwrap(CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer)->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS].SRV);
			globals::d3d::context->PSSetShaderResources(4, 1, &reflections);
			CS_ENGINE_READ(ShadowState, RecordTime, globals::game::shadowState)->GetRuntimeData().PSResourceModifiedBits |= (1u << 4);
		}
	}
}
