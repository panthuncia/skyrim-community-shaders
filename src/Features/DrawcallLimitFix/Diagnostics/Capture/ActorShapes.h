#pragma once

#include <string>

/**
 * @brief The capture's end/actor-shapes.tsv: every shape in the 3D of the player and the loaded actors, drawn or not, as the engine has
 * it. A missing hair, head or armour is hidden, has no shader, names a texture that native has not got, or is not there at all. With
 * end/left-out.tsv (Scene::Coordinator::LeftOutText), which has the same addresses, it says why DCLF does not draw one.
 */
namespace ActorShapes
{
	/** @brief Main thread. */
	std::string Text();
}
