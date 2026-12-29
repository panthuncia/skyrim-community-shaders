#ifndef __DEVICE_REF_DEPENDENCY_HLSL__
#define __DEVICE_REF_DEPENDENCY_HLSL__

// Loads and stores through a buffer view ref (BasicRHI's Device::GetBufferViewRef, rhi_shader_abi.h), the same on SPIR-V and DXIL.
//
// A ref is two words: x the heap slot of the buffer's raw SRV, y a byte offset into the buffer. The raw UAV is at slot x + 1 (a null UAV
// for a buffer without UAV access: a store is dropped). A ref with x 0 names no buffer, and a load through it is not safe: test it first
// (DeviceRefIsNull).
//
//   DeviceLoad(T, ref[, alignment])          a T read at ref
//   DeviceStore(T, ref, value[, alignment])  value written at ref
//   DeviceRefAdd(ref, bytes)                 the ref bytes further on
//   DeviceRefFromVA(base, baseVA, va)        a ref from a device address in the buffer that has the ref base and the address baseVA
//
// The alignment argument is ignored. The macros may evaluate the ref more than once: pass expressions without side effects.

#define DeviceRef uint2

DeviceRef DeviceRefAdd(DeviceRef a_ref, uint a_bytes) { return DeviceRef(a_ref.x, a_ref.y + a_bytes); }
bool DeviceRefIsNull(DeviceRef a_ref) { return a_ref.x == 0; }

// Addresses are two words, low first; 0 gives the null ref. A buffer is under 4 GiB, so the low words' difference is the offset.
DeviceRef DeviceRefFromVA(DeviceRef a_base, uint2 a_baseVA, uint2 a_va)
{
	return all(a_va == 0) ? DeviceRef(0, 0) : DeviceRef(a_base.x, a_base.y + (a_va.x - a_baseVA.x));
}

// A ref may differ between the lanes of a wave, so its buffer is non-uniform by default, which D3D12 drivers compile into a loop around
// every load. DCLF's refs are uniform within a draw, which is what D3D12 and Vulkan ask for, so its D3D12 builds define
// DEVICE_REF_ASSUME_UNIFORM (ShaderPrograms.cpp, MakeStageRequest) and mark the material rows' loads on their own (DCLFMaterialBuffer).
ByteAddressBuffer DeviceRefBuffer(DeviceRef a_ref)
{
#if defined(DEVICE_REF_ASSUME_UNIFORM)
	return ResourceDescriptorHeap[a_ref.x];
#else
	return ResourceDescriptorHeap[NonUniformResourceIndex(a_ref.x)];
#endif
}

// For a ref the whole draw or pass shares (pushed, or read from such a ref).
ByteAddressBuffer DeviceRefUniformBuffer(DeviceRef a_ref)
{
	return ResourceDescriptorHeap[a_ref.x];
}

RWByteAddressBuffer DeviceRefRWBuffer(DeviceRef a_ref)
{
	return ResourceDescriptorHeap[NonUniformResourceIndex(a_ref.x + 1)];
}

// For a ref every active lane shares, indexed by the first lane's slot. A pixel stage's store goes through it when its ref is the draw's:
// AMD's GCN Vulkan driver builds the loop over the lanes' descriptors so that it never ends when its first lane is a helper lane its
// HelperInvocation test misses (a quad member that failed the early depth test has raster coverage).
RWByteAddressBuffer DeviceRefUniformRWBuffer(DeviceRef a_ref)
{
	return ResourceDescriptorHeap[WaveReadLaneFirst(a_ref.x) + 1];
}

#define DeviceLoad(T, a_ref, ...) DeviceRefBuffer(a_ref).Load<T>((a_ref).y)
#define DeviceStore(T, a_ref, a_value, ...) DeviceRefRWBuffer(a_ref).Store<T>((a_ref).y, a_value)
#define DeviceLoadUniform(T, a_ref) DeviceRefUniformBuffer(a_ref).Load<T>((a_ref).y)
// The offsets may differ between lanes.
#define DeviceStoreUniform(T, a_ref, a_value) DeviceRefUniformRWBuffer(a_ref).Store<T>((a_ref).y, a_value)

#endif  // __DEVICE_REF_DEPENDENCY_HLSL__
