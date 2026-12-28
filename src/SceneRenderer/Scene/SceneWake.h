#pragma once

#include <array>
#include <cstdint>

namespace SceneRenderer
{
	/**
	 * @brief What woke the scene pump. A source wakes a pass only when its effect is wanted before the frame's own pass.
	 *
	 * The hidden, leaf, value and property sources wake only outside the frame's render (Main::Draw to Present). Inside it the
	 * engine sets and undoes them for its own views, and the frame's next pass takes them. Per-frame queues never wake.
	 */
	enum class SceneWake : std::uint8_t
	{
		FrameInput,      // the frame inputs and the ahead context (once a frame)
		Attach,          // the tracker: an attach in the world
		Detach,          // the tracker: a detach
		Hidden,          // the tracker: a hidden bit store
		Leaf,            // the tracker: a geometry's property or alpha swapped
		PropertyUpdate,  // the tracker: a property's values
		AlphaUpdate,     // the tracker: an alpha property's values
		PropertyEvent,   // a property's flags, material or controller (SceneEvents)
		SwitchEvent,     // the tracker: a switch's selection
		TextureReply,    // a binding's texture answered (GpuTextures)
		Catalog,         // the pipeline lane's new catalog
		LoadDrain,       // a Present or frame start under a load screen (the queues drained once a call)
		Capture,         // the game half's captures for the pass (the category capture, the mirror probe)
		Channel,         // an engine channel's wake (Api::WakeSource::Pass: Extensions::WakeChannel, its SceneStack events)
		Holders,         // a holder census asks the scene lane for its counts
		Count
	};
	/** @brief Whether the source is an engine write's event. A load pushes thousands of them a frame. A switch without a default, so a new source is asked about. */
	constexpr bool IsEngineEvent(SceneWake a_source)
	{
		switch (a_source) {
		case SceneWake::Attach:
		case SceneWake::Detach:
		case SceneWake::Hidden:
		case SceneWake::Leaf:
		case SceneWake::PropertyUpdate:
		case SceneWake::AlphaUpdate:
		case SceneWake::PropertyEvent:
		case SceneWake::SwitchEvent:
			return true;
		case SceneWake::FrameInput:
		case SceneWake::TextureReply:
		case SceneWake::Catalog:
		case SceneWake::LoadDrain:
		case SceneWake::Capture:
		case SceneWake::Channel:
		case SceneWake::Holders:
		case SceneWake::Count:
			return false;
		}
		return false;
	}
	inline constexpr std::array<const char*, static_cast<std::size_t>(SceneWake::Count)> kSceneWakeNames{ "frame input", "attach", "detach",
		"hidden", "leaf swap", "property values", "alpha values", "property event", "switch", "texture reply",
		"catalog", "load drain", "captures", "channel", "holders" };

	/**
	 * @brief Any thread, after the push it announces. Cheap when the source is already pending. A wake while a pass runs queues one more.
	 * Does nothing before StartScenePump, while passes run inline, or for engine events during a load screen.
	 */
	void WakeScenePass(SceneWake a_source);
	inline void WakeScenePropertyEvent() { WakeScenePass(SceneWake::PropertyEvent); }
	inline void WakeSceneTextureReply() { WakeScenePass(SceneWake::TextureReply); }
	/** @brief Engine event wakes are held while a load screen is up. */
	void SetScenePassLoading(bool a_loading);
	/** @brief Pushes made inside the frame's render, which did not wake. */
	std::array<std::uint64_t, static_cast<std::size_t>(SceneWake::Count)> TakeScenePassDeferred();

	/** @brief Folds this thread's wakes into one, made when the outermost batch ends. */
	class ScenePassWakeBatch
	{
	public:
		ScenePassWakeBatch();
		~ScenePassWakeBatch();
		ScenePassWakeBatch(const ScenePassWakeBatch&) = delete;
		ScenePassWakeBatch& operator=(const ScenePassWakeBatch&) = delete;
	};
}
