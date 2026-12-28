#pragma once

// `SceneRenderer` is the renderer's core. DCLF is the name for what is built on it: the kinds of objects, the views, and the feature in the menu.
// The feature keeps its old name because settings, switches and the log use it.
//
// The ports live in namespace DCLF and are built on the scene renderer (namespace SceneRenderer): inside DCLF, the renderer's
// names (Api::, Draws::, Extensions::, GpuTextures, ...) resolve without qualification. Code outside DCLF qualifies them.
namespace SceneRenderer
{
}

namespace DCLF
{
	using namespace ::SceneRenderer;
}
