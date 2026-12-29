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

	/** @brief The sky's state and its cloud layers' geometry. The layer keys are addresses that nothing dereferences. */
	struct Block
	{
		static constexpr Snapshot::BlockId kId = Snapshot::BlockId::CloudShadows;

		bool climate = false;                                       // the sky has a current climate
		std::uint32_t layerCount = 0;                               // the cloud layers that draw, at most kMaxCloudLayers
		std::array<Snapshot::EngineRef, kMaxCloudLayers> layers{};  // each layer's geometry, held as a key (never dereferenced)
		bool operator==(const Block&) const = default;
	};

	/** @brief Registered with Snapshot::RegisterCapture in PostPostLoad. Game thread. */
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

	/**
	 * @brief Drawcall Limit Fix's sky family latched a face's cloud draw of a_layer, which the render graph draws into that layer's face
	 * after the batch: records the layer as drawn and queues the clear of its face for the graph's draws.
	 * @param side Cubemap face index (0-5).
	 * @param layer Cloud layer (0 to kMaxCloudLayers - 1).
	 */
	void NoteGraphCloudLayer(int side, int layer);

	uint32_t renderedLayersMask[6] = {};
	uint32_t globalRenderedMask = 0;
	/** @brief A bit per face drawn since the last EarlyPrepass, whose layers it still has to propagate. */
	uint32_t drawnSides = 0;
	bool occlusionClearedWithoutClouds = false;
	RenderGraph::Frame::OneShot cloudlessClear{ "the cloud occlusion's clear without clouds" };

	/** @brief Faces the reflections camera captures per frame and frames per full cube. */
	static constexpr uint32_t kCaptureFacesPerFrame = 2;
	static constexpr uint32_t kCaptureFramesPerCube = 6 / kCaptureFacesPerFrame;

	CloudCaptureWindow captureWindow{ .framesPerCube = kCaptureFramesPerCube };

	/** @brief Counts render frames that adopted a new snapshot. A repeated render draws no faces, so it is not a gap. Render thread. */
	uint32_t CaptureFrame();
	/** @brief Whether the occlusion holds a full cube of the current sky. Every reader must ask this or OcclusionCurrent in SharedData. Render thread. */
	bool OcclusionCurrent() { return captureWindow.IsCopyCurrent(CaptureFrame()); }
	bool occlusionChanged = true;

public:
	using LayerOpPoint = CloudShadowsPasses::LayerOpPoint;

private:
	Util::FrameChecker frameChecker;
	Util::FrameChecker frame_checker[6];
	uint32_t captureFrame = 0;
	uint64_t captureFrameRender = UINT64_MAX;

	/** @brief Clears a face of a layer in the next run of a_point's anchor. */
	void ClearLayerFace(int a_layer, int a_face, LayerOpPoint a_point);
	/** @brief Copies a face of layer a_from into layer a_to in the next run of a_point's anchor. */
	void CopyLayerFace(int a_to, int a_from, int a_face, LayerOpPoint a_point);

public:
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
	/** @brief Copies a finished face's layers into the faces that have not drawn them, and its top layer into the last layer. */
	void PropagateToCompletion(int side);

	int FindCloudLayer(const void* a_geometry);
	/**
	 * @brief The cloud layer a sky draw belongs to, or -1. A reflection face's draw of it also draws into the layer's occlusion, and
	 * the main view's reads that occlusion at t26. Notes that the weather has clouds.
	 * @param a_skyObjectType The sky object's type. Anything but clouds is ignored.
	 * @param a_geometry Its geometry, used only as a key.
	 */
	int CloudLayerOfDraw(std::uint32_t a_skyObjectType, const void* a_geometry);

	virtual void ReflectionsPrepass() override;
	virtual void EarlyPrepass() override;

	virtual void PostPostLoad() override;
};
