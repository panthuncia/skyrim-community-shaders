#pragma once

#include <ORGModuleServices/ImGui/ImGuiBackend.h>

#include <cstdint>
#include <memory>
#include <span>

struct ImDrawData;
using RasterProgram = org::services::RasterProgram;

namespace org
{
	class RenderPass;
}

namespace FrameAnchors
{
	class Texture;
}

namespace RenderGraph::Frame
{
	class Inputs;
}

/** @brief CS's adapter for OMS's Dear ImGui backend (ORGModuleServices/ImGui/ImGuiBackend.h), which runs ImGui as render graph passes. */
namespace ImGuiBasicRHI
{
	/** @brief A full mip chain, with a view of all of it and one per level. */
	using Texture = org::services::imgui::Texture;

	/** @brief What a draw samples, and what keeps it alive. */
	using Binding = org::services::imgui::Binding;

	/** @brief Turns an ImTextureID the backend does not own into a binding; org::services::imgui::kNoIndex skips its draws. */
	using Resolver = org::services::imgui::Resolver;

	/** @brief The target's size, its colour format (an rhi::Format value) and ProgramFor's pipeline. */
	using Target = org::services::imgui::Target;

	/** @brief Call with no other renderer backend installed. */
	void Init();

	/** @brief Destroys every texture. ImGui recreates them for the next backend. */
	void Shutdown();

	/** @brief After a font reload, for example: ImGui recreates the textures next frame. */
	void InvalidateTextures();

	/** @brief RGBA8, one span per level, uploaded with the next Commit. Render thread. Null on failure. */
	std::shared_ptr<Texture> MakeTexture(std::uint32_t a_width, std::uint32_t a_height, std::span<const std::span<const std::byte>> a_levels,
		const char* a_name);

	/** @brief a_mip -1 means the whole chain. */
	Binding BindingOf(const std::shared_ptr<Texture>& a_texture, int a_mip);

	/** @brief Render owner, before the overlay's client is declared. The pipeline follows the interface's target format, so HdrEnabled. */
	void DeclareProgram();

	/** @brief Render thread, in a client's key or make that depends on HdrEnabled. */
	std::shared_ptr<const RasterProgram> ProgramFor(const RenderGraph::Frame::Inputs& a_in);

	/** @brief Stages geometry and uploads for the current run, inside the pass's epoch. False when the frame cannot be drawn. */
	bool Commit(ImDrawData* a_drawData, const Target& a_target, const Resolver& a_resolve);

	/** @brief Reads every atlas page and a_input, which Binding::input 0 names. Null without atlas pages. */
	std::shared_ptr<org::RenderPass> MakePass(FrameAnchors::Texture a_target, FrameAnchors::Texture a_input);

	/** @brief Comes before the draw pass. Null without atlas pages. */
	std::shared_ptr<org::RenderPass> MakeUploadPass();
}
