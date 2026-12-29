#pragma once

#include <d3d11.h>

#include <array>
#include <cstdint>
#include <string>

#include "GrassShared/GrassWind.h"

/**
 * Grass instance capture for Drawcall Limit Fix. The engine keeps each grass type of a 12x12 cell block in one
 * BSMultiStreamInstanceTriShape, with a group of instances per cell that comes and goes with it. Every event reaches the sink under one
 * lock, so it sees one order of a shape's lifecycle. TruePBR's fields are read here, so DCLF includes nothing of it.
 */
namespace GrassShared
{
	inline constexpr uint32_t kGrassStride = 32;

	/** @brief Valid only during the sink call. */
	struct AddEvent
	{
		RE::BSMultiStreamInstanceTriShape* shape = nullptr;
		uint32_t group = 0;                // the engine's group index in the shape (a later group may reuse it)
		const uint8_t* records = nullptr;  // count * kGrassStride bytes of half-packed engine records
		uint32_t count = 0;

		uint64_t vertexDesc = 0;
		RE::NiPoint3 origin;  // shape->world.translate at capture
		// The wind's world direction in xy: the shape's model Y axis at capture, unitized.
		float windDirection[2]{ 0.0f, 1.0f };

		RE::BSShaderMaterial* material = nullptr;
		RE::NiSourceTexture* diffuse = nullptr;

		const void* meshKey = nullptr;
		ID3D11Buffer* vertexBuffer = nullptr;
		ID3D11Buffer* indexBuffer = nullptr;
		uint32_t triangleCount = 0;
		uint32_t vertexCount = 0;

		RE::NiBound modelBound{};
		float wavePeriod = 1.0f;
		GrassWind wind;             // WindOf(shape): the default until LoadGrassType names the shape, which adds its groups again
		uint32_t clampMode = 3;     // the material's textureClampMode
		bool pbr = false;           // property flag kMenuScreen: TruePBR grass, colour technique TruePbr
		bool sphereNormal = false;  // property flag kEffectLighting: GrassSphereNormal descriptor
		bool uniformScale = false;  // property flag kUniformScale: the vertex stage's ScaleMask is (1, 1, 1), else (0, 0, 1)
		// (int)(NiAlphaProperty::alphaThreshold * property alpha) / 255, or 0 without an alpha property.
		float alphaRef = 0.0f;

		/** @brief Read only when pbr is set. */
		struct Pbr
		{
			RE::NiSourceTexture* normal = nullptr;
			RE::NiSourceTexture* rmaos = nullptr;
			RE::NiSourceTexture* features0 = nullptr;     // null when absent or the default white
			RE::NiSourceTexture* features1 = nullptr;     // null when absent or the default white
			RE::NiSourceTexture* emissive = nullptr;      // null when absent or the default black
			RE::NiSourceTexture* displacement = nullptr;  // null when absent or the default black
			// TruePBR::GrassPBRConstants, as BSGrassShader_SetupMaterial uploads them.
			uint32_t flags = 0;
			float params1[3]{};              // roughness scale, specular level, emissive scale (1)
			float params2[4]{};              // subsurface colour rgb, opacity
			float params3[4]{};              // fuzz colour rgb, weight
			float params4[4]{};              // subsurface balance, front and back specular weights, back roughness scale
			float fuzzRoughness = -1.0f;     // params5.x: negative uses the base roughness
			float displacementScale = 0.0f;  // params5.y
		} pbrData;

		enum class Source : uint8_t
		{
			Runtime,    // AddGroup (DoneAddingInstances' chunks when not queued)
			GidBuffer,  // AddGroupGIDBuffer
			GidFile,    // AddGroupGIDFile (.cgid)
			Queued      // attached from the engine's queue (DoneAddingInstances' queued chunks, AddQueuedGroupGIDBuffer and -File)
		} source = Source::Runtime;
	};

	/** @brief Every callback runs on the hook's thread under the capture's lock, dropped also under the engine's group lock, so the sink only stages. */
	struct Sink
	{
		// The records and the shape's state now.
		void (*add)(const AddEvent&) = nullptr;
		// After the engine removed the group, for any shape, grass or not.
		void (*removeGroup)(RE::BSMultiStreamInstanceTriShape*, uint32_t group) = nullptr;
		// Every BSMultiStreamInstanceTriShape, grass or not.
		void (*remove)(RE::BSMultiStreamInstanceTriShape*) = nullptr;
		// A group that cannot be read: the shape's name and what is wrong with it.
		void (*dropped)(const char* name, const std::string& why) = nullptr;
	};

	/** @brief Every member of a_sink is set. Once, at start-up. */
	void InstallCapture(const Sink& a_sink);

	/** @brief One CALL rel32 a capture hook takes. Every one calls what the site held. */
	struct CallSite
	{
		const char* name;
		std::uintptr_t address;
	};
	/** @brief For a host's check before any hook is written: each must still be a CALL rel32. */
	std::array<CallSite, 4> CaptureCallSites();
	/** @brief Whether the detour of the attach queue's drain went in. */
	bool CaptureDetourAttached();
}
