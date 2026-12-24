#include "WaterEffects.h"

#include <DDSTextureLoader.h>

#include "EnginePorts/Engine.h"
#include "RenderGraph/FileTexture.h"
#include "Utils/D3D.h"

void WaterEffects::SetupResources()
{
	const std::filesystem::path path = "Data\\Shaders\\WaterEffects\\watercaustics.dds";
	if (RenderGraph::Engine::GraphMode()) {
		graphCaustics = RenderGraph::PublishFileTexture(path, kCausticsId);
		return;
	}

	winrt::com_ptr<ID3D11Resource> causticsTexture;
	DirectX::CreateDDSTextureFromFile(globals::d3d::device, globals::d3d::context, path.c_str(), causticsTexture.put(), causticsView.put());
	Util::SetResourceName(causticsTexture.get(), "WaterEffects::Caustics");
	Util::SetResourceName(causticsView.get(), "WaterEffects::Caustics SRV");
}

void WaterEffects::Prepass()
{
	if (auto* srv = causticsView.get())
		globals::d3d::context->PSSetShaderResources(65, 1, &srv);
}

bool WaterEffects::HasShaderDefine(RE::BSShader::Type)
{
	return true;
}
