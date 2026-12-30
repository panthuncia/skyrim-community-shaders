#pragma once

// Self-contained because features include it.

#include "SceneRenderer/Api/Epochs.h"
#include "SceneRenderer/Api/ObjectContributors.h"
#include "SceneRenderer/Api/Views.h"

#include "RenderGraph/RenderGraphRuntime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace SceneRenderer::Draws
{
	// An epoch is its row index in the schedule, resolved once at the end of InstallFeatures.
	constexpr std::uint32_t kMaxEpochs = 12;
	constexpr std::uint32_t kNoEpoch = ~0u;

	/** @brief A view set, such as the reflection faces or first person, drawn by epochs of its own. */
	using ViewKind = Api::ViewSetId;
	constexpr std::size_t kViews = Api::kMaxViewSets;
	constexpr std::size_t ViewIndex(ViewKind a_kind) { return a_kind.index; }

	constexpr std::size_t kDepthShape = static_cast<std::size_t>(Api::MainShape::Depth), kColourShape = static_cast<std::size_t>(Api::MainShape::Colour);
	// One shape holds both the shadow views and the occlusion maps.
	constexpr std::uint32_t kShadowShape = 0, kShadowShapes = 1;

	/**
	 * @brief Why an epoch draws nothing in a frame, decided from what the frame's Begin adopted. An epoch DCLF must draw that is neither
	 * covered nor given a reason is an error (TapError::Uncovered).
	 */
	enum class NotDrawnReason : std::uint8_t
	{
		None,          // DCLF covers the epoch
		NotDrawing,    // DCLF has not drawn yet, or an adoption stopped it
		LoadScreen,
		NoShape,  // nothing of the epoch is in the scene
		HostNotDrawn,
	};

	constexpr const char* NotDrawnReasonName(NotDrawnReason a_state)
	{
		switch (a_state) {
		case NotDrawnReason::None:
			return "drawn";
		case NotDrawnReason::NotDrawing:
			return "not drawing";
		case NotDrawnReason::LoadScreen:
			return "load screen";
		case NotDrawnReason::NoShape:
			return "no shape";
		case NotDrawnReason::HostNotDrawn:
			return "host not drawn";
		}
		return "?";
	}

	enum class ShapeKind : std::uint8_t
	{
		Main,
		Shadow,
		View,
	};
	/** @brief sharesWith is always an earlier epoch. A hosted epoch has no recordings: its host records its passes and lists it in hostsMask. */
	struct EpochTraits
	{
		RenderGraphRuntime::Segment segment{};
		std::string_view name;
		ShapeKind shape = ShapeKind::Main;
		std::uint32_t index = 0;
		std::uint32_t sharesWith = kNoEpoch;
		bool claims = false;
		std::uint32_t hostedBy = kNoEpoch;
		std::uint32_t hostsMask = 0;
	};
	static_assert(kMaxEpochs <= 32, "EpochTraits::hostsMask (and a host commit's drawn bits) hold an epoch a bit");
	// Any thread, after InstallFeatures (EpochCount is zero before it).
	std::uint32_t EpochCount();
	const EpochTraits& EpochTraitsOf(std::uint32_t a_epoch);
	/** @brief The epoch that records a shape itself rather than sharing it. */
	std::uint32_t EpochOfShape(ShapeKind a_shape, std::uint32_t a_index);
	/** @brief kNoEpoch if unknown. This is a search, so look it up once. */
	std::uint32_t EpochById(std::string_view a_id);
	/** @brief A view's epochs: the one recording its shape, then the one sharing it, or kNoEpoch. */
	struct ViewEpochs
	{
		std::array<std::uint32_t, 2> epochs{ kNoEpoch, kNoEpoch };
		std::array<RenderGraphRuntime::Segment, 2> segments{};
	};
	/** @brief Any thread, after InstallFeatures. */
	const ViewEpochs& ViewEpochsOf(ViewKind a_kind);
}
