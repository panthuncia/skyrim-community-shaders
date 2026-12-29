#include "VolumetricLightingPasses.h"
#include "Snapshot/EngineReads.h"

#include <winrt/base.h>

#include "EnginePorts/Pipeline/Descriptions.h"
#include "EnginePorts/Textures/NullTextures.h"
#include "Feature.h"
#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/DrawcallLimitFix/Features/Shadows/Native/LightSet.h"
#include "Features/InteriorSun.h"
#include "Features/InteriorSunWindowEntries.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Features/PhysicalSky/VolumetricCloudsPasses.h"
#include "Features/SkySync.h"
#include "Features/TerrainShadows.h"
#include "Features/TerrainShadows/TerrainShadowsPasses.h"
#include "Features/VolumetricLighting.h"
#include "Globals.h"
#include "RenderGraph/AnchorPasses.h"
#include "RenderGraph/CommonDefines.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/Declare.h"
#include "RenderGraph/Frame/Observed.h"
#include "RenderGraph/Frame/TemporalHistory.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/GraphResources.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RasterProgram.h"
#include "RenderGraph/Relocation/Holders.h"
#include "RenderGraph/RunGate.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"
#include "Simulation/Step.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"
#include "State.h"
#include "Utils/Game.h"
#include "Utils/Logging.h"

