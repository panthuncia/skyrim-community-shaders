#pragma once

#include <d3d11.h>

#include <functional>
#include <memory>

#include "EnginePorts/Textures/EngineTextures.h"

/**
 * @brief Native mode: other plugins' textures on the engine's materials. A plugin's CreateTexture2D goes to the side device
 * (Tripwire::ForeignDraws), whose textures native cannot read, so a material that names one reads a native copy.
 *
 * It is a copy rather than a native texture from the start, because nothing at CreateTexture2D tells a texture for a material from an
 * overlay's icon or font atlas. Native would then have to mirror each of those back to the side device at every present it is drawn in.
 *
 * - The copy is made once something imports the view, and lives as long as the view, whose private data holds it. It takes as much
 *   video memory as the plugin's texture. The staging texture it is read through goes after each read.
 * - The first contents are read once the lists recorded so far ran, so a texture the plugin draws is not copied empty. Each later write
 *   through the engine's context makes the copy again (ForeignDraws::WatchSideTextureMapped), and the import follows (GpuTextures::NoteViewChanged).
 *   One copy is made at a time, from the newest contents, and materials draw with the last complete one meanwhile.
 * - The render thread only records the copy into the staging texture, maps and unmaps it. A lane reads the mapped bytes.
 * - A request for the view is answered once the copy is there, so its object joins the scene with the texture. Nothing waits on a thread.
 * - A texture array or a multisampled texture is not copied. CS_SIDE_TEXTURES=0 copies nothing: such materials get the null texture.
 */
namespace RenderGraph::Engine::SideTextures
{
	/** @brief Whether a_view is of another plugin's texture that native copies; the first call starts the copy. Any thread. */
	bool Follow(ID3D11ShaderResourceView* a_view);

	/** @brief Follow, and the first contents have not come yet. Any thread. */
	bool Waiting(ID3D11ShaderResourceView* a_view);

	/**
	 * @brief Runs a_run on a lane once the first copy was made or could not be. False, with a_run not kept, when that is settled or the
	 * view is not followed. a_run may hold the view. Any thread.
	 */
	bool WhenSettled(ID3D11ShaderResourceView* a_view, std::function<void()> a_run);

	/** @brief The newest copy, or null: not followed, not there yet, or it could not be made. Any thread. */
	std::shared_ptr<const Textures::Texture> Current(ID3D11ShaderResourceView* a_view);
}
