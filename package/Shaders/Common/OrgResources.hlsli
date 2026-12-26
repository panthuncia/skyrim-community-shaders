#ifndef __ORG_RESOURCES_DEPENDENCY_HLSL__
#define __ORG_RESOURCES_DEPENDENCY_HLSL__

// A shader's resource declarations and its push block, from one list. The macros are ORGModuleServices'
// (shaders/OrgResources.hlsli, staged at Data/Shaders/ORGModuleServices); its comment explains the list and its kinds.
// Each entry is a handle in the push block, read from the descriptor heap. The C++ side is
// src/RenderGraph/ShaderBindings.h.
//
// CS adds one kind:
// - SHARED: CS's shared constant buffers, first in the list: X(SHARED, ConstantBuffer, Shared, 0)
//   (type, name and register are not used). Four handles: FrameBuffer, SharedData, FeatureData and
//   Permutation, in that order. With ORG_SHARED_CONSTANTS defined, those headers read them from the
//   heap (Common/NamespacedCBuffer.hlsli, ORG_SHARED_*); without it, as in the scene renderer's
//   builds, they are cbuffers at b12, b5, b6 and b4. The C++ side fills them from SharedConstants
//   (src/RenderGraph/SharedConstants.h).
//
// A shader with SHARED entries expands its push block before the shared headers and its own declarations after them:
//
//   #define ORG_SHARED_CONSTANTS
//   #include "Common/OrgResources.hlsli"
//   #define MY_RESOURCES(X) X(SHARED, ConstantBuffer, Shared, 0) X(SRV, Texture2D<float4>, InputTexture, 0)
//   ORG_PUSH_BLOCK(MY_RESOURCES(ORG_HANDLE))
//   #include "Common/SharedData.hlsli"
//   MY_RESOURCES(ORG_RESOURCE)
//
// Shared headers' own resources (SharedData's depth, Light Limit Fix's light lists, IBL, Terrain and Cloud Shadows,
// Physical Sky) are declared with ORG_HEADER_SRV and ORG_HEADER_SAMPLER. Handle tables are written by AnchorPasses'
// Dispatch::table and Bind::Table.

#if defined(CS_ORG_BINDLESS) && !defined(ORG_BINDLESS)
#	define ORG_BINDLESS
#endif

#include "ORGModuleServices/OrgResources.hlsli"

#if defined(CS_ORG_BINDLESS)
#	define ORG_HANDLE_SHARED(T, N, R) \
		uint OrgHandle_FrameBuffer;    \
		uint OrgHandle_SharedData;     \
		uint OrgHandle_FeatureData;    \
		uint OrgHandle_Permutation;
#endif
#define ORG_RESOURCE_SHARED(T, N, R)

#endif  // __ORG_RESOURCES_DEPENDENCY_HLSL__
