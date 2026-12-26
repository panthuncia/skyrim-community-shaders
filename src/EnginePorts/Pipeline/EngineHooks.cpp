#include "EnginePorts/Pipeline/EngineHooks.h"

#include "EnginePorts/Tripwire/ForeignDraws.h"

#include <algorithm>
#include <intrin.h>

namespace RenderGraph::Engine::Pipeline
{
	namespace
	{
		constexpr UINT kMaxSamplerAnisotropy = 8;

		struct ID3D11Device_CreateSamplerState
		{
			static HRESULT STDMETHODCALLTYPE thunk(ID3D11Device* a_this, const D3D11_SAMPLER_DESC* a_desc, ID3D11SamplerState** a_out)
			{
				const Tripwire::ForeignDraws::OuterCaller outer(_ReturnAddress());
				if (!a_desc)
					return func(a_this, a_desc, a_out);
				// The caller's description is immutable, so copy it.
				const auto capped = CapSamplerAnisotropy(*a_desc);
				return func(a_this, &capped, a_out);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	D3D11_SAMPLER_DESC CapSamplerAnisotropy(const D3D11_SAMPLER_DESC& a_desc)
	{
		D3D11_SAMPLER_DESC capped = a_desc;
		capped.MaxAnisotropy = (std::min)(capped.MaxAnisotropy, kMaxSamplerAnisotropy);
		return capped;
	}

	void InstallDeviceHooks(ID3D11Device* a_device)
	{
		if (!a_device)
			return;
		stl::detour_vfunc<23, ID3D11Device_CreateSamplerState>(a_device);
	}
}
