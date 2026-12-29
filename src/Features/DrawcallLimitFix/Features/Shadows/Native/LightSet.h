#pragma once

// The frame's kept shadow lights as values, for the shadow maps, the shadow masks and the lens flares. The game side makes the set right
// after the caster selection. The render half adopts it and reads no shadow light, light camera or selection global. The set holds no
// references, since one would change the engine's own lifetime tests (the queued lights' orphan sweep, the sun light's teardown at a
// cell change), so its lights are keys only.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "EnginePorts/ImageSpace/LensFlareData.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "RE/N/NiFrustum.h"
#include "RE/N/NiPoint3.h"
#include "RE/N/NiTransform.h"

namespace RE
{
	class BSShaderAccumulator;
	class BSShadowLight;
	class ShadowSceneNode;
}

namespace SceneRenderer
{
	class ShadowViews;
}

namespace DCLF
{
	struct LightSelectionFrame;
}

namespace DCLF::Features::Shadows::Sun
{
	struct SunFrame;
}

namespace DCLF::Features::Shadows::Local
{
	struct LightFrame;
	struct FocusFrame;
}

namespace DCLF::Features::Shadows::Native
{
	enum class LightKind : std::uint8_t
	{
		Directional,
		Frustum,
		Parabolic,
	};

	LightKind LightKindOf(const RE::BSShadowLight& a_light);

	/** @brief A descriptor's values once the shadow maps' bookkeeping ran. A target of -1 is none. */
	struct MapValues
	{
		std::int32_t target = -1;
		std::uint32_t slice = 0;
		std::array<float, 16> lightTransform{};
		bool culls = false;  // a culling process and the descriptor enabled: DCLF culls its casters into the view
	};

	/** @brief One RenderShadowmap call of the light's Render, in its order. */
	struct MapDraw
	{
		std::uint32_t view = ~0u;         // DCLF's shadow view (ShadowViews)
		std::uint32_t mode = 0;           // the accumulator's render mode
		std::array<float, 2> parabola{};  // a paraboloid's radius and side
		std::int32_t target = -1;         // the depth target and slice the draw clears when clear is set
		std::uint32_t slice = 0;
		bool clear = false;
		bool reused = false;  // the render side: the slice keeps an earlier frame's draw (ReuseSun), so it is neither cleared nor drawn
	};

	struct ShadowLight
	{
		const RE::BSShadowLight* light = nullptr;  // a key: the render side never reads through it
		LightKind kind = LightKind::Frustum;
		bool omni = false;
		std::uint32_t maps = 0;  // shadowMapCount
		std::uint32_t maskIndex = 0xFF;
		bool drawFocusShadows = false;
		bool farFlag = false;  // +0x63: the mask's ShadowLightParam.z takes the far value
		bool affectsLand = false;
		float biasScale = 0.0f;
		float spotFalloff = 0.0f;  // a frustum light's (+0x568)
		bool hasNiLight = false;
		bool hidden = false;
		std::array<float, 3> position{};
		std::array<float, 3> diffuse{};
		float radius = 0.0f;
		float fade = 0.0f;
		float lodDimmer = 0.0f;
		std::vector<MapValues> descriptors;  // shadowmapDescriptors, in order
		// focusShadowmapDescriptors, one per focus target, while the light draws focus shadows.
		std::vector<MapValues> focus;
		const char* missing = nullptr;  // what the light lacks for its maps, or null
		std::vector<MapDraw> draws;
		std::optional<RenderGraph::Engine::ImageSpace::LensFlareData> lensFlare;  // set when the light has a lens flare and lens flares are on
		// For the render side's pick (PickLights): the index in activeShadowLights, and a frustum light's camera.
		std::uint32_t order = 0;
		bool hasCamera = false;
		RE::NiTransform cameraWorld;
		RE::NiFrustum cameraFrustum;
	};

	struct MaskSettings
	{
		std::uint32_t filterMode = 0, filterBits = 0;
		bool sceneShadows = false;
		bool focusTargets = false;  // AE 107156: the scene's shadows on and a focus target listed
		// Each focus target's FocusShadowFadeParam (SetupTechnique, AE 107759): 1 near, 0 at the far distance and negative past it.
		std::uint32_t focusCount = 0;
		std::array<float, 4> focusFade{};
		float poisson = 0.0f, resolution = 1.0f, farParam = 0.0f, biasScale = 0.0f, sunBiasScale = 0.0f, secondBiasScale = 0.0f;
	};

	/** @brief The scene node's sun light (sunShadowDirLight): the cascades' count and split distances. */
	struct SunSplits
	{
		const RE::BSShadowLight* light = nullptr;  // a key
		std::uint32_t maps = 0;
		std::array<float, 3> start{}, end{};
		// After the maps' bookkeeping, kept or not (CaptureSet only), for Deferred's cascade record.
		std::vector<MapValues> descriptors;
	};

	/**
	 * @brief Copies of the caster selection's working storage, which the next game half rewrites: the shadow view list (no coverage), the
	 * selection and the camera boards.
	 */
	struct CasterBoards
	{
		std::shared_ptr<const ShadowViews> views;
		std::shared_ptr<const LightSelectionFrame> selection;
		std::shared_ptr<const Sun::SunFrame> sun;
		std::shared_ptr<const Local::LightFrame> lights;
		std::shared_ptr<const Local::FocusFrame> focus;
	};

	/** @brief The frame's shadow lights, each once in slot order. The game half's set holds the selection's candidates, an adopted one those its drawn camera sees. */
	struct LightSet
	{
		std::vector<ShadowLight> lights;
		SunSplits sun;
		MaskSettings mask;
		CasterBoards boards;
		std::uint32_t freeSlices = 0;  // kSHADOWMAPS's slices free for the local lights, a bit each

		const ShadowLight* Find(const RE::BSShadowLight* a_light) const;
	};

	/** @brief a_light's values, read now. */
	ShadowLight ReadLight(const RE::BSShadowLight& a_light);

	std::vector<MapValues> ReadDescriptors(const RE::BSShadowLight& a_light);

	/** @brief The lights of a_node's shadowLightsAccum walk, read now. */
	std::vector<ShadowLight> ReadLights(const RE::ShadowSceneNode* a_node);

	MaskSettings ReadMaskSettings();

	/** @brief Null gives none. */
	SunSplits ReadSun(const RE::BSShadowLight* a_sun);

	/**
	 * @brief Game side, once the caster selection kept its lights and DCLF listed their views: does each light's shadow map bookkeeping
	 * (ShadowMapsNative), makes the set, then gives each light's maps back.
	 */
	void CaptureSet();

	/** @brief Sets what LastSet returns. Game side. */
	void MadeSet(std::shared_ptr<const LightSet> a_set);

	/** @brief The set CaptureSet made last, or null. */
	std::shared_ptr<const LightSet> LastSet();

	/**
	 * @brief Takes the set this frame draws. Render side, at the render half's start. The sun's cascades are refitted to the render frame's
	 * camera (Snapshot::FrameCamera::View), and only the candidates it sees stay.
	 */
	void AdoptSet(std::shared_ptr<const LightSet> a_set);

	/** @brief While a capture records, notes this render's pick and which maps drew in the portal history. Render side, after the shadow maps. */
	void NotePicks();

	/** @brief The adopted set, or null before the first world frame. Render side. */
	const LightSet* RenderSet();

	/** @brief The adopted set's boards when the calling thread owns rendering and is not in the game half. When null, read the working storage. */
	const CasterBoards* AdoptedBoards();
}
