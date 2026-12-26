#pragma once

#include <d3d11.h>

#include <array>
#include <cstdint>
#include <string>

#include "GrassShared/GrassWind.h"

/**
 * Grass instance capture for Drawcall Limit Fix.
 *
 * The engine keeps each grass type of a 12x12 cell block in one BSMultiStreamInstanceTriShape, with a group of instances per
 * cell: cells add groups (AddGroup, the GID buffer and file loaders) and remove them on unload (RemoveGroup), and the shape
 * goes when its block does. The hooks that see these, and LoadGrassType's model paths, live here. Every event is handed to the
 * sink under one lock, so it sees one order of a shape's lifecycle. DCLF includes nothing of TruePBR's: the PBR material fields
 * are read here, at capture.
 */
namespace GrassShared
{
	/** @brief Byte stride of the per-instance records. */
	inline constexpr uint32_t kGrassStride = 32;

	/** @brief One captured instance group of a grass shape. Valid only during the sink call; the sink copies what it keeps. */
	struct AddEvent
	{
		// Global, taken under the capture's lock, so a shape's events keep their order across the loader and dtor threads.
		uint64_t seq = 0;
		RE::BSMultiStreamInstanceTriShape* shape = nullptr;
		uint32_t group = 0;                // the engine's group index in the shape (a later group may reuse it)
		const uint8_t* records = nullptr;  // count * kGrassStride bytes of half-packed engine records
		uint32_t count = 0;

		uint64_t vertexDesc = 0;
		RE::NiPoint3 origin;  // shape->world.translate at capture
		// The wind's world direction in xy: the shape's model Y axis at capture, unitized.
		float windDirection[2]{ 0.0f, 1.0f };

		RE::BSGrassShaderProperty* property = nullptr;
		RE::BSShaderMaterial* material = nullptr;
		RE::NiSourceTexture* diffuse = nullptr;

		// The source mesh: its renderer data, which identifies the mesh, and the buffers it owns.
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
		bool twoSided = false;      // property flag kTwoSided
		bool uniformScale = false;  // property flag kUniformScale: the vertex stage's ScaleMask is (1, 1, 1), else (0, 0, 1)
		// The engine's alpha reference for the shape: (int)(NiAlphaProperty::alphaThreshold * property alpha) / 255 (0 without an
		// alpha property).
		float alphaRef = 0.0f;

		/** @brief TruePBR's grass material fields, read only when pbr is set. */
		struct Pbr
		{
			RE::NiSourceTexture* normal = nullptr;
			RE::NiSourceTexture* rmaos = nullptr;
			RE::NiSourceTexture* features0 = nullptr;  // null when absent or the default white
			RE::NiSourceTexture* features1 = nullptr;  // null when absent or the default white
			RE::NiSourceTexture* emissive = nullptr;   // null when absent or the default black
			RE::NiSourceTexture* displacement = nullptr;  // null when absent or the default black
			// TruePBR::GrassPBRConstants, as BSGrassShader_SetupMaterial uploads them.
			uint32_t flags = 0;
			float params1[3]{};  // roughness scale, specular level, emissive scale
			float params2[4]{};  // subsurface colour rgb, opacity
			float params3[4]{};  // fuzz colour rgb, weight
			float params4[4]{};  // subsurface balance, front and back specular weights, back roughness scale
			float fuzzRoughness = -1.0f;  // params5.x: negative uses the base roughness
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

	/**
	 * @brief The capture's consumer. Every callback runs on the hook's thread (cell loaders, the dtor's caller) under the capture's
	 * lock, dropped also under the engine's group lock, so the sink only stages.
	 */
	struct Sink
	{
		// A group added to a grass shape: its records and the shape's state now.
		void (*add)(const AddEvent&) = nullptr;
		// A group the engine removed from a shape (a cell's unload), after the removal; any shape, grass or not.
		void (*removeGroup)(RE::BSMultiStreamInstanceTriShape*, uint32_t group, uint64_t seq) = nullptr;
		// Every BSMultiStreamInstanceTriShape destruction, grass or not, captured or not.
		void (*remove)(RE::BSMultiStreamInstanceTriShape*, uint64_t seq) = nullptr;
		// A group that cannot be read, so it is not added: the shape's name and what is wrong with it.
		void (*dropped)(const char* name, const std::string& why) = nullptr;
	};

	/** @brief Installs the capture hooks, which hand their events to a_sink. Every member is set. Once, at start-up. */
	void InstallCapture(const Sink& a_sink);

	/** @brief One CALL rel32 the capture's thunks take; every one chains (calls what the site held). */
	struct CallSite
	{
		const char* name;
		std::uintptr_t address;
	};
	/** @brief The capture's call sites, for a host's check before any hook is written (each must still be a CALL rel32). */
	std::array<CallSite, 4> CaptureCallSites();
	/** @brief Whether the capture's detour (the engine's attach queue drain) went in: false before InstallCapture, or when it failed. */
	bool CaptureDetourAttached();

	/**
	 * @brief The engine's grass shader, from the first grass render pass seen by
	 * BSGrassShaderProperty::GetRenderPasses (vfunc 0x2A, chained with TruePBR's hook of the same slot).
	 * Null until a grass shape has been accumulated once.
	 */
	RE::BSShader* GrassShader();
}