#include <Render/LatchBlock.h>
#include <Resources/ExternalTextureResource.h>
#include <rhi_helpers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace
{
	using Anchor = FrameAnchors::Anchor;
	using RenderTarget = RE::RENDER_TARGETS::RENDER_TARGET;
	using DepthTarget = RE::RENDER_TARGETS_DEPTHSTENCIL::RENDER_TARGET_DEPTHSTENCIL;
	namespace AnchorPasses = RenderGraph::AnchorPasses;
	namespace Pipeline = RenderGraph::Engine::Pipeline;
	namespace WindowEntries = DCLF::Integrations::InteriorSun::WindowEntries;

	constexpr const char* kClientId = "cs.volumetric-lighting";
	constexpr Anchor kAnchor = Anchor::VolumetricLighting;
	constexpr const char* kLogPrefix = "[ORG] Volumetric Lighting";
	// The size SetComputeShaderConstants uses for the density generation's PerTechnique block.
	constexpr std::size_t kGenerateBytes = 0x180;
	constexpr std::uint32_t kGenerateRows = static_cast<std::uint32_t>(kGenerateBytes / 16);

	// The apply writes one of the first two and reads the other, swapping by frame. The blurs go through the copy and end in the one the apply read.
	constexpr std::uint32_t kVolumetricTarget = RenderTarget::kIMAGESPACE_VOLUMETRIC_LIGHTING;
	constexpr std::uint32_t kPreviousTarget = RenderTarget::kIMAGESPACE_VOLUMETRIC_LIGHTING_PREVIOUS;
	constexpr std::uint32_t kSwapTarget = RenderTarget::kIMAGESPACE_VOLUMETRIC_LIGHTING_COPY;

	// Gate entries: noise, generate, the apply into either output (0 is kVolumetricTarget), the blurs by output, then the depth copy.
	constexpr std::uint32_t kNoiseEntry = 0;
	constexpr std::uint32_t kGenerateEntry = 1;
	constexpr std::uint32_t ApplyEntry(std::uint32_t a_output) { return 2 + a_output; }
	constexpr std::uint32_t BlurHEntry(std::uint32_t a_output) { return 4 + a_output; }
	constexpr std::uint32_t BlurVEntry(std::uint32_t a_output) { return 6 + a_output; }
	constexpr std::uint32_t kDepthCopyEntry = 8;
	constexpr std::uint32_t kGateEntries = kDepthCopyEntry + 1;

	using Float4 = std::array<float, 4>;

	// One run's values in the latch, one per shader's LATCH entry.
	struct LatchData
	{
		Float4 noise;  // the noise volume's size
		std::array<std::int32_t, 4> blur;
		Float4 applyIntensityTemporal;                   // g_IntensityX_TemporalY
		Float4 applyRepartition;                         // x is the repartition exponent
		std::array<Float4, kGenerateRows + 1> generate;  // the engine's block, then x is the inverse exponent
	};
	static_assert(offsetof(LatchData, applyIntensityTemporal) % 16 == 0 && offsetof(LatchData, generate) % 16 == 0 && sizeof(LatchData) % 16 == 0);

	/** @brief An engine sampler by its shadow state address and filter modes. */
	struct SamplerModes
	{
		std::uint32_t address = 0, filter = 0;
		auto operator<=>(const SamplerModes&) const = default;
	};
	// From the VL render (SE 100307) and the apply (SE 100475). The noise gradient is wrap point, the rest of the apply clamp linear.
	constexpr SamplerModes kClampPoint{ 0, 0 }, kClampLinear{ 0, 1 }, kNoiseModes{ 5, 1 }, kWrapPoint{ 3, 0 };

	/** @brief In texels, from the VL descriptor's +0x30, +0x34, +0x38. */
	struct VolumeSize
	{
		std::uint32_t width = 0, height = 0, depth = 0;
		auto operator<=>(const VolumeSize&) const = default;
		explicit operator bool() const { return width >= 32 && height >= 32 && depth > 0; }
	};

	/** @brief The density volume's description. The engine's accumulation volume format. */
	D3D11_TEXTURE3D_DESC VolumeDesc(const VolumeSize& a_size)
	{
		return CD3D11_TEXTURE3D_DESC(DXGI_FORMAT_R16_FLOAT, (std::max)(a_size.width, 1u), (std::max)(a_size.height, 1u), (std::max)(a_size.depth, 1u), 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
	}

	VolumeSize SizeOf(const VolumetricLighting::TextureSize& a_size)
	{
		return { static_cast<std::uint32_t>((std::max)(a_size.Width, 0)), static_cast<std::uint32_t>((std::max)(a_size.Height, 0)),
			static_cast<std::uint32_t>((std::max)(a_size.Depth, 0)) };
	}

	// ---- The engine's data ----

	/** @brief The VL descriptor (SE 100297, AE 107014). +0x00 intensity, +0x2C repartition range factor, +0x30 to +0x38 volume size. */
	const std::byte* Descriptor()
	{
		static REL::Relocation<const std::byte* (*)()> descriptor{ REL::RelocationID(100297, 107014) };
		return descriptor();
	}

	/** @brief SE 100298, AE 107015. The weather's value while it has one, else 0. */
	float TemporalFactor()
	{
		static REL::Relocation<float (*)()> temporal{ REL::RelocationID(100298, 107015) };
		return temporal();
	}

	/** @brief The noise gradient the apply binds at t4 (SE 100475, AE 107193), the same one the sky binds. Null before it loads. */
	ID3D11ShaderResourceView* NoiseGradientView()
	{
		CS_ENGINE_READ_MARK(ShaderManagerState, CapturePoint);
		const auto* holder = *reinterpret_cast<const std::byte* const*>(REL::RelocationID(525022, 411504).address());
		if (!holder)
			return nullptr;
		const auto* texture = *reinterpret_cast<const std::byte* const*>(holder + 0x48);
		return texture ? *reinterpret_cast<ID3D11ShaderResourceView* const*>(texture + 0x10) : nullptr;
	}

	/** @brief From the INI settings the VL render's first call uses to create the volume. */
	VolumeSize NoiseSize()
	{
		const auto setting = [](const char* a_name) -> std::uint32_t {
			auto* iniSettings = CS_ENGINE_READ(Ini, RecordTime, globals::game::iniSettingCollection);
			RE::Setting* found = iniSettings ? iniSettings->GetSetting(a_name) : nullptr;
			if (!found)
				if (auto* iniPrefSettings = CS_ENGINE_READ(Ini, RecordTime, globals::game::iniPrefSettingCollection))
					found = iniPrefSettings->GetSetting(a_name);
			return found ? static_cast<std::uint32_t>((std::max)(found->GetInteger(), 0)) : 0u;
		};
		return { setting("iVolumetricLightingNoiseTextureWidth:Display"), setting("iVolumetricLightingNoiseTextureHeight:Display"),
			setting("iVolumetricLightingNoiseTextureDepth:Display") };
	}

	/** @brief The render size and its last pixel. A per-frame constant, never a declaration. */
	std::array<std::int32_t, 4> BlurArea()
	{
		const float2 size = Util::RenderSize();
		const auto x = (std::max)(1, static_cast<std::int32_t>(size.x));
		const auto y = (std::max)(1, static_cast<std::int32_t>(size.y));
		return { x, y, x - 1, y - 1 };
	}

	// TG_DIM and WINDOW of ISVolumetricLightingBlurHCS/VCS.
	constexpr std::uint32_t kBlurGroup = 256;
	constexpr std::uint32_t kBlurWindow = static_cast<std::uint32_t>(VolumetricLighting::BlurWindow);

	// ---- State ----

	/** @brief Made once at Setup and shared by every registration. */
	struct VLFixed
	{
		// Queued at Setup.
		RenderGraph::Programs::Fixed<ComputeProgram> noise, generate, blurH, blurV;
		RenderGraph::Programs::Fixed<RasterProgram> apply;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> gate;
		std::unique_ptr<GraphResources::Texture3D> noiseVolume;
		VolumeSize noiseSize;
		rhi::Format outputFormat = rhi::Format::Unknown;
		// The feature is off, so it is the engine's own VL: no feature define, no Terrain or Cloud Shadows input, the engine's volume size.
		bool vanilla = false;
		bool windows = false;  // the generate reads Interior Sun's window entry maps (INTERIOR_SUN_WINDOWS)
		// Taken when a client is made, because the engine fills its table after CS's Setup.
		std::map<SamplerModes, org::OwnedDescriptorBinding> samplers;
		// The generate reads them for the clouds' shadow volume and mean while they are not on the graph.
		DCLF::NullTextures nulls{ VolumetricLightingPasses::kName };
	};

	/**
	* @brief What a registration reads that is not a revision variable: the sky's noise gradient, the published ids of Terrain and
	* Cloud Shadows, and whether Physical Sky's clouds wrote their shadow volume. The VL render finds them. A change invalidates
	* the client's key, and the next revision registers it again.
	*/
	struct VLInputs
	{
		ID3D11ShaderResourceView* noiseGradient = nullptr;
		std::string shadowHeights, cloudShadows;  // published ids, empty for none
		bool clouds = false;                      // the clouds' shadow volume and its mean, by id
		bool windows = false;                     // Interior Sun's window entry maps, by id
		friend bool operator==(const VLInputs&, const VLInputs&) = default;
	};

	/** @brief The client's key: the inputs the VL render found and the density volume's extent. */
	struct VLKey
	{
		VLInputs inputs;
		RenderGraph::Frame::DeclaredTransient3D::Extent extent{};
		friend bool operator==(const VLKey&, const VLKey&) = default;
	};

	/** @brief This frame's work, from RenderNative until ApplyNative runs it. */
	struct VLPending
	{
		VolumeSize size;
		std::array<Float4, kGenerateRows + 1> generateConstants{};
		float rangeFactor = 1.0f;
		std::optional<std::uint32_t> output;
		float intensity = 0.0f, temporal = 0.0f;
	};

	struct VLRun
	{
		std::uint32_t output = 0;
		VolumeSize size;
		bool noise = false;
		LatchData data{};
		std::array<std::uint32_t, 2> blurHGroups{}, blurVGroups{};
		// The commit of the build this run executes opened the gates.
		bool opened = false;
	};

	// ---- Native: the VL render from the snapshot ----

	using Block = VolumetricLightingPasses::Block;

	template <class T>
	T& Global(std::uint64_t a_se, std::uint64_t a_ae)
	{
		return *reinterpret_cast<T*>(REL::RelocationID(a_se, a_ae).address());
	}

	/** @brief The sun shadow light's NiLight, from BSShaderManager::State::shadowSceneNode[0]. Null without a sun. */
	const RE::NiLight* SunShadowLight()
	{
		const auto* node = Global<const RE::ShadowSceneNode*>(513211, 390951);
		const auto* sun = node ? node->GetRuntimeData().sunShadowDirLight : nullptr;
		return sun ? sun->light.get() : nullptr;
	}

	// The descriptor's floats are the weather's render data.
	using RenderData = RE::BSVolumetricLightingRenderData;
	static_assert(sizeof(RenderData) == sizeof(Block::descriptor));

	const RenderData& DataOf(const std::array<float, 12>& a_descriptor)
	{
		return *reinterpret_cast<const RenderData*>(a_descriptor.data());
	}

	// No CommonLib type has these: DrawWorld's switch that turns VL off with the INI's, and the VL apply effect's request for a frame
	// without the temporal blend.
	constexpr std::size_t kDrawWorldNoVL = 0x51;
	constexpr std::size_t kApplyNoTemporal = 0x9;

	/** @brief Game-side state the block carries from update to update. Game thread. */
	struct GameState
	{
		std::array<float, 12> descriptor{};
		bool descriptorRead = false;
		std::array<float, 3> noiseOffset{};
		std::uint32_t noTemporal = 0;
		std::minstd_rand random{ 0x5eed };
	};

	GameState& Game()
	{
		static GameState state;
		return state;
	}

	/** @brief Render-side state: the VL counter the engine kept at the descriptor's +0x88 (the targets' parity, the generate's row 22 w). */
	struct RenderState
	{
		std::uint32_t counter = 0;  // the runs the graph took: a skipped one leaves the last result and its parity
		bool drawn = false;         // the targets hold a run's result, and volumetric lighting has been on since
		std::uint32_t noTemporalSeen = 0;
		bool noTemporalRead = false;
	};

	RenderState& Rendered()
	{
		static RenderState state;
		return state;
	}

	/** @brief The capture (game thread): what the VL render (AE 107023, SE 100306 and its parts) reads of game data, and its noise step. */
	void CaptureBlock(Snapshot::Builder& a_builder)
	{
		auto& game = Game();
		Block block;
		// The engine's VL switch, or with the feature on CS's own: CS never gives the engine its settings.
		block.enabled = Global<bool>(527940, 414913);
		if (auto& feature = globals::features::volumetricLighting; feature.loaded) {
			const auto* tes = CS_ENGINE_READ(TES, CapturePoint, RE::TES::GetSingleton());
			const auto* cell = tes ? tes->interiorCell : nullptr;
			block.enabled = feature.NativeEnabled(cell != nullptr, cell && InteriorSun::CellHasSun(cell));
		}
		// The VL render's test: off while DrawWorld's switch and an INI switch are both set, or while 415052 is set.
		static REL::Relocation<const std::uint8_t* (*)()> drawWorld{ REL::RelocationID(100403, 107121) };
		const auto* world = drawWorld();
		block.active = !((world && world[kDrawWorldNoVL] && Global<bool>(513414, 391215)) || Global<bool>(528107, 415052));
		if (!std::exchange(game.descriptorRead, true))
			std::memcpy(game.descriptor.data(), Descriptor(), sizeof(game.descriptor));
		const bool renders = block.enabled && block.active;
		// The VL render copies the weather's render data into its descriptor while the copy switch is on.
		if (renders && Global<bool>(527941, 414914))
			std::memcpy(game.descriptor.data(), &Global<float>(527717, 414627), sizeof(game.descriptor));
		block.descriptor = game.descriptor;
		if (const auto* niLight = SunShadowLight()) {
			// A light shines along its world X axis, the rotation's first column.
			const auto& rotation = niLight->world.rotate.entry;
			const float x = rotation[0][0], y = rotation[1][0], z = rotation[2][0];
			const float length = std::sqrt(y * y + x * x + z * z);
			if (length > 1.0e-6f) {
				const float inverse = 1.0f / length;
				block.sunDirection = { inverse * x, inverse * y, inverse * z };
			}
			// The colour VL blends from, in the units its blend expects. With Physical Sky's light override on, Sky Sync puts the
			// procedural sun or moon in the light's diffuse, in the working space at Physical Sky's scale (its sun colour setting, often
			// near 100), after Sky::Update set the weather's colour. That light follows the sun and moon swap, the horizon dim and the
			// shadow caster VL samples, and its sunset hue comes from the transmittance the composite multiplies in. Divided by the
			// luminance of Physical Sky's full sun it is 1 at noon, as the engine's sun is, and keeps its relative change over the day
			// and night. Without the override the engine's own colour of this update is the light's diffuse.
			auto& linear = globals::features::linearLighting;
			const auto& diffuse = niLight->GetLightRuntimeData().diffuse;
			block.sunWorking = false;
			block.sunDiffuse = { diffuse.red, diffuse.green, diffuse.blue };
			if (linear.IsSunlightOverridden(niLight)) {
				// The working space's luminance weights: ACEScg's (AP1) or Rec. 709's.
				const bool ap1 = linear.IsACEScgActive();
				const auto luminance = [ap1](const RE::NiColor& a_c) {
					return ap1 ? 0.2722287f * a_c.red + 0.6740818f * a_c.green + 0.0536895f * a_c.blue :
					             0.2126f * a_c.red + 0.7152f * a_c.green + 0.0722f * a_c.blue;
				};
				const auto colors = globals::features::skySync.WorkingLightColors();
				if (const float full = colors ? luminance((*colors)[0]) : 0.0f; full > 1.0e-6f) {
					block.sunWorking = true;
					block.sunDiffuse = { diffuse.red / full, diffuse.green / full, diffuse.blue / full };
				} else {
					// An override without Physical Sky's colours: the engine's colour, which SetSunlightColor kept.
					const auto engine = linear.EngineLightColor(niLight);
					block.sunDiffuse = { engine.red, engine.green, engine.blue };
				}
			}
		}
		// The composite's colour is a game colour. With Linear Lighting on, NativeColour turns it into the
		// working space from these.
		auto& linear = globals::features::linearLighting;
		block.linearLighting = linear.loaded && linear.IsLinearLightingActive();
		block.acescg = block.linearLighting && linear.IsACEScgActive();
		block.cascadeFlag = Global<std::int32_t>(513334, 391108) == 1;
		block.temporal = TemporalFactor();
		block.noiseGradient = NoiseGradientView();
		// The apply effect's no-temporal request: it is taken here.
		if (const auto* manager = Global<const RE::ImageSpaceManager*>(527731, 414660); renders && manager)
			if (auto* apply = reinterpret_cast<std::byte*>(manager->GetRuntimeData().BSImagespaceShaderISApplyVolumetricLighting.get()); apply && *reinterpret_cast<const bool*>(apply + kApplyNoTemporal)) {
				*reinterpret_cast<bool*>(apply + kApplyNoTemporal) = false;
				++game.noTemporal;
			}
		block.noTemporal = game.noTemporal;
		// The noise scroll, as the engine's generate steps it: the wind's direction scaled by the density settings and a random factor per axis, by
		// the frame's delta. Once per game update, where the engine stepped once per VL render.
		if (renders) {
			const auto& density = DataOf(game.descriptor).density;
			const float step = Simulation::FrameSeconds() * density.size;
			const float scale = Global<float>(513203, 390935);
			const float angle = Global<float>(527660, 414577);
			std::uniform_real_distribution<float> unit(0.0f, 1.0f);
			const float r0 = unit(game.random), r1 = unit(game.random), r2 = unit(game.random);
			game.noiseOffset[1] += step * (std::cos(angle) * density.windSpeed * scale * r1);
			game.noiseOffset[2] += step * (r2 * density.fallingSpeed);
			game.noiseOffset[0] -= r0 * (std::sin(angle) * density.windSpeed * scale) * step;
		}
		block.noiseOffset = game.noiseOffset;
		a_builder.Set(block);
	}

	/**
	* @brief The generate's constants, laid out as the engine's, from the block and CS's frame: the main camera's view-projection
	* and its inverse, the sun's cascades as the shadow pass left them, the splits, the sun direction, the volume size, the noise scroll
	* and the eye, the density settings. a_counter is the VL counter before this render.
	*/
	std::array<Float4, kGenerateRows> GenerateRows(const Block& a_block, const Snapshot::CameraView& a_camera, const VolumeSize& a_size, std::uint32_t a_counter)
	{
		std::array<Float4, kGenerateRows> rows{};
		const auto& data = DataOf(a_block.descriptor);
		const auto transpose = [&](std::size_t a_row, const std::array<float, 16>& a_m) {
			for (std::size_t r = 0; r < 4; ++r)
				rows[a_row + r] = { a_m[r], a_m[4 + r], a_m[8 + r], a_m[12 + r] };
		};
		transpose(0, a_camera.viewProj);
		transpose(4, Snapshot::FrameCamera::Inverse(a_camera.viewProj));
		const float n = a_camera.frustum.fNear, f = a_camera.frustum.fFar;
		const RE::NiPoint3& eye = a_camera.position;
		// The sun's cascades from the frame's light set (the game half took them after the maps' bookkeeping): the count, the cascade
		// ends (+0x5a4) and each descriptor's light transform.
		const auto* set = DCLF::Features::Shadows::Native::RenderSet();
		if (const auto* sun = set && set->sun.light ? &set->sun : nullptr) {
			const auto count = sun->maps;
			const auto split = [&](float a_end) { return (a_end * f - f * n) / ((f - n) * a_end); };
			rows[17][0] = split(sun->end[0]);
			rows[17][1] = split(sun->end[1]);
			// The engine indexes its own row: a third cascade reads the row's z, which nothing writes.
			rows[17][2] = count >= 1 && count <= 3 ? rows[17][count - 1] : 0.0f;
			rows[17][3] = static_cast<float>(count);
			const auto cascades = (std::min)({ count, 2u, static_cast<std::uint32_t>(sun->descriptors.size()) });
			for (std::uint32_t i = 0; i < cascades; ++i) {
				auto m = sun->descriptors[i].lightTransform;
				for (std::size_t j = 0; j < 4; ++j)
					m[12 + j] = ((m[12 + j] + eye.x * m[j]) + eye.y * m[4 + j]) + eye.z * m[8 + j];
				for (std::size_t r = 0; r < 3; ++r)
					rows[8 + i * 3 + r] = { m[r], m[4 + r], m[8 + r], m[12 + r] };
			}
		}
		rows[18][0] = a_block.cascadeFlag ? 1.0f : 0.0f;
		rows[19] = { a_block.sunDirection[0], a_block.sunDirection[1], a_block.sunDirection[2], 0.0f };
		rows[20] = { static_cast<float>(a_size.width), static_cast<float>(a_size.height), static_cast<float>(a_size.depth), 0.0f };
		rows[21] = { a_block.noiseOffset[0] + eye.x, a_block.noiseOffset[1] + eye.y, a_block.noiseOffset[2] + eye.z, 1.0f / data.density.size };
		rows[22] = { eye.x, eye.y, eye.z, static_cast<float>(a_counter & 7) };
		rows[23] = { data.phaseFunction.contribution, data.phaseFunction.scattering, data.density.contribution, 0.0f };
		return rows;
	}
}

struct VolumetricLightingPasses::Impl
{
	std::shared_ptr<VLFixed> fixed;
	// The density volume, declared on the size settings and the Interior variable, or with the feature off on the engine's size.
	// A declared transient: each registration makes its own at the key's extent.
	RenderGraph::Frame::DeclaredTransient3D volume;
	// The client, declared on the inputs the last VL render found. The engine targets it reads are stable slots.
	RenderGraph::Frame::DeclaredClient client;
	RenderGraph::Frame::Observed<VLInputs> observed{ "VolumetricLighting.Inputs" };
	VLPending pending;
	std::optional<VLRun> run;
	RenderGraph::Frame::TemporalHistory history;  // the last run's blurred result, which the next apply blends with
	/** @brief What the last commit opened, until its stage is submitted. */
	struct CommittedRun
	{
		bool noise = false;
		VolumeSize size;
	};
	std::optional<CommittedRun> committed;
	bool noiseDone = false;
	bool announced = false;
	static constexpr std::uint32_t kLateSkipsLogged = 16;
	std::uint32_t lateSkips = 0;
	Util::ReasonLog skipped{ fmt::format("{}: a frame has no volumetric lighting", kLogPrefix) };

	/** @brief The engine's sampler, kept for the session. Fatal when its table has none. */
	AnchorPasses::Bind Sampler(SamplerModes a_modes)
	{
		auto& binding = fixed->samplers[a_modes];
		if (!binding) {
			auto* sampler = Pipeline::EngineSamplerState(a_modes.address, a_modes.filter);
			if (!sampler)
				Fatal(fmt::format("the engine's sampler (address {}, filter {}) has no graph form", a_modes.address, a_modes.filter));
			D3D11_SAMPLER_DESC desc{};
			sampler->GetDesc(&desc);
			binding = ShaderBindings::CreateSamplerFromD3D11(desc);
		}
		return AnchorPasses::Bind::Handle(binding.Index());
	}

	// ---- Declarations ----

	void DeclareVolume()
	{
		using namespace RenderGraph::Frame;
		const std::string name = "VolumetricLighting::Volume";
		// Written by the generate and read by the apply in the same run, so a transient. A new size registers the client again.
		const GraphResources::Options options{ .lifetime = GraphResources::Lifetime::Transient };
		if (fixed->vanilla) {
			// The engine sets its size from the INI's quality when it makes its ImageSpace, after this setup, and again at a quality
			// change (the console's command). One texel until the engine has a size.
			volume = DeclareTransient3D(
				name, DependsOn(Vars::VolumetricLightingSize()),
				[](const Inputs& a_in) {
					const auto engine = a_in.Get(Vars::VolumetricLightingSize());
					const VolumeSize size{ engine.width, engine.height, engine.depth };
					return VolumeDesc(size ? size : VolumeSize{ 1, 1, 1 });
				},
				options);
			return;
		}
		// The size for the location, and one texel while its VL is off.
		const auto& s = globals::features::volumetricLighting.settings;
		volume = DeclareTransient3D(
			name,
			DependsOn(Vars::Interior(), s.ExteriorEnabled, s.ExteriorQuality, s.ExteriorCustomSize, s.InteriorEnabled, s.InteriorQuality,
				s.InteriorCustomSize),
			[](const Inputs& a_in) {
				const auto& feature = globals::features::volumetricLighting;
				const auto& f = feature.settings;
				const bool interior = a_in.Get(Vars::Interior());
				if (!(interior ? a_in.Get(f.InteriorEnabled) : a_in.Get(f.ExteriorEnabled)))
					return VolumeDesc({ 1, 1, 1 });
				const auto size = interior ? feature.VolumeSizeFor(a_in.Get(f.InteriorQuality), a_in.Get(f.InteriorCustomSize)) :
				                             feature.VolumeSizeFor(a_in.Get(f.ExteriorQuality), a_in.Get(f.ExteriorCustomSize));
				return VolumeDesc(SizeOf(size));
			},
			options);
	}

	void DeclareClient()
	{
		// The volume's extent is part of the key, so a new size registers the client again.
		auto dependencies = RenderGraph::Frame::DependsOn(observed.Var(), globals::features::physicalSky.settings.enableVolumetricClouds);
		for (const auto& dependency : volume.Depends())
			dependencies.push_back(dependency);
		client = RenderGraph::Frame::DeclareClient<VLKey>(
			kClientId, std::move(dependencies),
			[this](const RenderGraph::Frame::Inputs& a_in) -> std::optional<VLKey> {
				// Until a VL render found the sky's noise gradient, there is no client. The volume is declared before the client.
				const auto* seen = observed.Get(a_in);
				if (!seen || !seen->noiseGradient)
					return std::nullopt;
				VLKey key{ *seen, volume.ExtentAt(a_in) };
				// The clouds' outputs only with the clouds on in the same revision.
				key.inputs.clouds = key.inputs.clouds && a_in.Get(globals::features::physicalSky.settings.enableVolumetricClouds);
				return key;
			},
			[this](const VLKey& a_key, FrameAnchors::ClientDesc& a_client) { return MakeClient(a_key, a_client); });
	}

	/** @brief In each VL render. A change is an event: the next revision registers a new client. */
	void Observe()
	{
		VLInputs seen;
		if (const auto* block = Snapshot::CurrentBlock<Block>())
			seen.noiseGradient = block->noiseGradient;
		if (!fixed->vanilla && globals::features::terrainShadows.loaded)
			seen.shadowHeights = TerrainShadowsPasses::kShadowHeightId;
		if (!fixed->vanilla && globals::features::cloudShadows.loaded)
			seen.cloudShadows = CloudShadowsPasses::kOcclusionId;
		// The shadow volume Physical Sky's clouds wrote last frame,
		// since they write it after the generate. Until a cloud run wrote them the generate reads the null texture, which is no cloud.
		const auto& physicalSky = globals::features::physicalSky;
		seen.clouds = !fixed->vanilla && physicalSky.loaded && physicalSky.VolumetricCloudsEnabled() && VolumetricCloudsPasses::OutputsWritten();
		seen.windows = WindowEntries::Declared();
		observed.Observe(seen);
	}

	/** @brief The registration for a new key, at the start of the revision that adopts it. A new volume size is a new key. */
	bool MakeClient(const VLKey& a_key, FrameAnchors::ClientDesc& a_client)
	{
		const auto& inputs = a_key.inputs;
		const std::shared_ptr<GraphResources::Texture3D> density = volume.Make(a_key.extent);
		const VolumeSize size{ a_key.extent[0], a_key.extent[1], a_key.extent[2] };
		const auto colour = [](std::uint32_t a_target) { return FrameAnchors::EngineTexture(FrameAnchors::Colour(a_target)); };
		const auto depthOf = [](DepthTarget a_target) { return FrameAnchors::EngineTexture(FrameAnchors::Depth(a_target)); };
		const FrameAnchors::Texture outputs[] = { colour(kVolumetricTarget), colour(kPreviousTarget) };
		const auto swap = colour(kSwapTarget), motionVectors = colour(RenderTarget::kMOTION_VECTOR);
		const auto depth = depthOf(DepthTarget::kMAIN), previousDepth = depthOf(DepthTarget::kMAIN_COPY);
		const auto shadowmap = depthOf(DepthTarget::kSHADOWMAPS_ESRAM), shadowmapVL = depthOf(DepthTarget::kVOLUMETRIC_LIGHTING_SHADOWMAPS_ESRAM);
		if (!outputs[0] || !outputs[1] || !swap || !motionVectors || !depth || !previousDepth || !shadowmap || !shadowmapVL)
			Fatal("an engine target or depth could not be imported");
		winrt::com_ptr<ID3D11Resource> resource;
		inputs.noiseGradient->GetResource(resource.put());
		const auto texture = resource.try_as<ID3D11Texture2D>();
		const FrameAnchors::Texture noiseGradient = texture ? FrameAnchors::ImportTexture("cs.d3d11.volumetric-lighting.noise-gradient", { .texture = texture.get(), .srv = inputs.noiseGradient, .immutable = true }) : nullptr;
		if (!noiseGradient)
			Fatal("the sky's noise gradient texture could not be imported");

		using AnchorPasses::Bind;
		using AnchorPasses::Dispatch;
		// Every step is gated, so the anchor can run in a frame phase.
		AnchorPasses::Builder passes(kAnchor, kClientId, 0, fixed->latch, fixed->gate);
		// Each list is its shader's resource list.
		passes.Add(Dispatch{ .name = "noise", .program = fixed->noise.Get(), .bindings = { Bind::Uav(*fixed->noiseVolume), Bind::Latch(offsetof(LatchData, noise)) }, .gate = kNoiseEntry });
		const auto nullTexture = Bind::Handle(fixed->nulls(DCLF::NullTextures::Kind::Texture2D));
		const auto nullVolume = Bind::Handle(fixed->nulls(DCLF::NullTextures::Kind::Texture3D));
		const auto feature = [](const std::string& a_id) { return a_id.empty() ? Bind::Unused() : Bind::Published(a_id); };
		std::vector<Bind> generate{
			Bind::Shared(),
			Sampler(kClampPoint),
			Sampler(kClampLinear),
			Sampler(kNoiseModes),
			Bind::SrvArray(shadowmap),
			Bind::SrvArray(shadowmapVL),
			Bind::Srv(*fixed->noiseVolume),
			Bind::Uav(*density),
			Bind::Latch(offsetof(LatchData, generate)),
			feature(inputs.shadowHeights),
			feature(inputs.cloudShadows),
			inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kShadowVolumeId) : nullVolume,
			inputs.clouds ? Bind::Published(VolumetricCloudsPasses::kCloudShadowMeanId) : nullTexture,
		};
		// The entry maps are one texel outside an interior with mapped windows, which reads as none, as the null texture does.
		if (fixed->windows)
			for (const auto id : WindowEntries::kEntryIds)
				generate.push_back(inputs.windows ? Bind::Published(id) : nullTexture);
		passes.Add(Dispatch{ .name = "generate", .program = fixed->generate.Get(), .bindings = std::move(generate), .gate = kGenerateEntry });
		// The apply, then the blurs, so each frame's three steps are adjacent.
		for (std::uint32_t o = 0; o < 2; ++o) {
			const auto& output = outputs[o];
			const auto& previous = outputs[1 - o];
			const auto linear = Sampler(kClampLinear);
			// The whole target, of the version each preparation binds. The shader keeps the engine's dynamic-resolution part.
			passes.Add(AnchorPasses::Draw{
				.name = fmt::format("apply.{}", o),
				.program = fixed->apply.Get(),
				.bindings = {
					Bind::Shared(),
					Bind::Srv(depth),
					Bind::Srv(previous),
					Bind::Srv(*density),
					Bind::Srv(noiseGradient),
					Bind::Srv(motionVectors),
					Bind::Srv(previousDepth),
					linear,
					linear,
					linear,
					Sampler(kWrapPoint),
					linear,
					linear,
					Bind::Latch(offsetof(LatchData, applyIntensityTemporal)),
				},
				.target = output,
				.gate = ApplyEntry(o),
			});
			const auto blur = Bind::Latch(offsetof(LatchData, blur));
			passes.Add(Dispatch{ .name = fmt::format("blur-h.{}", o),
				.program = fixed->blurH.Get(),
				.bindings = { Bind::Shared(), Bind::Srv(output), Bind::Srv(depth), Bind::Uav(swap), blur },
				.gate = BlurHEntry(o) });
			passes.Add(Dispatch{ .name = fmt::format("blur-v.{}", o),
				.program = fixed->blurV.Get(),
				.bindings = { Bind::Shared(), Bind::Srv(swap), Bind::Srv(depth), Bind::Uav(previous), blur },
				.gate = BlurVEntry(o) });
		}
		// The main depth goes into kMAIN_COPY, which next frame's apply reads at t6.
		passes.Add(AnchorPasses::Copy{ .name = "depth-copy", .source = depth, .target = previousDepth, .gate = kDepthCopyEntry });
		a_client.id = kClientId;
		a_client.passes = passes.TakeOrFatal("Volumetric Lighting");
		a_client.registerResources = [this, density](org::RenderGraph& a_graph) {
			fixed->noiseVolume->Register(a_graph);
			RenderGraph::Frame::RegisterTransients(a_graph, { density.get() });
		};
		// The commit and the gates are this registration's, so a run of an older build commits for the passes it holds.
		a_client.commit = [this, size](const FrameAnchors::Point&) { Commit(size); };
		a_client.active = [this] { return run.has_value(); };
		a_client.executed = [this](const FrameAnchors::Point&) { Executed(); };
		a_client.sharedConstants = true;
		a_client.gates = { fixed->gate };
		logger::info("{}: a client for the next revision (Terrain Shadows {}, Cloud Shadows {}, cloud shadow volume {}, volume {}x{}x{})", kLogPrefix,
			inputs.shadowHeights.empty() ? "off" : "by its published id", inputs.cloudShadows.empty() ? "off" : "by its published id",
			inputs.clouds ? "by its published id" : "null", size.width, size.height, size.depth);
		return true;
	}

	// ---- The frame's run ----

	/** @brief The apply and the blur: the frame's run, with the client and the volume size of the adopted revision. */
	void ApplyNative()
	{
		const auto frame = std::exchange(pending, {});
		if (!frame.output)
			return;
		Observe();
		const auto skip = [&](std::string_view a_reason) {
			skipped.Report(a_reason);
			// Once a frame ran, a change switches in with its revision and the old one draws until then, so every frame has it.
			if (announced && lateSkips < kLateSkipsLogged)
				logger::warn("{}: frame {} has no volumetric lighting after the first one ran ({}){}", kLogPrefix, globals::state->frameCount, a_reason,
					++lateSkips == kLateSkipsLogged ? "; later ones are counted only" : "");
		};
		if (!client.Registered()) {
			skip("the client is not registered yet (the first revision after a VL render found the sky's noise gradient registers it)");
			return;
		}
		VLRun next{ .output = *frame.output, .size = frame.size, .noise = !noiseDone };
		auto& data = next.data;
		const auto& noiseSize = fixed->noiseSize;
		data.noise = { static_cast<float>(noiseSize.width), static_cast<float>(noiseSize.height), static_cast<float>(noiseSize.depth), 0.0f };
		data.blur = BlurArea();
		// The apply blends with the last render's result at the last render's camera, so only a run without a gap or a cut has a history.
		const RenderGraph::Frame::TemporalHistory::Key historyKey{ static_cast<std::uint32_t>(data.blur[0]), static_cast<std::uint32_t>(data.blur[1]) };
		data.applyIntensityTemporal = { frame.intensity, history.Valid(historyKey) ? frame.temporal : 0.0f, 0.0f, 0.0f };
		data.applyRepartition = { frame.rangeFactor, 0.0f, 0.0f, 0.0f };
		data.generate = frame.generateConstants;
		// One group per row or column, each covering kBlurGroup - 2 * kBlurWindow pixels.
		const auto width = static_cast<std::uint32_t>(data.blur[0]), height = static_cast<std::uint32_t>(data.blur[1]);
		constexpr std::uint32_t span = kBlurGroup - 2 * kBlurWindow;
		next.blurHGroups = { Util::DivideRoundUp(width, span), height };
		next.blurVGroups = { width, Util::DivideRoundUp(height, span) };
		run = next;
		const auto result = FrameAnchors::Run(kAnchor);
		const bool opened = run->opened;
		run.reset();
		if (!result)
			skip(fmt::format("the anchor's run did not submit (status {})", static_cast<std::uint32_t>(result.status)));
		else if (!opened)
			skip("the frame's graph does not hold the client yet (until the revision that registered it is adopted)");
		else {
			history.Written(historyKey);
			++Rendered().counter;
			Rendered().drawn = true;
		}
	}

	/** @brief a_size is the volume's of the registration whose build this run executes. */
	void Commit(const VolumeSize& a_size)
	{
		committed.reset();
		if (!run)
			return;
		// An older registration's volume has another size. Its build draws nothing for this frame.
		if (run->size != a_size)
			return;
		run->opened = true;
		committed = CommittedRun{ .noise = run->noise, .size = run->size };
		const auto& gate = *fixed->gate;
		fixed->latch->WriteValue(RenderGraph::RunGate::Current(), 0, run->data);
		const auto& size = run->size;
		if (run->noise) {
			const auto& noise = fixed->noiseSize;
			gate.OpenDispatch(kNoiseEntry, noise.width >> 5, noise.height >> 5, noise.depth);
		}
		// 32x32 threads a group, each walking its whole column of slices and accumulating it.
		gate.OpenDispatch(kGenerateEntry, size.width >> 5, size.height >> 5, 1);
		gate.OpenDraw(ApplyEntry(run->output));
		gate.OpenDispatch(BlurHEntry(run->output), run->blurHGroups[0], run->blurHGroups[1], 1);
		gate.OpenDispatch(BlurVEntry(run->output), run->blurVGroups[0], run->blurVGroups[1], 1);
		gate.OpenDispatch(kDepthCopyEntry, 1);
	}

	/** @brief The noise volume counts as made once a run with it is submitted. */
	void Executed()
	{
		const auto done = std::exchange(committed, std::nullopt);
		if (!done)
			return;
		if (done->noise && !noiseDone) {
			noiseDone = true;
			// The fill is its only write. From now on ORG may move the volume (ReadOnly).
			::RenderGraph::Relocation::Seal(fixed->noiseVolume->Graph());
			logger::info("{}: the noise volume ({}x{}x{}) is made on the graph", kLogPrefix, fixed->noiseSize.width, fixed->noiseSize.height, fixed->noiseSize.depth);
		}
		if (!std::exchange(announced, true))
			logger::info("{}: the first frame's volumetric lighting ran on the graph ({}x{}x{} volume)", kLogPrefix, done->size.width, done->size.height, done->size.depth);
	}

	// ---- Native ----

	/** @brief The VL render's CPU work from the snapshot (RenderNative): the pending run the apply and the blur finish. */
	void RenderNative()
	{
		pending = {};
		const auto* block = Snapshot::CurrentBlock<Block>();
		const auto extent = volume ? volume.AdoptedExtent() : decltype(volume.AdoptedExtent()){};
		const VolumeSize size{ extent[0], extent[1], extent[2] };
		auto& rendered = Rendered();
		// The adopted revision can have volumetric lighting off, with a volume of one texel, while the snapshot still has it on.
		if (!block || !block->enabled || !block->active || !size) {
			rendered.drawn = false;
			return;
		}
		// The render frame's camera (the snapshot's, turned by late look): the volume follows the drawn view.
		const auto& camera = Snapshot::FrameCamera::View();
		if (!camera.valid)
			Fatal("a world frame's snapshot has no main camera");
		const auto& data = DataOf(block->descriptor);
		const auto rows = GenerateRows(*block, camera, size, rendered.counter);
		pending.size = size;
		pending.rangeFactor = data.samplingRepartition.rangeFactor;
		std::copy(rows.begin(), rows.end(), pending.generateConstants.begin());
		pending.generateConstants[kGenerateRows] = { pending.rangeFactor != 0.0f ? 1.0f / pending.rangeFactor : 0.0f, 0.0f, 0.0f, 0.0f };
		// The apply writes the target the counter's parity names once the run counts (RenderPostProcess: ~counter & 1 is the one it reads).
		pending.output = (rendered.counter + 1) & 1u;
		pending.intensity = data.intensity / static_cast<float>(size.depth);
		// A request for no temporal blend applies once, to the first render after it.
		if (!std::exchange(rendered.noTemporalRead, true))
			rendered.noTemporalSeen = block->noTemporal;
		const bool noTemporal = block->noTemporal != rendered.noTemporalSeen;
		rendered.noTemporalSeen = block->noTemporal;
		pending.temporal = noTemporal ? 0.0f : block->temporal;
	}
};

