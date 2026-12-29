// Constant buffers whose fields C++ and HLSL take from one list: M(type, name) for a value and A(type, name, count) for an array. Types are
// float, float2-4, uint, uint2-4 and RowMatrix (a float4x4 stored by rows, as C++ holds one).
//
//   #define MY_CONSTANTS(M, A) \
//   	M(float2, Size) \
//   	A(float4, Weights, 3)
//   struct MyConstants { MY_CONSTANTS(CONSTANT_FIELD, CONSTANT_FIELD_ARRAY) };
//
// src/RenderGraph/ConstantFields.h checks at compile time that every field lies where cbuffer packing puts it.
#ifndef CONSTANT_FIELDS_HLSLI
#define CONSTANT_FIELDS_HLSLI

typedef row_major float4x4 RowMatrix;

#define CONSTANT_FIELD(T, N) T N;
#define CONSTANT_FIELD_ARRAY(T, N, C) T N[C];

#endif  // CONSTANT_FIELDS_HLSLI
