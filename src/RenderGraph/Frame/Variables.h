#pragma once

#include "EnginePorts/Targets/TargetRef.h"
#include "RenderGraph/Frame/PresentationConfig.h"
#include "Utils/Setting.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

/**
* @brief The frame-wide variables: typed, named inputs of a frame revision, the rows of kTable. A write that changes a value wakes the
* revision lane and logs a line; writing the same value does nothing, so writers may write every frame. The frame reads the values
* of the revision it adopted last, never the newest written ones.
*
* Features include this header, so it includes nothing of ORG or OMS.
*/
namespace RenderGraph::Frame::Vars
{
	struct Extent2D
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		friend bool operator==(const Extent2D&, const Extent2D&) = default;
	};

	struct Extent3D
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		std::uint32_t depth = 0;
		friend bool operator==(const Extent3D&, const Extent3D&) = default;
	};

	/** @brief Same values as Upscaling::UpscaleMethod. */
	enum class Upscaler : std::uint32_t
	{
		None,
		TAA,
		FSR,
		DLSS,
		XeSS,
	};

	/** @brief kSHADOWMAPS (EngineShadowMap) or kSHADOWMAPS_ESRAM (ShadowCascades). */
	struct ShadowMapShape
	{
		Extent2D size{};
		std::uint32_t format = 0;  // DXGI_FORMAT
		std::uint32_t slices = 0;
		friend bool operator==(const ShadowMapShape&, const ShadowMapShape&) = default;
	};

	/** @brief kREFLECTIONS. */
	struct CubemapShape
	{
		std::uint32_t size = 0;  // the edge of a face
		friend bool operator==(const CubemapShape&, const CubemapShape&) = default;
	};

	/** @brief What an upscaler SDK context is made for. */
	struct UpscalerOptions
	{
		Upscaler method = Upscaler::None;
		std::uint32_t qualityMode = 0;
		Extent2D output{};
		bool hdr = false;
		friend bool operator==(const UpscalerOptions&, const UpscalerOptions&) = default;
	};

	/** @brief Terrain Shadows' heightmap. A new one has a new id even at the same size. */
	struct HeightMapIdentity
	{
		std::uint64_t id = 0;  // 0 for none
		Extent2D size{};
		friend bool operator==(const HeightMapIdentity&, const HeightMapIdentity&) = default;
	};

	/** @brief The loops the engine's ImageSpace effects run, and the water's textures. ImageSpace.cpp (RaiseShape) writes it at events. */
	struct ImageSpaceShape
	{
		std::uint32_t luminanceLevels = 0;   // the HDR effect's chain, from kHDR_DOWNSAMPLE0's size and two engine flags
		std::uint32_t saoLevels = 0;         // RenderSSAO's
		std::uint32_t displacementSize = 0;  // kWATER_DISPLACEMENT's width, 0 before the engine made it
		std::uint32_t flowCopySize = 0;      // the width of the flow map that the flow copies write, 0 for none
		std::uint64_t flowMap = 0;           // the water's texture, 0 for none
		std::uint32_t effects = 0;           // those the engine has made, 0 before its ImageSpace manager exists
		std::uint32_t states = 0;            // the engine blend states made, of those the steps use
		std::uint32_t heightmapSteps = 0;    // the most wading heightmap steps one water update runs, from the engine timer
		bool taaWater = false;               // bTAAWater, or the console's ttaaw
		bool sao = false;                    // Screen Space GI's Vanilla SSAO, or the INI's setting without the feature
		friend bool operator==(const ImageSpaceShape&, const ImageSpaceShape&) = default;
	};

	/** @brief The swap chain's format, and whether it presents HDR10. */
	struct SurfaceFormat
	{
		std::uint32_t format = 0;  // DXGI_FORMAT, 0 before the presenter committed one
		bool hdr10 = false;
		friend bool operator==(const SurfaceFormat&, const SurfaceFormat&) = default;
	};

	/** @brief For a variable with no row in kTable, such as one derived from a setting. */
	inline constexpr std::uint32_t kNoTableIndex = UINT32_MAX;

	/** @brief A frame-wide variable, as declarations, readers and writers name it. */
	template <class T>
	struct Var
	{
		std::string_view name;
		std::uint32_t index = kNoTableIndex;
		bool sizes = true;  // false: no texture or buffer may be sized by it
	};

	namespace Detail
	{
		/** @brief Every variable starts at T{}. */
		template <class T>
		struct Row
		{
			using Type = T;
			std::string_view name;
			bool sizes = true;
			// Computed from earlier rows when a revision takes the values (Variables.cpp, DeclareDerived).
			bool derived = false;
		};
	}

	/** @brief A variable's index is its row. */
	inline constexpr std::tuple kTable{
		Detail::Row<Extent2D>{ "DisplaySize" },
		Detail::Row<UpscalerOptions>{ "UpscalerOptions" },
		// These two follow from the rows above in the same revision, so a revision never mixes one upscaler setting's render size with
		// another's method.
		Detail::Row<Upscaler>{ "UpscaleMethod", true, true },
		Detail::Row<Extent2D>{ "RenderSize", true, true },
		Detail::Row<bool>{ "HdrEnabled" },
		Detail::Row<ShadowMapShape>{ "EngineShadowMap" },
		Detail::Row<ShadowMapShape>{ "ShadowCascades" },
		Detail::Row<CubemapShape>{ "ReflectionCubemap" },
		Detail::Row<HeightMapIdentity>{ "HeightMap" },
		Detail::Row<SurfaceFormat>{ "PresenterFormat" },
		Detail::Row<ImageSpaceShape>{ "EngineImageSpace" },
		Detail::Row<FrameGen::PresentationConfig>{ "PresentationConfig" },
		Detail::Row<bool>{ "Interior" },
		Detail::Row<bool>{ "InteriorSunWindows" },
		Detail::Row<bool>{ "InteriorSunOpenings" },
		Detail::Row<bool>{ "InteriorSunOpeningsWork" },
		// A reload changes pipelines only.
		Detail::Row<std::uint64_t>{ "ShaderGeneration", false },
		// Every engine target's shape at the display size, and below it the same with the world's targets at the render size.
		Detail::Row<::RenderGraph::Engine::Targets::ShapeTable>{ "EngineTargetRecordedShapes" },
		Detail::Row<::RenderGraph::Engine::Targets::ShapeTable>{ "EngineTargetShapes", true, true },
		Detail::Row<Extent3D>{ "VolumetricLightingSize" },
		Detail::Row<std::uint32_t>{ "MemoryDemands" },
	};

	inline constexpr std::size_t kTableSize = std::tuple_size_v<std::remove_cvref_t<decltype(kTable)>>;

	namespace Detail
	{
		template <std::size_t I>
		using RowType = typename std::remove_cvref_t<decltype(std::get<I>(kTable))>::Type;

		/** @brief Does not compile for a name with no row or a row of another type. */
		template <class T, std::size_t... I>
		consteval Var<T> TableVar(std::string_view a_name, std::index_sequence<I...>)
		{
			Var<T> found{ a_name };
			bool typed = false;
			const auto match = [&](std::uint32_t a_index, std::string_view a_row, bool a_sizes, bool a_typed) {
				if (a_row != a_name)
					return;
				found.index = a_index;
				found.sizes = a_sizes;
				typed = a_typed;
			};
			(match(static_cast<std::uint32_t>(I), std::get<I>(kTable).name, std::get<I>(kTable).sizes, std::is_same_v<T, RowType<I>>), ...);
			if (found.index == kNoTableIndex || !typed)
				throw "no row of kTable has this name and type";
			return found;
		}

		template <class T>
		consteval Var<T> TableVar(std::string_view a_name)
		{
			return TableVar<T>(a_name, std::make_index_sequence<kTableSize>{});
		}
	}

	/** @brief The swap chain's back buffer and the engine's full-size targets. */
	constexpr Var<Extent2D> DisplaySize() { return Detail::TableVar<Extent2D>("DisplaySize"); }
	/** @brief The size the world renders at before upscaling. Derived. */
	constexpr Var<Extent2D> RenderSize() { return Detail::TableVar<Extent2D>("RenderSize"); }

	/** @brief The size of the world's screen targets; only those after the upscale are display-sized. */
	template <class Values>
	Extent2D WorldSize(const Values& a_values)
	{
		return a_values.Get(RenderSize());
	}

	/** @brief Derived. */
	constexpr Var<Upscaler> UpscaleMethod() { return Detail::TableVar<Upscaler>("UpscaleMethod"); }
	/** @brief Whether the frame is rendered for an HDR display. */
	constexpr Var<bool> HdrEnabled() { return Detail::TableVar<bool>("HdrEnabled"); }
	constexpr Var<ShadowMapShape> EngineShadowMap() { return Detail::TableVar<ShadowMapShape>("EngineShadowMap"); }
	/** @brief kSHADOWMAPS_ESRAM, which Volumetric Shadows reads. */
	constexpr Var<ShadowMapShape> ShadowCascades() { return Detail::TableVar<ShadowMapShape>("ShadowCascades"); }
	constexpr Var<CubemapShape> ReflectionCubemap() { return Detail::TableVar<CubemapShape>("ReflectionCubemap"); }
	constexpr Var<HeightMapIdentity> HeightMap() { return Detail::TableVar<HeightMapIdentity>("HeightMap"); }
	/** @brief The presenter's committed format. Frame generation's hudless colour takes it in SDR. */
	constexpr Var<SurfaceFormat> PresenterFormat() { return Detail::TableVar<SurfaceFormat>("PresenterFormat"); }
	/** @brief Named ...Var, since the struct has the plain name. Upscaling writes it from its settings. */
	constexpr Var<UpscalerOptions> UpscalerOptionsVar() { return Detail::TableVar<UpscalerOptions>("UpscalerOptions"); }
	constexpr Var<ImageSpaceShape> EngineImageSpace() { return Detail::TableVar<ImageSpaceShape>("EngineImageSpace"); }
	/** @brief A revision that changes it is adopted only once the swap chain has it (FrameGen::PresentationRevision). */
	constexpr Var<FrameGen::PresentationConfig> PresentationConfig() { return Detail::TableVar<FrameGen::PresentationConfig>("PresentationConfig"); }
	/** @brief The frame driver's engine sampler writes it at each Begin. */
	constexpr Var<bool> Interior() { return Detail::TableVar<bool>("Interior"); }
	/** @brief Whether the sun enters the interior only by mapped window panes and detected openings: the window entry maps exist only then. */
	constexpr Var<bool> InteriorSunWindows() { return Detail::TableVar<bool>("InteriorSunWindows"); }
	/** @brief Whether the cell detects openings: Interior Sun keeps those it found only then. */
	constexpr Var<bool> InteriorSunOpenings() { return Detail::TableVar<bool>("InteriorSunOpenings"); }
	/** @brief Whether an opening detection is due: its work memory exists only then. */
	constexpr Var<bool> InteriorSunOpeningsWork() { return Detail::TableVar<bool>("InteriorSunOpeningsWork"); }
	/** @brief The pipeline generation of a shader reload. Its revision is adopted once every graph is built with it (PipelineVersions.h). */
	constexpr Var<std::uint64_t> ShaderGeneration() { return Detail::TableVar<std::uint64_t>("ShaderGeneration"); }
	/** @brief Written at each target set. A change makes the changed targets' next versions. */
	constexpr Var<::RenderGraph::Engine::Targets::ShapeTable> EngineTargetRecordedShapes() { return Detail::TableVar<::RenderGraph::Engine::Targets::ShapeTable>("EngineTargetRecordedShapes"); }
	/** @brief Derived. */
	constexpr Var<::RenderGraph::Engine::Targets::ShapeTable> EngineTargetShapes() { return Detail::TableVar<::RenderGraph::Engine::Targets::ShapeTable>("EngineTargetShapes"); }
	/**
	* @brief The volume size in the engine's VL descriptor (+0x30 to +0x38), sampled at each Begin. It is set after CS's setup, and later
	* only by a quality change (the console, or CS's feature).
	*/
	constexpr Var<Extent3D> VolumetricLightingSize() { return Detail::TableVar<Extent3D>("VolumetricLightingSize"); }
	/** @brief A bit for each use whose on-demand memory exists. Only Frame/MemoryDemand.h writes and reads it. */
	constexpr Var<std::uint32_t> MemoryDemands() { return Detail::TableVar<std::uint32_t>("MemoryDemands"); }

	/** @brief TAA and none render at the display size. */
	constexpr bool UpscalesFromRenderSize(Upscaler a_method)
	{
		return a_method == Upscaler::FSR || a_method == Upscaler::DLSS || a_method == Upscaler::XeSS;
	}

	/** @brief The display size over the render size for Upscaling's qualityMode setting. */
	constexpr float UpscaleRatio(std::uint32_t a_qualityMode)
	{
		switch (a_qualityMode) {
		case 0:
			return 1.0f;  // native
		case 1:
			return 1.5f;  // quality
		case 2:
			return 1.7f;  // balanced
		case 3:
			return 2.0f;  // performance
		case 4:
			return 3.0f;  // ultra performance
		default:
			return 1.5f;
		}
	}

	/** @brief Rounded down. */
	constexpr Extent2D RenderSizeFor(const Extent2D& a_display, const UpscalerOptions& a_options)
	{
		if (!UpscalesFromRenderSize(a_options.method))
			return a_display;
		const float scale = 1.0f / UpscaleRatio(a_options.qualityMode);
		return { static_cast<std::uint32_t>(static_cast<float>(a_display.width) * scale), static_cast<std::uint32_t>(static_cast<float>(a_display.height) * scale) };
	}

	/** @brief Any thread. Returns whether the value changed. */
	template <class T>
	bool Set(Var<T> a_variable, const T& a_value, std::string_view a_writer);

	/** @brief Any thread. Adds one to a serial. A client's own serial is a CS::Setting. */
	void Raise(Var<std::uint64_t> a_variable, std::string_view a_writer);

	/** @brief Any thread. The newest written value, for writers that change one field. */
	template <class T>
	T Written(Var<T> a_variable);

	/** @brief Render thread. The last adopted value, or T{}. Copy it to keep it past the frame. */
	template <class T>
	const T& Adopted(Var<T> a_variable);

	/**
	* @brief Any thread. a_listener runs inside the adoption point of every revision that changes the variable, in the order added, once the
	* variables are the frame's and before its versions are. For work outside the frame use Revision::RegisterInputProducer.
	*/
	template <class T>
	void OnAdopted(Var<T> a_variable, std::function<void(const T& a_before, const T& a_now)> a_listener);

	namespace Detail
	{
		/** @brief Type-erased: a_listener takes the value's bytes. */
		void OnSettingAdopted(CS::SettingVariableId a_id, std::size_t a_size, std::function<void(const void* a_before, const void* a_now)> a_listener);
	}

	/** @brief The same for a setting, which must be bound. */
	template <class T>
	void OnAdopted(const CS::Setting<T>& a_setting, std::function<void(const T& a_before, const T& a_now)> a_listener)
	{
		static_assert(sizeof(T) <= CS::kAdoptedSettingCapacity, "a frame variable carries settings of 32 bytes or fewer");
		Detail::OnSettingAdopted(a_setting.Id(), sizeof(T), [listener = std::move(a_listener)](const void* a_before, const void* a_now) {
			T before{}, now{};
			std::memcpy(&before, a_before, sizeof(T));
			std::memcpy(&now, a_now, sizeof(T));
			listener(before, now);
		});
	}

	/** @brief Any thread. One event on a setting's variable. Settings are told apart by id. Matches CS::SettingRegistry::RaiseHook. */
	void RaiseSetting(std::uint32_t a_settingId, std::string_view a_name, const void* a_bytes, std::size_t a_size);

	/** @brief Logs the "[ORG] variables:" line, events per variable, and resets the window. */
	void LogStats();
}