VolumetricLightingPasses::VolumetricLightingPasses() = default;
VolumetricLightingPasses::~VolumetricLightingPasses() = default;

void VolumetricLightingPasses::Install()
{
	Snapshot::RegisterCapture(&CaptureBlock);
	logger::info("{}: its capture is installed", kLogPrefix);
}

void VolumetricLightingPasses::Setup()
{
	if (!BeginSetup())
		return;
	auto* renderer = CS_ENGINE_READ(Renderer, Other, globals::game::renderer);
	if (!renderer)
		Fatal("there is no renderer");
	auto fixed = std::make_shared<VLFixed>();
	const auto& targets = renderer->GetRuntimeData().renderTargets;
	const auto formatOf = [&](std::uint32_t a_target) {
		D3D11_RENDER_TARGET_VIEW_DESC view{};
		if (!targets[a_target].RTV)
			return rhi::Format::Unknown;
		REX::W32::AsReal(targets[a_target].RTV)->GetDesc(&view);
		return rhi::helpers::ToRHI(view.Format);
	};
	fixed->outputFormat = formatOf(kVolumetricTarget);
	if (fixed->outputFormat == rhi::Format::Unknown || fixed->outputFormat != formatOf(kPreviousTarget))
		Fatal("the VL targets have no render target view, or two formats");

	// With the feature off the engine's shaders get no feature define.
	fixed->vanilla = !globals::features::volumetricLighting.loaded;
	fixed->windows = !fixed->vanilla && globals::features::interiorSun.HasShaderDefine(RE::BSShader::Type::ImageSpace) && globals::features::interiorSun.loaded;
	std::vector<std::pair<std::wstring, std::wstring>> defines;
	if (!fixed->vanilla)
		defines.emplace_back(RenderGraph::CommonDefines::kImageSpaceFeatures, L"");
	auto computeDefines = defines;
	computeDefines.emplace_back(L"CSHADER", L"");
	const auto compute = [&](const char* a_source, std::uint32_t a_words) {
		return RenderGraph::Programs::Queue("VolumetricLighting",
			ComputeProgram::Desc{ .source = a_source, .constantWords = a_words, .defines = computeDefines });
	};
	fixed->noise = compute("ISPerlinNoiseCS.hlsl", 3);
	fixed->generate = compute("ISVolumetricLightingAccumulateCS.hlsl", 17 + (fixed->windows ? WindowEntries::kCascades : 0));
	computeDefines.emplace_back(L"WINDOW", std::to_wstring(VolumetricLighting::BlurWindow));
	fixed->blurH = compute("ISVolumetricLightingBlurHCS.hlsl", 9);
	fixed->blurV = compute("ISVolumetricLightingBlurVCS.hlsl", 9);
	RasterProgram::Desc apply{};
	apply.pixelSource = "ISApplyVolumetricLighting.hlsl";
	// An FXC-era source.
	apply.languageVersion = L"2018";
	apply.constantWords = 18;
	apply.defines = defines;
	apply.targets = { { .format = fixed->outputFormat } };
	fixed->apply = RenderGraph::Programs::Queue("VolumetricLighting", std::move(apply));

	fixed->latch = RenderGraph::MakeLatch("cs.volumetric-lighting.latch", static_cast<std::uint32_t>(sizeof(LatchData)));
	fixed->gate = RenderGraph::RunGate::Create("cs.volumetric-lighting.gate", kGateEntries);

	// Made as the engine makes its own (AE 107023, R8_UNORM at the INI's size), filled once by ISPerlinNoiseCS.
	fixed->noiseSize = NoiseSize();
	if (!fixed->noiseSize)
		Fatal("the noise volume's INI size (iVolumetricLightingNoiseTexture*:Display) is not readable");
	CD3D11_TEXTURE3D_DESC noise(DXGI_FORMAT_R8_UNORM, fixed->noiseSize.width, fixed->noiseSize.height, fixed->noiseSize.depth, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
	fixed->noiseVolume = std::make_unique<GraphResources::Texture3D>(noise, "VolumetricLighting::Noise", GraphResources::Options{ .lifetime = GraphResources::Lifetime::Persistent });

	auto made = std::make_unique<Impl>();
	made->fixed = std::move(fixed);
	// The volume first, so the client's key never sees it missing. The volume follows the revisions.
	made->DeclareVolume();
	// The client exists from the first revision after a VL render found its inputs.
	made->DeclareClient();
	impl = std::move(made);
	logger::info("{}: on{}; noise volume {}x{}x{}; the volume and the client follow the frame revisions", kLogPrefix,
		impl->fixed->vanilla ? ", the feature off: the engine's volumetric lighting" : "", impl->fixed->noiseSize.width, impl->fixed->noiseSize.height,
		impl->fixed->noiseSize.depth);
}

bool VolumetricLightingPasses::NativeActive()
{
	const auto* block = Snapshot::CurrentBlock<Block>();
	return block && block->enabled && block->active;
}

std::array<float, 3> VolumetricLightingPasses::NativeColour()
{
	// AE 107017: the sun shadow light's diffuse blended toward the descriptor's colour by its blend factor, in Linear Lighting's
	// working space.
	const auto* block = Snapshot::CurrentBlock<Block>();
	if (!block)
		return {};
	const auto& data = DataOf(block->descriptor);
	const auto& sun = block->sunDiffuse;
	const float blend = data.customColor.contribution;
	// A working-space sun blends with the weather's colour in the working space; an engine sun blends in game units first.
	std::array<float, 3> custom{ data.color.red, data.color.green, data.color.blue };
	if (block->sunWorking && block->linearLighting)
		LinearLighting::SRGBToWorking(custom.data(), block->acescg);
	std::array<float, 3> colour{ (custom[0] - sun[0]) * blend + sun[0], (custom[1] - sun[1]) * blend + sun[1], (custom[2] - sun[2]) * blend + sun[2] };
	if (!block->sunWorking && block->linearLighting)
		LinearLighting::SRGBToWorking(colour.data(), block->acescg);
	return colour;
}

bool VolumetricLightingPasses::NativeDrawn()
{
	return Rendered().drawn;
}

std::uint32_t VolumetricLightingPasses::NativeParity()
{
	return ~Rendered().counter & 1u;
}

void VolumetricLightingPasses::RenderNative()
{
	if (impl)
		impl->RenderNative();
}

void VolumetricLightingPasses::ApplyNative()
{
	if (impl)
		impl->ApplyNative();
}
