#pragma once

struct ImDrawData;

/**
 * @brief Draws CS's ImGui frames with the render graph's backend (RenderGraph/ImGuiBasicRHI.h) at the Overlay frame anchor.
 *
 * ImGui draws onto the interface's target: the framebuffer, or HDR's UI texture. Textures that are D3D11 views (icons, cursors)
 * reach the graph as bindless descriptors: icons and cursors through their ORG copies (IconLoader), any other view through an
 * import of its image (DCLF::GpuTextures). A failure is fatal.
 *
 * Render thread, all of it.
 */
namespace ImGuiRenderer
{
	/** @brief Menu::Init: the backend installed. The render graph need not run yet. */
	void Init();

	/** @brief Menu's destructor: the backend shut down. */
	void Shutdown();

	/** @brief Before ImGui::NewFrame: declares the client and its pipeline, once, on the first frame with the render graph running. */
	void NewFrame();

	/** @brief After ImGui::Render: the frame drawn. */
	void RenderDrawData(ImDrawData* a_drawData);

	/** @brief ThemeManager's font reload: ImGui's textures destroyed (ImGui creates them again). */
	void InvalidateTextures();
}