template <>
struct std::formatter<RenderGraph::Frame::Vars::Extent2D> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::Extent2D& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "{}x{}", a_value.width, a_value.height);
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::Extent3D> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::Extent3D& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "{}x{}x{}", a_value.width, a_value.height, a_value.depth);
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::Upscaler> : std::formatter<std::string_view>
{
	auto format(RenderGraph::Frame::Vars::Upscaler a_value, std::format_context& a_context) const
	{
		using enum RenderGraph::Frame::Vars::Upscaler;
		std::string_view name = "unknown";
		switch (a_value) {
		case None:
			name = "None";
			break;
		case TAA:
			name = "TAA";
			break;
		case FSR:
			name = "FSR";
			break;
		case DLSS:
			name = "DLSS";
			break;
		case XeSS:
			name = "XeSS";
			break;
		}
		return std::format_to(a_context.out(), "{}", name);
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::ShadowMapShape> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::ShadowMapShape& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "{} format {} slices {}", a_value.size, a_value.format, a_value.slices);
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::CubemapShape> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::CubemapShape& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "{}", a_value.size);
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::ImageSpaceShape> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::ImageSpaceShape& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "luminance {} SAO {} displacement {} flow copies {} flow map {:#x} effects {} states {}{}{}", a_value.luminanceLevels,
			a_value.saoLevels, a_value.displacementSize, a_value.flowCopySize, a_value.flowMap, a_value.effects, a_value.states,
			a_value.taaWater ? " TAA water" : "", a_value.sao ? " SAO on" : "");
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::UpscalerOptions> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::UpscalerOptions& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "{} quality {} output {}{}", a_value.method, a_value.qualityMode, a_value.output, a_value.hdr ? " HDR" : "");
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::SurfaceFormat> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::SurfaceFormat& a_value, std::format_context& a_context) const
	{
		return std::format_to(a_context.out(), "format {}{}", a_value.format, a_value.hdr10 ? " HDR10" : "");
	}
};

template <>
struct std::formatter<RenderGraph::Frame::Vars::HeightMapIdentity> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Frame::Vars::HeightMapIdentity& a_value, std::format_context& a_context) const
	{
		if (!a_value.id)
			return std::format_to(a_context.out(), "none");
		return std::format_to(a_context.out(), "#{} {}", a_value.id, a_value.size);
	}
};

template <>
struct std::formatter<RenderGraph::Engine::Targets::ShapeTable> : std::formatter<std::string_view>
{
	auto format(const RenderGraph::Engine::Targets::ShapeTable& a_value, std::format_context& a_context) const
	{
		std::uint32_t known = 0;
		for (const auto& shape : a_value.colours)
			known += shape.width ? 1u : 0u;
		for (const auto& shape : a_value.depths)
			known += shape.width ? 1u : 0u;
		for (const auto& shape : a_value.cubes)
			known += shape.width ? 1u : 0u;
		for (const auto& shape : a_value.volumes)
			known += shape.width ? 1u : 0u;
		const auto& main = a_value.colours[1];  // RE::RENDER_TARGET::kMAIN
		return std::format_to(a_context.out(), "{} targets, kMAIN {}x{}", known, main.width, main.height);
	}
};
