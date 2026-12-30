#include <d3d11.h>

// Two hooks of a plugin on ID3D11DeviceContext::IAGetPrimitiveTopology, for Testing/HandleChecks.cpp in Community Shaders. It puts them in
// place, one in a vtable and one over the method's code, and sets the originals. They live here because Windows' stack walk, which finds a
// hook's caller, ends at code that is in no module.

using Getter = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, D3D11_PRIMITIVE_TOPOLOGY*);

extern "C"
{
	__declspec(dllexport) Getter CSTestLab_SlotOriginal = nullptr;
	__declspec(dllexport) Getter CSTestLab_DetourOriginal = nullptr;

	// The volatile write after the call keeps it a call: a jump would leave no frame of the hook's.
	__declspec(dllexport) void STDMETHODCALLTYPE CSTestLab_SlotHook(ID3D11DeviceContext* a_context, D3D11_PRIMITIVE_TOPOLOGY* a_topology)
	{
		volatile int calls = 0;
		CSTestLab_SlotOriginal(a_context, a_topology);
		calls = 1;
	}

	__declspec(dllexport) void STDMETHODCALLTYPE CSTestLab_DetourHook(ID3D11DeviceContext* a_context, D3D11_PRIMITIVE_TOPOLOGY* a_topology)
	{
		volatile int calls = 0;
		CSTestLab_DetourOriginal(a_context, a_topology);
		calls = 2;
	}
}
