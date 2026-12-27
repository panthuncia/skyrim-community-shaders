#pragma once

#include "CloudCaptureWindow.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "RenderGraph/Frame/OneShot.h"
#include "Snapshot/FrameSnapshot.h"
#include "Utils/Game.h"

struct CloudShadows : Feature
{
private:
	static constexpr std::string_view MOD_ID = "139185";

public:
	static constexpr int kMaxCloudLayers = 32;

	/**
	* @brief Cloud Shadows' snapshot block: the sky's state and its cloud layers' geometry, captured on the game thread. The layer
	* keys identify the engine's cloud geometry by address only; nothing dereferences them.
	*/
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::CloudShadows;

		bool climate = false;                                       // the sky has a current climate
		std::uint32_t layerCount = 0;                               // the cloud layers that draw, at most kMaxCloudLayers
		std::array<Snapshot::EngineRef, kMaxCloudLayers> layers{};  // each layer's geometry, held as a key (never dereferenced)
		bool operator==(const Block&) const = default;
	};

	/** @brief Fills the block from the sky. Registered with Snapshot::RegisterCapture in PostPostLoad. Game thread. */
	static void Capture(Snapshot::Builder& a_builder);

	struct alignas(16) Settings
	{
		float Opacity = 0.5f;
		float pad[3];
	};

	/** @brief CloudShadowsSettings in SharedData.hlsli. */
	struct alignas(16) GpuSettings
	{
		float opacity = 0.0f;
		float occlusionCurrent = 0.0f;  // 1 while the occlusion cubemap is current (OcclusionCurrent), else 0
		float pad[2]{};
	};
	static_assert(sizeof(GpuSettings) == 16);

	Settings settings;

	virtual inline std::string GetName() override { return "Cloud Shadows"; }
	virtual std::string GetDisplayName() override { return T("feature.cloud_shadows.name", "Cloud Shadows"); }
	virtual inline std::string GetShortName() override { return "CloudShadows"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSky; }
	virtual inline std::string_view GetShaderDefineName() override { return "CLOUD_SHADOWS"; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.cloud_shadows.description", "Adds realistic cloud shadows that move across the landscape, creating dynamic lighting changes as clouds pass overhead, enhancing atmospheric immersion."),
			{ T("feature.cloud_shadows.key_feature_1", "Dynamic cloud shadow projection on terrain and objects"),
				T("feature.cloud_shadows.key_feature_2", "Configurable shadow opacity for artistic control"),
				T("feature.cloud_shadows.key_feature_3", "Real-time shadow movement synchronized with cloud motion"),
				T("feature.cloud_shadows.key_feature_4", "Cubemap-based shadow calculation for accurate projection"),
				T("feature.cloud_shadows.key_feature_5", "Enhanced sky rendering integration") } };
	};

	virtual inline bool HasShaderDefine(RE::BSShader::Type) override { return true; }

	/** @brief Set by ModifySky for a cloud layer of a reflection face, which also draws into that layer's occlusion. */
	bool overrideSky = false;
	/** @brief Set by ModifySky for a cloud layer of another view, which reads that layer's occlusion at t26. */
	bool bindLayerSelfShadow = false;
	/**
	 * @brief Drawcall Limit Fix's sky family latched a face's cloud draw of a_layer, which the render graph draws into that layer's face
	 * after the batch: records the layer as drawn and queues the clear of its face for the graph's draws.
	 * @param side Cubemap face index (0-5).
	 * @param layer Cloud layer (0 to kMaxCloudLayers - 1).
	 */
	void NoteGraphCloudLayer(int side, int layer);

	int currentLayerForDraw = 0;

	uint32_t renderedLayersMask[6] = {};
	uint32_t globalRenderedMask = 0;
	/** @brief A bit per face drawn since the last EarlyPrepass, whose layers it still has to propagate. */
	uint32_t drawnSides = 0;
	/** @brief Set once a weather without cloud layers asked for cloudlessClear. */
	bool occlusionClearedWithoutClouds = false;
	/** @brief The last layer's clear for a weather without cloud layers. */
	RenderGraph::Frame::OneShot cloudlessClear{ "the cloud occlusion's clear without clouds" };

	/** @brief Faces the reflections camera captures per frame and frames per full cube. */
	static constexpr uint32_t kCaptureFacesPerFrame = 2;
	static constexpr uint32_t kCaptureFramesPerCube = 6 / kCaptureFacesPerFrame;

	/** @brief Whether the captured faces and the occlusion copied from them belong to the current sky, on the CaptureFrame clock. */
	CloudCaptureWindow captureWindow{ .framesPerCube = kCaptureFramesPerCube };

	/**
	 * @brief The capture window's clock: render frames that adopted a new snapshot. A repeated render draws no faces, so it is
	 * not a gap. Render thread.
	 */
	uint32_t CaptureFrame();
	/**
	 * @brief Whether the occlusion holds a full cube of the current sky (captureWindow on the CaptureFrame clock). Every reader asks
	 * this, or its shader reads it as cloudShadowsSettings.OcclusionCurrent. Render thread.
	 */
	bool OcclusionCurrent() { return captureWindow.IsCopyCurrent(CaptureFrame()); }
	/** @brief Set when a face of the layer chain was written since the occlusion was last copied. */
	bool occlusionChanged = true;

public:
	using LayerOpPoint = CloudShadowsPasses::LayerOpPoint;

private:
	Util::FrameChecker frameChecker;
	Util::FrameChecker frame_checker[6];
	uint32_t captureFrame = 0;
	uint64_t captureFrameRender = UINT64_MAX;

	/** @brief Face a_face of layer a_layer cleared by the next run of a_point's anchor. */
	void ClearLayerFace(int a_layer, int a_face, LayerOpPoint a_point);
	/** @brief Face a_face of layer a_from copied into layer a_to by the next run of a_point's anchor. */
	void CopyLayerFace(int a_to, int a_from, int a_face, LayerOpPoint a_point);

public:
	/** @brief Makes the layer and occlusion cubemaps, the graph clients, and the blend state. */
	virtual void SetupResources() override;

	/** @brief Draws the ImGui settings UI for cloud shadow opacity. */
	virtual void DrawSettings() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	GpuSettings GetCommonBufferData();

	/**
	 * @brief Clears the cloud occlusion render target for a given cubemap face if not yet cleared this frame.
	 * @param side Cubemap face index (0-5).
	 */
	void CheckResourcesSide(int side);
	/**
	 * @brief Copies a finished face's layers into the faces that have not drawn them, and its top layer into the last layer. For the
	 * EarlyPrepass anchor, whose layer operations follow every face's draws.
	 * @param side Cubemap face index (0-5).
	 */
	void PropagateToCompletion(int side);

	/** @brief The layer of a cloud geometry, used only as a key, or -1. */
	int FindCloudLayer(const void* a_geometry);
	/**
	 * @brief Sets currentLayerForDraw and overrideSky or bindLayerSelfShadow for a cloud layer's draw.
	 * @param a_skyObjectType The sky object's type. Anything but clouds is ignored.
	 * @param a_geometry Its geometry, used only as a key.
	 * @param a_reflectionFace Whether the draw is for a reflection face or another view.
	 */
	void ModifySky(std::uint32_t a_skyObjectType, const void* a_geometry, bool a_reflectionFace);

	/** @brief Queues the copy of a changed occlusion while a capture is current. */
	virtual void ReflectionsPrepass() override;
	/** @brief Completes the captured faces. */
	virtual void EarlyPrepass() override;

	/** @brief Registers the snapshot capture. */
	virtual void PostPostLoad() override;
};
