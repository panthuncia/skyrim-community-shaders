#pragma once

// The published values of the scene's lights, for the CS features that capture lights. Implemented by SceneRenderer/Gpu/ScenePublish.cpp.

namespace RE
{
	class BSLight;
}

namespace SceneRenderer::ScenePublish
{
	/**
	* @brief A scene light's values as its writers left them. The LOD dimmer is not here: the main thread writes it once a drawn frame
	* (BSLight::CullAndFade), and a capture reads it there.
	*/
	struct LightRecord
	{
		float position[3];  // the NiLight's world translation
		float radius;       // NiLight radius.x
		float fade;         // NiLight fade
		float diffuse[3];   // NiLight diffuse
		bool hidden;        // the NiLight's kHidden
		bool mainOwned;     // its reference is the player or a projectile: the main thread writes it between seals
		bool operator==(const LightRecord&) const = default;
	};

	/**
	* @brief Main thread: a_light's values from the newest step's record, for a feature's capture. False for a light the main
	* thread writes (the player's, a projectile's), which is read live, and for a light CS has no record of.
	*/
	bool ReadLight(const RE::BSLight& a_light, LightRecord& a_out);

	/** @brief Any thread, right after a writer with no event wrote a_niLight (its maker, TESObjectLIGH::GenDynamic): its values are read again. */
	void NoteLightWritten(const void* a_niLight);
}
