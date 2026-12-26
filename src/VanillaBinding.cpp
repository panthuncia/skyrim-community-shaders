#include "VanillaBinding.h"
#include "Snapshot/EngineReads.h"

#include "Deferred.h"
#include "EnginePorts/Engine.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/PhysicalSky.h"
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
}
