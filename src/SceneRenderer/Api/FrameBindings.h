#pragma once

// Resources that every DCLF draw reads at a fixed register. The install checks the registers for clashes.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace org::runtime
{
	enum class NullViewKind : std::uint32_t;
}

namespace SceneRenderer::Api
{
	class FrameBindingSelect;

	/** @brief A versioned feature buffer. select reads only handles made at scene setup. No answer leaves the register as the record set it. */
	struct FrameBinding
	{
		std::string_view name;
		std::uint32_t textureRegister = ~0u;
		void (*select)(FrameBindingSelect& a_select) = nullptr;
	};

	/** @brief Most published graph ids one frame texture may list. */
	inline constexpr std::size_t kFrameTextureGraphIds = 3;

	/**
	 * @brief A view every DCLF colour draw reads at a texture register. A register that a program reads and nobody registers is fatal.
	 *
	 * - view: render thread, per colour commit and per epoch of a view with its own frame constants. Null means the null texture.
	 *   Not needed for a texture that graphId names.
	 * - faces: the reflection faces read the texture too.
	 * - graphResources: ids a producer ported to ORG publishes the texture under (dclf-architecture.md, "Frame graph textures"). A commit
	 *   reads the graph resource when the view is that id's export, and imports the view otherwise.
	 * - facesGraphResources: ids the reflection faces read in place of the main view's texture. They read the first one published, and the
	 *   null texture until one is. Empty: they read what the main view reads.
	 * - graphId: render thread, per colour commit. Picks one of graphResources without matching a view, or returns empty for none.
	 * - standingGraphId: what the main view reads when graphId is empty, left from an earlier frame. The faces don't read it.
	 * - depth: the vertex stages and the Z-prepass read it too, by graphId. The producer writes it before the depth pass and not again
	 *   before the colour pass, or the two place the same vertex differently.
	 * - declared: how the shaders declare the register, which gives the null's dimension. Texture2D by default.
	 */
	struct FrameTexture
	{
		std::string_view name;
		std::uint32_t textureRegister = ~0u;
		void* (*view)() = nullptr;
		bool faces = false;
		std::array<std::string_view, kFrameTextureGraphIds> graphResources{};
		std::array<std::string_view, kFrameTextureGraphIds> facesGraphResources{};
		std::string_view (*graphId)() = nullptr;
		std::string_view (*standingGraphId)() = nullptr;
		bool depth = false;
		org::runtime::NullViewKind declared{};

		bool FacesOwnIds() const { return facesGraphResources != decltype(facesGraphResources){}; }
	};

	/**
	 * @brief Another feature's graph buffers, one per register from firstRegister up to the first empty id.
	 * indices runs on the render thread and writes their bindless indices. When it returns false the registers read null.
	 */
	struct FrameGraphBuffers
	{
		std::string_view name;
		std::uint32_t firstRegister = ~0u;
		std::array<std::string_view, 4> resources{};
		bool (*indices)(std::span<std::uint32_t> a_out) = nullptr;
	};

	/**
	 * @brief A small structured buffer whose contents the CPU gives every frame, read by every DCLF colour draw. contents runs on the render
	 * thread, per colour commit and per epoch of a view with its own frame constants, and returns stride * elements bytes, copied at once.
	 */
	struct FrameData
	{
		std::string_view name;
		std::uint32_t textureRegister = ~0u;
		std::uint32_t stride = 0;
		std::uint32_t elements = 0;
		std::span<const std::byte> (*contents)() = nullptr;
	};

	enum class ShaderStage : std::uint8_t
	{
		Vertex,
		Pixel,
	};

	/** @brief A constant buffer another feature binds per draw. What is bound there belongs to the last drawn object, so frame blocks skip it. */
	struct PerDrawBuffer
	{
		std::string_view name;
		ShaderStage stage = ShaderStage::Pixel;
		std::uint32_t constantRegister = ~0u;  // below D3D11's 14 constant buffer slots
	};
}
