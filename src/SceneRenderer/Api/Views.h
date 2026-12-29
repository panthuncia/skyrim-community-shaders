#pragma once

// View sets: views drawn from the scene list, possibly in the engine's place, and the work a feature does for them at engine points.

#include "SceneRenderer/Api/Settings.h"
#include "SceneRenderer/Api/ViewCommon.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace SceneRenderer::Api
{
	class ViewCoverage;
	class ViewRootCapture;

	/** @brief The most view sets an install may register. The features have three: the reflection cube, first person and the terrain bake. */
	inline constexpr std::size_t kMaxViewSets = 4;
	/** @brief The most faces a set may have. A face the set leaves unfilled culls and draws nothing, so its recordings hold. */
	inline constexpr std::uint32_t kMaxViewFaces = 24;

	/** @brief A registered view set: its index in registration order. */
	struct ViewSetId
	{
		std::uint8_t index = 0xFF;
		constexpr bool Valid() const { return index != 0xFF; }
		constexpr explicit operator bool() const { return Valid(); }
		constexpr bool operator==(const ViewSetId&) const = default;
	};
	inline constexpr ViewSetId kNoViewSet{};
	constexpr ViewSetId ViewSetAt(std::size_t a_index) { return { static_cast<std::uint8_t>(a_index) }; }

	/** @brief How a view's entries join its set phase. */
	enum class ViewMembership : std::uint8_t
	{
		CategoryRoot,   // only entries under the view's category root, in a phase of their own
		LodTechniques,  // main-eligible slots using a LOD Lighting technique, alongside the main phase
	};
	/** @brief A pipeline slot's key words, as a view set's pipeline rule sees them (Scene/Model/Records.h PipelineKey). */
	struct ViewSetSlot
	{
		std::uint32_t vertexDescriptor = 0;
		std::uint32_t pixelDescriptor = 0;
		std::uint32_t rasterFlags = 0;     // PipelineRasterFlags
		std::uint32_t passDescriptor = 0;  // the Lighting technique is bits 24-29
	};
	/**
	 * @brief The descriptors a view set draws a slot with. Core fills in the slot's own, the pixel descriptor without Deferred, and the
	 * rule may change them to draw the slot with another permutation.
	 */
	struct ViewSetPipeline
	{
		std::uint32_t vertexDescriptor = 0;
		std::uint32_t pixelDescriptor = 0;
	};
	/** @brief Returns false when the set does not draw the slot. Pure: the scene lane calls it. */
	using ViewSetPipelineRule = bool (*)(const ViewSetSlot& a_slot, ViewSetPipeline& a_out);

	/** @brief How a view's forward keys tell their view apart and cull. */
	struct ViewKeyRule
	{
		// The view's own ForwardPipelineKey bits. The pipeline lane finds the key's view by them, so at most one view may have none.
		std::uint32_t keyFlags = 0;
		// Cube faces mirror the image, so they cull front faces instead.
		bool cullBackFaces = false;
		// A define for the view's Lighting pixel stages, for a view that writes something other than shaded colour.
		std::string_view pixelDefine;
	};
	/**
	 * @brief How a view set's faces are culled and drawn.
	 *
	 * - cull: None draws every member untested (first person, whose skinned bounds do not follow its camera).
	 * - depth: Main draws into the main depth before the colour (first person). With None the colour draws write depth.
	 */
	struct ViewPipeline
	{
		enum class Cull : std::uint8_t
		{
			None,
			Frustum,
		};
		enum class Depth : std::uint8_t
		{
			None,
			Main,
		};
		Cull cull = Cull::Frustum;
		Depth depth = Depth::None;
	};

	/**
	 * @brief The pass keys a_pipeline takes, in order: view.build-draws, then view.depth and view.colour with a depth stage, else
	 * view.faces. The set's epochs must name each once, in this order.
	 */
	std::span<const std::string_view> ViewPipelineStages(const ViewPipeline& a_pipeline);

	/**
	 * @brief A view's shape, which tells its epochs apart.
	 *
	 * - forwardPart: the view has blended draws of its own. The CPU pipeline sorts them and draws them after the buckets.
	 * - depthRange: the viewport's maximum depth until the view's work sets one.
	 */
	struct ViewShape
	{
		std::uint32_t faces = 1;
		bool trees = false;
		bool forwardPart = false;
		std::uint32_t viewBits = 0;
		std::string_view name, prefix, blocks, target;
		struct Labels
		{
			std::string_view map, tables, latches, blocks, trees;
		} labels;
		float depthRange = 1.0f;
		// Owned targets only: a face's size. The colour target has a layer per face.
		std::uint32_t width = 0, height = 0;
		ViewPipeline pipeline;
	};
	enum class ViewShapeLife : std::uint8_t
	{
		KeepLast,
		DropWhenNone,
	};
	enum class ViewArea : std::uint8_t
	{
		Target,
		MainColourViewport,
	};
	enum class ViewTargetImport : std::uint8_t
	{
		ColourWithOwnDepth,  // an engine colour target the feature hands to ImportViewTarget, with Core's depth
		DepthTarget,         // the main depth copy, drawn with the main colour targets (depth Main)
		// A colour array with a layer per face, and a depth, both made by Core. Later passes read the array as "<prefix>.<target>".
		// A feature whose own passes read it may make the array itself (IndirectDraws::SetViewOwnedTarget).
		Owned,
	};

	/**
	 * @brief A view that is DCLF's. Its callbacks run once per frame.
	 *
	 * - forwardDecals: decals on the view's entries draw in the view's forward part instead of the engine.
	 * - membership: CategoryRoot also stops the hidden-chain test at the root, whose hidden bit belongs to the view.
	 * - covered: render thread at the frame's start. Returns whether the view's epochs draw its members this frame.
	 * - captureRoot: CategoryRoot only. Returns the view's root and the engine pointers it is found from.
	 */
	struct ViewContribution
	{
		bool forwardDecals = false;
		std::uint8_t phase = 0;
		ViewMembership membership = ViewMembership::LodTechniques;
		ViewKeyRule keys;
		ViewShape shape;
		ViewShapeLife life = ViewShapeLife::KeepLast;
		ViewArea area = ViewArea::Target;
		ViewTargetImport targetImport = ViewTargetImport::ColourWithOwnDepth;
		bool coveredInitially = false;
		bool (*covered)(const ViewCoverage& a_coverage) = nullptr;
		void (*captureRoot)(ViewRootCapture& a_capture) = nullptr;
		// CPU frames draw the set too, frustum-culled. Without it they draw nothing for the set, because they record none of its passes.
		// Only one set with depth Main can take part: its colour is drawn at the first-person site.
		bool cpuPipeline = false;
		// Null draws every slot with its own descriptors.
		ViewSetPipelineRule pipelines = nullptr;
	};

	struct ViewWork
	{
		ViewSetId view;
		ViewPoint point = ViewPoint::Count;
		void (*run)(const ViewPointContext& a_context) = nullptr;
	};

	/** @brief An engine root a covered view's faces can draw instead of the engine. Each has one owner. */
	enum class ViewRoot : std::uint8_t
	{
		LodLandAndObjects,
		LodTrees,
		Count,
	};
	inline constexpr std::uint32_t ViewRootBit(ViewRoot a_root) { return 1u << static_cast<std::uint32_t>(a_root); }

	class ViewRootFrame;

	struct ViewRootContribution
	{
		ViewRoot root = ViewRoot::Count;
		bool (*owned)(const ViewRootFrame& a_frame) = nullptr;
	};

	class CullHiddenNodes;

	enum class CullHiddenBit : std::uint8_t
	{
		AsNow,
		Hidden,
	};

	/** @brief Nodes whose hidden bit the engine toggles around the views. Membership reads the bit the views will see, not the live one. */
	struct CullHiddenSource
	{
		CullHiddenBit bit = CullHiddenBit::AsNow;
		void (*nodes)(CullHiddenNodes& a_nodes) = nullptr;
	};
}
