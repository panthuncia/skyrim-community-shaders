// Render thread, except the capture of the sky root.
// Engine functions this follows (AE 1.6.1170): BSSkyShaderProperty::GetRenderPasses 107438, RenderBatches 106609 and its group step
// 107642, BSSkyShader::SetupTechnique 107402 and SetupGeometry 107403, the transform 106462.

#include "Features/DrawcallLimitFix/Features/Sky/SkyNative.h"
#include "EnginePorts/ImageSpace/ImageSpaceBlock.h"
#include "Features/DrawcallLimitFix/Features/Effects/EffectConstants.h"
#include "Features/DrawcallLimitFix/Features/MenuViews/MenuScenes.h"
#include "RenderGraph/Native/WorldPass.h"
#include "SceneRenderer/EngineAccess/Family/DrawHelpers.h"
#include "SceneRenderer/EngineAccess/Family/EngineModes.h"
#include "SceneRenderer/EngineAccess/Family/ProgramCache.h"
#include "SceneRenderer/EngineAccess/SkinMesh.h"
#include "SceneRenderer/Gpu/PlacementRows/BillboardRow.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Shading/FrameGlobals.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/GameCamera.h"
#include "Snapshot/PresentationClock.h"
#include "Snapshot/Publication.h"
#include "Snapshot/ShadowCameras.h"
#include "Utils/Zones.h"

#include "EnginePorts/Pipeline/Descriptions.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/CloudShadows.h"
#include "Features/CloudShadows/CloudShadowsPasses.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/Effects11.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Globals.h"
#include "RenderGraph/PublishedResources.h"
#include "State.h"
#include "Utils/Logging.h"

#include <rhi_helpers.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace DCLF::Features::Sky::Native
{
	namespace
	{
		namespace Pipeline = ::RenderGraph::Engine::Pipeline;
		using ::RenderGraph::Engine::Tripwire::Unwrap;

		namespace Address
		{
			// AE, SE ids.
			inline constexpr Engine::Offset kCloudOffsets{ { 415144 }, { 528203 } };    // NiPoint2[]: each cloud layer's texture offset
			inline constexpr Engine::Offset kSkyColours{ { 415145 }, { 528199 } };      // NiColorA[3]: the atmosphere's BlendColor
			inline constexpr Engine::Offset kVParams{ { 390973 }, { 513233 } };         // float: VParams, and PParams.y's scale
			inline constexpr Engine::Offset kDefaultTexture{ { 411499 }, { 525017 } };  // NiSourceTexture*: t0 of SunOcclude and Stars
			inline constexpr Engine::Offset kWhiteTexture{ { 411503 }, { 525021 } };    // NiSourceTexture*: t0 of the others without a base
			inline constexpr Engine::Offset kNullTexture{ { 411502 }, { 525020 } };     // NiSourceTexture*: the null texture clouds compare with
			inline constexpr Engine::Offset kNoiseTexture{ { 411504 }, { 525022 } };    // NiSourceTexture*: t2, the noise gradient
			inline constexpr Engine::Offset kSkyShader{ { 415143 }, { 528198 } };       // BSSkyShader*: the sun query's pass shader
		}

		// FinishAccumulating's alpha reference for the sky batch (AE 106583: 0.5019608).
		constexpr float kFaceAlphaRef = 128.0f / 255.0f;
		// The shadow state's stencil reference at a face's sky batch.
		constexpr std::uint32_t kFaceStencilRef = 255;

		/** @brief PParams.y's other factor. */
		float SkyBrightness()
		{
			const auto* block = Snapshot::CurrentBlock<::RenderGraph::Engine::ImageSpace::Block>();
			return block && block->inputs.read ? block->inputs.base.hdr.skyScale : 0.0f;
		}

		// BSSkyShaderProperty fields.
		constexpr std::size_t kBlendColor = 0x88;     // NiColorA
		constexpr std::size_t kBaseTexture = 0x98;    // NiSourceTexture*
		constexpr std::size_t kBlendTexture = 0xA0;   // NiSourceTexture*
		constexpr std::size_t kBlendValue = 0xB8;     // float fBlendValue
		constexpr std::size_t kCloudLayer = 0xBC;     // std::uint16_t usCloudLayer
		constexpr std::size_t kSkyObjectType = 0xC0;  // std::uint32_t
		// BSGeometry: the world and previous world transforms (NiTransform, 13 floats).
		constexpr std::size_t kWorld = 0x7C;
		constexpr std::size_t kPreviousWorld = 0xB0;

		/** @brief The raw techniques, as Sky.hlsl's defines name them. */
		namespace Technique
		{
			enum : std::uint32_t
			{
				kSunOcclude,
				kSunGlare,
				kMoonAndStarsMask,
				kStars,
				kClouds,
				kCloudsLerp,
				kCloudsFade,
				kTexture,
				kSky
			};
		}

		// The sky batch's pass ids, in its draw order.
		constexpr std::uint32_t kFirstPass = 0x5C00005D;
		constexpr std::uint32_t kSkyPass = 0x5C00005E;
		constexpr std::uint32_t kMoonAndStarsMaskPass = 0x5C00005F;
		constexpr std::uint32_t kStarsPass = 0x5C000060;
		constexpr std::uint32_t kTexturePass = 0x5C000061;
		constexpr std::uint32_t kCloudsPass = 0x5C000062;
		constexpr std::uint32_t kCloudsLerpPass = 0x5C000063;
		constexpr std::uint32_t kCloudsFadePass = 0x5C000064;
		constexpr std::uint32_t kLastPass = kCloudsFadePass;

		/** @brief The switch of BSSkyShader::SetupTechnique. */
		std::uint32_t TechniqueOf(std::uint32_t a_pass)
		{
			switch (a_pass) {
			case kSkyPass:
				return Technique::kSky;
			case kGlarePass:
				return Technique::kSunGlare;
			case kMoonAndStarsMaskPass:
				return Technique::kMoonAndStarsMask;
			case kStarsPass:
				return Technique::kStars;
			case kTexturePass:
				return Technique::kTexture;
			case kCloudsPass:
				return Technique::kClouds;
			case kCloudsLerpPass:
				return Technique::kCloudsLerp;
			case kCloudsFadePass:
				return Technique::kCloudsFade;
			default:
				return Technique::kSunOcclude;
			}
		}

		/** @brief Which of t0-t2 a technique samples. */
		std::array<bool, 3> TexturesOf(std::uint32_t a_technique)
		{
			switch (a_technique) {
			case Technique::kSunGlare:
				return { true, false, true };
			case Technique::kMoonAndStarsMask:
			case Technique::kStars:
			case Technique::kClouds:
			case Technique::kCloudsFade:
			case Technique::kTexture:
				return { true, false, false };
			case Technique::kCloudsLerp:
				return { true, true, false };
			case Technique::kSky:
				return { false, false, true };
			default:
				return { false, false, false };
			}
		}

		/** @brief The render state modes a sky draw depends on, as the engine sets them pass by pass. */
		struct Modes
		{
			std::uint32_t depth = 0, stencil = 0, fill = 0, cull = 0, depthBias = 0, scissor = 0;
			std::uint32_t blend = 0, alphaToCoverage = 0, write = 0, blendExtra = 0;
			bool alphaTest = false;

			/** @brief The modes of the RenderWorld point in scope (WorldPass::Scope). */
			static Modes AtPoint()
			{
				const auto& world = *::RenderGraph::Engine::Native::WorldPass::Current();
				Modes m;
				m.depth = world.depthMode;
				m.cull = Family::Mode::kCullBack;
				m.write = Family::Mode::kWriteOpaque;
				m.alphaTest = world.alphaTest;
				return m;
			}

			void Setup(std::uint32_t a_technique)
			{
				depth = Family::Mode::kDepthTest;
				switch (a_technique) {
				case Technique::kSunOcclude:
					write = Family::Mode::kWriteNothing;
					break;
				case Technique::kSunGlare:
					depth = Family::Mode::kDepthOff;
					blend = Family::Mode::kBlendAdditive;
					write = Family::Mode::kWriteBlended;
					break;
				case Technique::kMoonAndStarsMask:
					alphaTest = true;
					write = Family::Mode::kWriteNothing;
					depth = Family::Mode::kDepthTestWrite;
					depthBias = 3;
					break;
				case Technique::kStars:
					blend = Family::Mode::kBlendAdditive;
					break;
				case Technique::kClouds:
				case Technique::kCloudsLerp:
				case Technique::kCloudsFade:
				case Technique::kTexture:
					blend = Family::Mode::kBlendAlpha;
					depthBias = 2;
					break;
				case Technique::kSky:
					blend = Family::Mode::kBlendAlpha;
					break;
				default:
					break;
				}
			}

			/** @brief BSSkyShader::RestoreTechnique (SE 100637). */
			void Restore()
			{
				blend = Family::Mode::kBlendOff;
				write = Family::Mode::kWriteOpaque;
				depth = Family::Mode::kDepthTestWrite;
				alphaTest = false;
				depthBias = 0;
			}

			/** @brief The shadow state the engine's face render leaves at its sky batch. Its render flags (8) keep the cull mode for every pass. */
			static Modes FaceBatch()
			{
				Modes m;
				m.depth = Family::Mode::kDepthTestWrite;
				m.stencil = 2;
				m.cull = 2;
				m.write = Family::Mode::kWriteOpaque;
				m.alphaTest = true;
				return m;
			}

			/** @brief At a face's cloud group: the batch's last technique restored, then write mode 11. */
			static Modes FaceClouds()
			{
				Modes m = FaceBatch();
				m.Restore();
				m.write = Family::Mode::kWriteBlended;
				return m;
			}
		};

		void Transpose(const std::array<float, 16>& a_in, float* a_out)
		{
			for (int i = 0; i < 4; ++i)
				for (int j = 0; j < 4; ++j)
					a_out[j * 4 + i] = a_in[i * 4 + j];
		}

		/** @brief The engine globals SetupGeometry and SetupTechnique read. The game half takes them. */
		struct SkyGlobals
		{
			float vParams = 0.0f;
			std::array<float, 2 * kCloudLayers> cloudOffsets{};
			std::array<float, 12> skyColours{};                  // the atmosphere's BlendColor
			ID3D11ShaderResourceView* defaultView = nullptr;     // t0 of SunOcclude and Stars without a base texture
			ID3D11ShaderResourceView* whiteView = nullptr;       // t0 of the others without one
			ID3D11ShaderResourceView* noiseView = nullptr;       // t2, the noise gradient
			double gameTime = 0.0;                               // the ticket's snapshot's (FrameSnapshot::gameTime)

			static SkyGlobals Take()
			{
				SkyGlobals out;
				CS_ENGINE_READ_MARK(ShaderManagerState, CapturePoint);
				out.vParams = Engine::Global<float>(Address::kVParams);
				std::memcpy(out.cloudOffsets.data(), reinterpret_cast<const void*>(REL::Offset(Address::kCloudOffsets).address()), sizeof(out.cloudOffsets));
				std::memcpy(out.skyColours.data(), reinterpret_cast<const void*>(REL::Offset(Address::kSkyColours).address()), sizeof(out.skyColours));
				out.defaultView = Family::ViewOf(Engine::Global<const void*>(Address::kDefaultTexture));
				out.whiteView = Family::ViewOf(Engine::Global<const void*>(Address::kWhiteTexture));
				out.noiseView = Family::ViewOf(Engine::Global<const void*>(Address::kNoiseTexture));
				return out;
			}
		};

		/** @brief The globals the frame's ticket took, or null before the first ticket. */
		const SkyGlobals* TicketGlobals();

		Family::RefusalLog& LeftOut()
		{
			static Family::RefusalLog log("[DCLF] sky: a draw is left out until its program is built and its textures have streamed in");
			return log;
		}

		Family::RefusalLog& Refused()
		{
			static Family::RefusalLog log("[DCLF] sky: a sky object is not drawn");
			return log;
		}

		std::uint64_t s_builds = 0;  // render thread: one per batch, sun, glare or face build

		/** @brief What every pass of a build reads alike: the camera and the engine globals. */
		struct Frame
		{
			std::uint64_t build = ++s_builds;  // so a slot entry's owners join a run once
			BatchInputs inputs;
			State* state = nullptr;
			RE::NiPoint3 posAdjust, previousPosAdjust, eye;
			// The ticket took the sky root at snapshotEye, the snapshot camera's position. An anchored frame keeps each object's place relative to
			// that and draws it around its own eye.
			bool anchored = false;
			RE::NiPoint3 snapshotEye;
			std::array<float, 16> viewProj{};
			SkyGlobals sky;
			float skyScale = 0.0f, alphaRef = 0.0f;
			Family::Viewport viewport;
			std::uint32_t reflection = 0;
			std::uint32_t stencilRef = 0;
			RE::NiFrustum frustum;           // for a soft effect's depth range
			const FaceView* face = nullptr;  // for an effect's FrameBuffer rows

			/** @brief What a main view, sun or glare draw reads, at its RenderWorld point (WorldPass). */
			bool Read(const BatchInputs& a_inputs, const SkyGlobals& a_sky, std::string& a_why)
			{
				inputs = a_inputs;
				state = globals::state;
				if (!state) {
					a_why = "no CS state";
					return false;
				}
				// The frame camera, with the render side's last drawn camera as the previous one. The sun's query is unjittered.
				const auto& block = a_inputs.view == View::Sun ? Snapshot::FrameCamera::Post() : Snapshot::FrameCamera::Main();
				const auto eyes = Snapshot::FrameCamera::EyesOf(block);
				posAdjust = eyes.eye;
				previousPosAdjust = eyes.previous;
				viewProj = Snapshot::FrameCamera::RowMajor(&block.data.CameraViewProj);
				if (const auto& snapshot = Snapshot::Current()) {
					// The game's camera itself: the sky objects' records hold world positions the game set from this camera
					// (SetupSunAndSky moves the sky with it), so they are re-anchored from it onto the drawn eye.
					const auto& camera = Snapshot::GameCameraAccess::Main(*snapshot);
					anchored = camera.valid;
					snapshotEye = camera.position;
				}
				eye = posAdjust;
				frustum = Snapshot::FrameCamera::View().frustum;
				sky = a_sky;
				skyScale = sky.vParams * SkyBrightness();
				viewport = Family::LatchViewport(0);
				const auto& world = *::RenderGraph::Engine::Native::WorldPass::Current();
				alphaRef = world.alphaRef;
				stencilRef = 255;
				return true;
			}

			/**
			 * @brief A face drawn without the engine's face render: what the engine's face would hold at its sky batch. The camera data
			 * and posAdjust are the face camera's (SetCameraData), the eye is the accumulator's (the camera position), the alpha
			 * reference is FinishAccumulating's 128/255, and the viewport is the face's.
			 */
			bool ReadFace(const FaceView& a_view, const BatchInputs& a_inputs, const SkyGlobals& a_sky, std::string& a_why)
			{
				inputs = a_inputs;
				state = globals::state;
				if (!state) {
					a_why = "no CS state";
					return false;
				}
				// SetCameraData leaves a face's previous posAdjust zero.
				posAdjust = eye = a_view.eye;
				previousPosAdjust = {};
				if (const auto& snapshot = Snapshot::Current()) {
					// A face can wait for a later frame than the update that placed its eye, while the sky root is always the snapshot's.
					// The dome is only a few hundred units wide, so without the re-anchoring a walking step turns the clouds by degrees.
					const auto& camera = Snapshot::GameCameraAccess::Main(*snapshot);
					anchored = camera.valid;
					snapshotEye = camera.position;
				}
				viewProj = a_view.viewProj;
				frustum = a_view.frustum;
				face = &a_view;
				sky = a_sky;
				skyScale = sky.vParams * SkyBrightness();
				viewport.rect = a_view.rect;
				alphaRef = kFaceAlphaRef;
				stencilRef = kFaceStencilRef;
				reflection = static_cast<std::uint32_t>(State::ExtraShaderDescriptors::IsReflections);
				return true;
			}
		};

		/** @brief What decides a draw's key and programs. The cache saves describing the states and finding the program for every draw. */
		struct ProgramInputs
		{
			const void* blend = nullptr;
			const void* depthStencil = nullptr;
			const void* raster = nullptr;
			const RE::BSShader* shader = nullptr;
			std::uint32_t descriptor = 0;
			std::uint32_t variant = 0;
			std::array<std::uint32_t, 4> colourFormats{};
			std::uint32_t depthFormat = 0;
			std::uint32_t occlusion = 0;
			bool operator==(const ProgramInputs&) const = default;
		};

		struct CachedProgram
		{
			ProgramInputs inputs;
			Family::ProgramKey key;
			std::shared_ptr<const void> program, occlusionProgram;
		};

		Family::ProgramCache<CachedProgram, 256> s_programs;  // render thread

		/** @brief A cloud layer's Cloud Shadows part: its occlusion draw in a face, or its self shadow in the main view. */
		struct CloudPart
		{
			bool occlusion = false;
			std::int32_t layer = -1;
		};

		/** @brief A draw's t0-t2 and s0-s2, kept for the frame, since the faces and the main batch draw the same sky objects. */
		struct Slots
		{
			std::array<ID3D11ShaderResourceView*, 3> views{};
			std::array<bool, 3> used{};
			std::array<std::uint32_t, 3> textures{}, samplers{};
			Family::Owners owners;
			std::uint64_t build = 0;  // the last build whose run holds the owners
		};

		struct SlotCache
		{
			std::uint32_t frame = UINT32_MAX;
			std::vector<Slots> entries;
		};
		SlotCache s_slots;  // render thread

		/** @brief The slots for a_views. Null, with a_why, when one cannot be read; a_streaming then says whether it is still streaming in. */
		Slots* SlotsOf(const std::array<ID3D11ShaderResourceView*, 3>& a_views, const std::array<bool, 3>& a_used, std::string& a_why, bool& a_streaming)
		{
			a_streaming = false;
			if (const auto frame = Family::RenderFrame(); s_slots.frame != frame) {
				s_slots.frame = frame;
				s_slots.entries.clear();
			}
			for (auto& entry : s_slots.entries)
				if (entry.views == a_views && entry.used == a_used)
					return &entry;
			Slots slots{ .views = a_views, .used = a_used };
			for (std::uint32_t t = 0; t < 3; ++t) {
				auto* view = a_views[t];
				Util::Outcome failure;
				if (Family::SlotTexture(view, GpuTextures::ViewKind::Texture2D, GpuTextures::Tag(GpuTextures::Source::FrameSlot, t), slots.textures[t], slots.owners, &failure) !=
					Family::SlotResult::Ok) {
					a_why = std::format("t{}: {}", t, GpuTextures::DescribeFailure(view, t, failure));
					a_streaming = GpuTextures::OnItsWay(failure);
					return nullptr;
				}
				// t0 and t1: WRAP, LINEAR (SetupGeometry); t2: WRAP, POINT (SetupTechnique).
				slots.samplers[t] = !a_used[t] ? Family::SlotSampler(0, 0, slots.owners) : Family::SlotSampler(3, t == 2 ? 0u : 1u, slots.owners);
				if (slots.samplers[t] == GpuTextures::kInvalid) {
					a_why = "a sampler with no graph sampler";
					return nullptr;
				}
			}
			return &s_slots.entries.emplace_back(std::move(slots));
		}

		/** @brief One pass's draw. a_cloudLayers is the last face layer drawn when the pass is in the cloud group, else null. */
		PassResult BuildPass(const Frame& a_frame, const PassObject& a_object, std::uint32_t a_technique, const Modes& a_modes, std::int32_t* a_cloudLayers, Draw& a_draw,
			Family::Owners& a_owners, std::string& a_why)
		{
			if (!a_object.drawable) {
				a_why = "a pass that is not a BSSkyShader draw";
				return PassResult::Failed;
			}
			if (!a_object.triShape) {
				a_why = "a sky pass that is not a TriShape";
				return PassResult::Failed;
			}
			auto* state = a_frame.state;
			const auto& inputs = a_frame.inputs;
			const auto& shader = *a_object.shader;
			const auto type = a_object.type;
			// CS's per-pass sky bits (sun, moon, Secunda, cloud scattering), and Cloud Shadows' layer for a cloud draw.
			state->UpdateSkyShaderPermutation(type, a_object.geometry);
			if (globals::features::effects11.loaded)
				globals::features::effects11.ModifySky(type);
			auto& cloudShadows = globals::features::cloudShadows;
			CloudPart cloud;
			if (a_cloudLayers && cloudShadows.loaded) {
				cloud.layer = cloudShadows.CloudLayerOfDraw(type, a_object.geometry);
				cloud.occlusion = inputs.view == View::Face && cloud.layer >= 0;
			}
			const bool selfShadow = inputs.view == View::Main && cloud.layer >= 0;

			std::uint32_t vertexDescriptor = a_technique;
			std::uint32_t pixelDescriptor = a_technique;
			state->ModifyShaderLookup(shader, vertexDescriptor, pixelDescriptor);
			a_draw.stencilRef = a_frame.stencilRef;
			auto* depthStencil = Pipeline::EngineDepthStencilState(a_modes.depth, a_modes.stencil);
			auto* blend = Pipeline::EngineBlendState(a_modes.blend, a_modes.alphaToCoverage, a_modes.write, a_modes.blendExtra);
			auto* raster = Pipeline::EngineRasterState(a_modes.fill, a_modes.cull, a_modes.depthBias, a_modes.scissor);
			if (!depthStencil) {
				a_why = "a state with no description";
				return PassResult::Failed;
			}
			ProgramInputs programInputs{ .blend = blend, .depthStencil = depthStencil, .raster = raster, .shader = &shader, .descriptor = pixelDescriptor, .variant = inputs.view != View::Main ? kVariantFaces : 0u, .occlusion = cloud.occlusion ? 1u : 0u };
			if (inputs.view == View::Main) {
				std::copy(inputs.colourFormats.begin(), inputs.colourFormats.end(), programInputs.colourFormats.begin());
				programInputs.depthFormat = inputs.depthFormat;
			} else {
				programInputs.colourFormats = { inputs.colourFormats[0], cloud.occlusion ? static_cast<std::uint32_t>(rhi::helpers::ToRHI(DXGI_FORMAT_R8_UNORM)) : 0u, 0u,
					0u };
				programInputs.depthFormat = cloud.occlusion ? 0u : inputs.depthFormat;
			}
			if (const auto* cached = s_programs.Find(SkyDraws::ProgramEpoch(), programInputs)) {
				a_draw.key = cached->key;
				a_draw.program = cached->program;
				a_draw.occlusionProgram = cached->occlusionProgram;
			} else {
				a_draw.key.descriptor = programInputs.descriptor;
				a_draw.key.defineStage = Family::DefineStage::Pixel;
				a_draw.key.variant = programInputs.variant;
				// Cloud Shadows' occlusion draws have no depth target.
				if (!Family::DescribeStates(a_draw.key, blend, cloud.occlusion ? nullptr : depthStencil, raster)) {
					a_why = "a state with no description";
					return PassResult::Failed;
				}
				if (cloud.occlusion)
					Family::SetAlphaOver(a_draw.key, D3D11_BLEND_SRC_ALPHA);
				a_draw.key.colourFormats = programInputs.colourFormats;
				a_draw.key.depthFormat = programInputs.depthFormat;
				bool building = false;
				a_draw.program = SkyDraws::Program(a_draw.key, &building);
				if (!a_draw.program) {
					a_why = building ? Family::kProgramBuilding : "its program cannot be built";
					return building ? PassResult::LeftOut : PassResult::Failed;
				}
				if (cloud.occlusion) {
					auto occlusionKey = a_draw.key;
					occlusionKey.maskedTargets = 1;
					a_draw.occlusionProgram = SkyDraws::Program(occlusionKey, &building);
					if (!a_draw.occlusionProgram) {
						a_why = building ? Family::kProgramBuilding : "its occlusion program cannot be built";
						return building ? PassResult::LeftOut : PassResult::Failed;
					}
				}
				s_programs.Add({ programInputs, a_draw.key, a_draw.program, a_draw.occlusionProgram });
			}
			if (cloud.occlusion) {
				// Each face layer once, in engine order, so a later layer holds every earlier layer's occlusion.
				if (cloud.layer < 0 || cloud.layer >= static_cast<std::int32_t>(kCloudLayers) || cloud.layer <= *a_cloudLayers) {
					a_why = "a cloud layer out of order";
					return PassResult::Failed;
				}
				a_draw.occlusion = true;
				a_draw.layer = cloud.layer;
				*a_cloudLayers = cloud.layer;
			}

			// Geometry: the TriShape's buffers and its whole index range, as the dispatcher draws it.
			Family::Geometry latched;
			std::string detail;
			if (const auto result = Family::LatchGeometry(a_object.shape, 0, a_object.triangles, Family::VertexDescOf(shader, a_technique), D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
					latched, a_owners, &detail);
				result != Family::GeometryResult::Ok) {
				a_why = std::format("geometry: {} {}", Family::ReasonOf(result), detail);
				return PassResult::Failed;
			}

			auto& c = a_draw.constants;
			auto world = a_object.world;
			auto previousWorld = a_object.previousWorld;
			if (a_frame.anchored) {
				// The previous eye is the last render's, so the sky's motion is the camera's turn alone.
				const RE::NiPoint3 rel{ world[9] - a_frame.snapshotEye.x, world[10] - a_frame.snapshotEye.y, world[11] - a_frame.snapshotEye.z };
				world[9] = a_frame.posAdjust.x + rel.x;
				world[10] = a_frame.posAdjust.y + rel.y;
				world[11] = a_frame.posAdjust.z + rel.z;
				previousWorld[9] = a_frame.previousPosAdjust.x + rel.x;
				previousWorld[10] = a_frame.previousPosAdjust.y + rel.y;
				previousWorld[11] = a_frame.previousPosAdjust.z + rel.z;
			}
			const auto m = Family::MatrixOf(world.data(), &a_frame.posAdjust.x);
			Family::MultiplyTranspose(m.data(), a_frame.viewProj.data(), c.worldViewProj);
			Transpose(m, c.world);
			Transpose(Family::MatrixOf(previousWorld.data(), &a_frame.previousPosAdjust.x), c.previousWorld);
			c.eyePosition[0] = a_frame.eye.x - a_frame.posAdjust.x;
			c.eyePosition[1] = a_frame.eye.y - a_frame.posAdjust.y;
			c.eyePosition[2] = a_frame.eye.z - a_frame.posAdjust.z;
			c.vParams = a_frame.sky.vParams;
			switch (type) {
			case 2:
				std::memcpy(c.blendColor, a_frame.sky.skyColours.data(), sizeof(c.blendColor));
				break;
			case 0:
			case 1:
			case 3:
			case 5:
			case 6:
			case 7:
				// The first colour only: SetupGeometry leaves the other two zero.
				std::ranges::copy(a_object.blendColor, c.blendColor);
				break;
			default:
				c.blendColor[3] = 1.0f;
				break;
			}
			if (type == 3) {
				if (a_object.cloudLayer >= kCloudLayers) {
					a_why = std::format("a cloud layer {} past the engine's {}", a_object.cloudLayer, kCloudLayers);
					return PassResult::Failed;
				}
				c.pParams[0] = a_technique == Technique::kCloudsFade && !a_object.fadeSecond ? 1.0f - a_object.blendValue : a_object.blendValue;
				std::memcpy(c.texCoordOff, a_frame.sky.cloudOffsets.data() + 2u * a_object.cloudLayer, sizeof(c.texCoordOff));
			}
			// The MoonAndStarsMask and SunOcclude pixel shaders declare no PParams, and Sky.hlsl does not read it there.
			c.pParams[1] = type == 6 || type == 1 || a_technique == Technique::kMoonAndStarsMask || a_technique == Technique::kSunOcclude ? 0.0f : a_frame.skyScale;
			c.vertexRef = latched.vertexRef;
			c.indexRef = latched.indexRef;
			c.vertexLayout[0] = static_cast<std::uint32_t>(latched.layout);
			c.vertexLayout[1] = static_cast<std::uint32_t>(latched.layout >> 32);
			c.vertexStride = latched.stride;
			c.firstIndex = latched.firstIndex;
			a_draw.indexCount = latched.indexCount;

			const auto& sky = a_frame.sky;
			const auto baseOr = [&](ID3D11ShaderResourceView* a_fallback) { return a_object.hasBase ? a_object.baseView.get() : a_fallback; };
			std::array<ID3D11ShaderResourceView*, 3> textures{};
			switch (a_technique) {
			case Technique::kSunOcclude:
			case Technique::kStars:
				textures[0] = baseOr(sky.defaultView);
				break;
			case Technique::kCloudsFade:
				if (a_object.fadeSecond)
					textures[0] = a_object.hasBlend ? a_object.blendView.get() : sky.whiteView;
				else
					textures[0] = baseOr(sky.whiteView);
				break;
			default:
				textures[0] = baseOr(sky.whiteView);
				if (a_technique == Technique::kCloudsLerp)
					textures[1] = a_object.hasBlend ? a_object.blendView.get() : baseOr(nullptr);
				break;
			}
			textures[2] = sky.noiseView;
			const auto used = TexturesOf(a_technique);
			std::array<ID3D11ShaderResourceView*, 3> views{};
			for (std::uint32_t t = 0; t < 3; ++t)
				views[t] = used[t] ? textures[t] : nullptr;
			bool streaming = false;
			auto* slots = SlotsOf(views, used, a_why, streaming);
			if (!slots)
				return streaming ? PassResult::LeftOut : PassResult::Failed;
			std::copy(slots->textures.begin(), slots->textures.end(), c.textures);
			std::copy(slots->samplers.begin(), slots->samplers.end(), c.samplers);
			if (std::exchange(slots->build, a_frame.build) != a_frame.build)
				a_owners.insert(a_owners.end(), slots->owners.begin(), slots->owners.end());
			// t26: a main pass cloud layer reads its own layer's occlusion, anything else the occlusion cubemap.
			c.textures[3] = kSelfShadowFromOcclusion;
			if (selfShadow) {
				const auto layer = cloud.layer;
				const auto id = CloudShadowsPasses::PublishedLayerId(layer);
				if (id.empty()) {
					a_why = "a cloud layer with no occlusion texture";
					return PassResult::Failed;
				}
				if (SkyDraws::ReadPublished(View::Main, id, c.textures[3]) != Family::InputResult::Graph) {
					a_why = std::format("a cloud layer whose occlusion '{}' its client cannot read", id);
					return PassResult::Failed;
				}
			}
			c.alphaTestRef = a_modes.alphaTest ? a_frame.alphaRef : 0.0f;
			c.extraShaderDescriptor = state->permutationData.ExtraShaderDescriptor | a_frame.reflection;
			c.physSky = inputs.physSky;
			a_draw.viewport = a_frame.viewport;
			return PassResult::Drawn;
		}

		/**
		 * @brief Drops the last draw when it was not built, and reports why. a_leftOut gets the reason only when a later frame can draw it, once
		 * its program or texture is ready.
		 */
		void Take(PassResult a_result, std::vector<Draw>& a_draws, View a_view, std::uint32_t a_technique, std::string&& a_why, std::string& a_leftOut)
		{
			if (a_result == PassResult::Drawn)
				return;
			a_draws.pop_back();
			const auto what = std::format("a {} draw of technique {}", a_view == View::Main ? "main" : "face", a_technique);
			if (a_result == PassResult::Failed) {
				Refused().Report(what, a_why);
				return;
			}
			LeftOut().Report(PassResult::LeftOut, what, a_why);
			a_leftOut = std::move(a_why);
		}
	}

	PassObject TakePass(const RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_property, const RE::BSShader* a_shader)
	{
		PassObject out;
		if (!a_geometry || !a_property || !a_shader || a_shader->shaderType.get() != RE::BSShader::Type::Sky)
			return out;
		out.drawable = true;
		out.shader = a_shader;
		out.geometry = a_geometry;
		out.type = Engine::At<std::uint32_t>(a_property, kSkyObjectType);
		std::memcpy(out.blendColor.data(), static_cast<const std::byte*>(static_cast<const void*>(a_property)) + kBlendColor, sizeof(out.blendColor));
		out.blendValue = Engine::At<float>(a_property, kBlendValue);
		out.cloudLayer = Engine::At<std::uint16_t>(a_property, kCloudLayer);
		out.twoSided = (Engine::At<std::uint64_t>(a_property, 0x38) & 0x1000000000ull) != 0;
		const auto* alpha = Engine::At<const std::byte*>(a_geometry, 0x120);
		out.alphaTest = alpha && ((Engine::At<std::uint16_t>(alpha, 0x30) >> 9) & 1u);
		const void* base = Engine::At<const void*>(a_property, kBaseTexture);
		const void* blend = Engine::At<const void*>(a_property, kBlendTexture);
		// A layer only the new weather has holds the null texture as its base and fades in with its second one. The property's own flag for
		// that (+0xBE) is set by GetRenderPasses, which does not run here.
		out.fadeSecond = base == Engine::Global<const void*>(Address::kNullTexture);
		out.hasBase = base != nullptr;
		out.hasBlend = blend != nullptr;
		out.baseView.copy_from(Family::ViewOf(base));
		out.blendView.copy_from(Family::ViewOf(blend));
		std::memcpy(out.world.data(), static_cast<const std::byte*>(static_cast<const void*>(a_geometry)) + kWorld, sizeof(out.world));
		std::memcpy(out.previousWorld.data(), static_cast<const std::byte*>(static_cast<const void*>(a_geometry)) + kPreviousWorld, sizeof(out.previousWorld));
		out.triShape = a_geometry->GetType().get() == RE::BSGeometry::Type::kTriShape;
		if (out.triShape) {
			out.shape = reinterpret_cast<const Family::TriShape*>(a_geometry->GetGeometryRuntimeData().rendererData);
			out.triangles = static_cast<const RE::BSTriShape*>(a_geometry)->GetTrishapeRuntimeData().triangleCount;
		}
		return out;
	}

	namespace
	{
		/** @brief The sun query geometry's pass: its shader property (+0x128) with the sky shader. Reads the engine. */
		PassObject TakeSunPass(const RE::BSGeometry* a_geometry)
		{
			return TakePass(a_geometry, a_geometry ? Engine::At<const RE::BSShaderProperty*>(a_geometry, 0x128) : nullptr, Engine::Global<const RE::BSShader*>(Address::kSkyShader));
		}

		/** @brief The modes at the cloud group. FinishAccumulating sets write mode 11 after the batch, which ended with its last technique restored. */
		Modes CloudModes(Modes a_atBatch, bool a_batchDrew)
		{
			if (a_batchDrew) {
				a_atBatch.Restore();
				a_atBatch.alphaToCoverage = 0;
			}
			a_atBatch.write = Family::Mode::kWriteBlended;
			return a_atBatch;
		}
	}

	PassResult BuildSun(const PassObject& a_object, const BatchInputs& a_inputs, Draw& a_draw, Family::Owners& a_owners, std::string& a_why)
	{
		DCLF_ZONE("CS.DCLF.Sky.Native.BuildSun");
		const SkyGlobals* sky = TicketGlobals();
		if (!sky) {
			a_why = "the frame's ticket holds no sky";
			return PassResult::Failed;
		}
		Frame frame;
		if (!frame.Read(a_inputs, *sky, a_why))
			return PassResult::Failed;
		// SetupGeometry reads the eye from the current accumulator, the world camera's. The rest of the draw is unjittered.
		const auto& camera = Snapshot::FrameCamera::Main().data;
		frame.eye = { camera.CameraPosAdjust.x, camera.CameraPosAdjust.y, camera.CameraPosAdjust.z };
		// RenderPassImmediately(pass, 2, no alpha test): SetupTechnique has no case for pass id 2, so it stays at raw technique 0.
		Modes modes = Modes::AtPoint();
		modes.alphaTest = false;
		modes.Setup(Technique::kSunOcclude);
		// SetupGeometry: the sun blends additively.
		modes.blend = Family::Mode::kBlendAdditive;
		return BuildPass(frame, a_object, Technique::kSunOcclude, modes, nullptr, a_draw, a_owners, a_why);
	}

	namespace
	{
		/** @brief A sky pass the engine's cull would register. */
		struct FacePass
		{
			const PassObject* object = nullptr;
			std::uint32_t passId = 0;
			std::uint32_t sub = 0;                      // the batch sub-group (FindTechniqueGroup), or the cloud list
			std::int32_t billboard = -1;                // index in RootObjects::billboards, or -1
			const RE::NiTransform* relative = nullptr;  // to that billboard
		};

		/** @brief GetRenderPasses' pass id for a sky object type (AE 107438). */
		std::uint32_t PassIdOf(const RE::BSShaderProperty* a_property, std::uint32_t a_type)
		{
			switch (a_type) {
			case 1:
				return kGlarePass;
			case 3:
				if (Engine::At<float>(a_property, kBlendValue) <= 0.0f)
					return kCloudsPass;
				// CloudsFade when the base or the blend texture is the null texture, else CloudsLerp.
				return Engine::At<const void*>(a_property, kBaseTexture) == Engine::Global<const void*>(Address::kNullTexture) ||
				               Engine::At<const void*>(a_property, kBlendTexture) == Engine::Global<const void*>(Address::kNullTexture) ?
				           kCloudsFadePass :
				           kCloudsLerpPass;
			case 5:
				return kStarsPass;
			case 7:
				return kMoonAndStarsMaskPass;
			case 2:
			case 4:
				return kSkyPass;
			default:
				return kTexturePass;
			}
		}

		bool IsCloudPass(std::uint32_t a_passId)
		{
			const auto technique = TechniqueOf(a_passId);
			return technique >= Technique::kClouds && technique <= Technique::kCloudsFade;
		}

		/** @brief FindTechniqueGroup's sub-group (SE 100866): 4 for property flag bit 54, else two-sided (bit 36) and alpha test. */
		std::uint32_t SubGroupOf(const RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_property)
		{
			const auto flags = Engine::At<std::uint64_t>(a_property, 0x38);
			if (flags & (1ull << 54))
				return 4;
			const auto* alpha = Engine::At<const std::byte*>(a_geometry, 0x120);
			const std::uint32_t alphaTest = alpha ? (Engine::At<std::uint16_t>(alpha, 0x30) >> 9) & 1u : 0u;
			return static_cast<std::uint32_t>((flags >> 35) & 2u) | alphaTest;
		}

		/**
		 * @brief An NiBillboardNode above sky objects: its world before the turn (AE 71061) and its face mode. The engine turns it in the cull
		 * (NiBillboardNode::OnVisible), which does not run, so the draws turn its leaves to their view's camera.
		 */
		struct Billboard
		{
			RE::NiTransform base;
			std::uint32_t mode = 0;
		};

		using PlacementRows::Viewer;

		RE::NiTransform TurnedWorld(const Billboard& a_node, const RE::NiTransform& a_relative, const Viewer& a_camera)
		{
			RE::NiTransform node = a_node.base;
			node.rotate = PlacementRows::TurnedRotation(a_node.base.rotate, a_node.base.translate, a_node.mode, a_camera);
			return node * a_relative;
		}

		/** @brief a_object turned to a_camera when it hangs below a billboard. The turn counts as no motion. a_out holds the copy. */
		const PassObject& Turned(const PassObject& a_object, const Billboard* a_billboard, const RE::NiTransform& a_relative, const Viewer& a_camera, PassObject& a_out)
		{
			if (!a_billboard)
				return a_object;
			a_out = a_object;
			const auto world = TurnedWorld(*a_billboard, a_relative, a_camera);
			static_assert(sizeof(RE::NiTransform) == sizeof(a_out.world));
			std::memcpy(a_out.world.data(), &world, sizeof(world));
			a_out.previousWorld = a_out.world;
			return a_out;
		}

		namespace Scenes = ::DCLF::Features::MenuViews::Scenes;

		/**
		 * @brief What the draw of a sky-object effect (a BSEffectShaderProperty with flag bit 45) reads. Not drawable, with why, when the draw
		 * cannot be computed. Nothing, with why, when the engine has nothing to draw it with either.
		 */
		struct SkyEffect
		{
			bool drawable = false, nothing = false;
			bool waits = false;  // for its skin's index list: a later frame draws it
			std::string why;
			Scenes::Native::EffectFacts facts;
			// Held, since the draw is built after the capture.
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::BSShaderProperty> property;
			Scenes::Native::ShapeFacts shape;  // holds the buffers, which the engine may replace after the capture
			std::vector<float> bones;          // a skinned effect's palettes (BoneRows)
			float radius = 0.0f;
			bool twoSided = false, depthTest = false, depthWrite = false;
			bool blending = false, alphaTest = false;
			std::uint32_t blendMode = 0;  // the alpha property's pair (AlphaBlendModeOf), 0 for a pair the setup leaves as it finds it
			bool sourceAlpha = false;     // Linear Lighting decodes its source alpha (LinearLighting::DecodesSourceAlpha)
			bool aurora = false;          // under the sky's aurora root (IsAurora)
		};

		/**
		 * @brief Takes a_out's buffers and palettes. The vanilla aurora is skinned: its buffers are its skin partitions' and it has no renderer
		 * data. False, with why, when the effect cannot be drawn. The engine draws no pixels for a shape without buffers (SkyEffect::nothing).
		 */
		bool TakeShape(const RE::BSGeometry& a_geometry, SkyEffect& a_out)
		{
			a_out.shape = Scenes::Native::ShapeFactsOf(a_geometry);
			const auto& runtime = a_geometry.GetGeometryRuntimeData();
			const auto* skin = runtime.skinInstance.get();
			if (!a_out.shape.vertexBuffer || !a_out.shape.indexBuffer) {
				if (a_out.shape.skinMesh) {
					const auto mesh = SkinMesh::Capture(a_geometry, *skin->skinPartition);
					if (const char* refusal = mesh->Refusal()) {
						a_out.why = std::format("its skin's mesh: {}", refusal);
						return false;
					}
					if (mesh->VertexBuffer() && mesh->EndsOf(SkinMesh::ShownOf(*skin)).back()) {
						a_out.why = "its skin's index list is not made yet";
						a_out.waits = true;
						return false;
					}
				}
				a_out.nothing = true;
				a_out.why = a_out.shape.skinMesh      ? (a_out.shape.vertexBuffer ? "its skin shows no partition" : "its skin partitions have no vertex buffer") :
				            !runtime.rendererData     ? (skin ? "no renderer data, and its skin has no partitions" : "no renderer data and no skin") :
				            !a_out.shape.vertexBuffer ? (a_out.shape.indexBuffer ? "no vertex buffer" : "no vertex buffer and no index buffer") :
				                                        "no index buffer";
				return false;
			}
			if (a_out.facts.vertex & Effects::EffectFlag::Skinned) {
				a_out.bones = Scenes::Native::BoneRows(a_geometry);
				if (a_out.bones.empty()) {
					a_out.why = std::format("its skin's palettes could not be computed ({} matrices)", skin ? skin->numMatrices : 0u);
					return false;
				}
			}
			return true;
		}

		/** @brief Reads the engine. */
		std::shared_ptr<const SkyEffect> TakeEffect(RE::BSGeometry& a_geometry, RE::BSShaderProperty& a_property)
		{
			using Flag = RE::BSShaderProperty::EShaderPropertyFlag;
			auto out = std::make_shared<SkyEffect>();
			if (!netimmerse_cast<RE::BSEffectShaderProperty*>(&a_property)) {
				out->why = "a shader other than the sky's or the Effect shader";
				return out;
			}
			if (a_geometry.GetType().get() != RE::BSGeometry::Type::kTriShape) {
				out->why = "not a BSTriShape";
				return out;
			}
			if (!Scenes::Native::EffectFactsOf(a_geometry, true, out->facts, out->why))
				return out;
			if (!TakeShape(a_geometry, *out))
				return out;
			out->drawable = true;
			out->geometry.reset(&a_geometry);
			out->property.reset(&a_property);
			out->radius = a_geometry.worldBound.radius;
			out->twoSided = a_property.flags.any(Flag::kTwoSided);
			out->depthTest = a_property.flags.any(Flag::kZBufferTest);
			out->depthWrite = a_property.flags.any(Flag::kZBufferWrite);
			if (const auto* alpha = a_geometry.GetGeometryRuntimeData().alphaProperty.get()) {
				out->blending = alpha->GetAlphaBlending();
				out->alphaTest = alpha->GetAlphaTesting();
				out->blendMode = AlphaBlendModeOf(alpha->alphaFlags);
				out->sourceAlpha = ::LinearLighting::DecodesSourceAlpha(a_property.flags.underlying(), alpha->alphaFlags);
			}
			// Procedural Aurora hides the weather's aurora model and Effects11 grades it through this bit.
			if (const auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky); sky && sky->auroraRoot)
				for (const RE::NiAVObject* node = &a_geometry; node && !out->aurora; node = node->parent)  // lifetime-ok: the main thread, on an object of the sky
					out->aurora = node == sky->auroraRoot.get();
			return out;
		}

		/** @brief One object under the sky root, in the cull's pre-order. Hidden objects are left out with their subtrees. */
		struct RootObject
		{
			enum class Kind : std::uint8_t
			{
				Node,    // its children follow, up to end
				Pass,    // a sky object with a pass
				Effect,  // a geometry with another shader (a sky-object effect)
				None     // a geometry with no property or no pass
			};
			Kind kind = Kind::None;
			bool always = false;    // kAlwaysDraw: skips its own bound test
			std::uint32_t end = 0;  // the index past its subtree
			RE::NiBound bound;
			// Held, since the draw is built after the capture.
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::BSShaderProperty> property;
			PassObject pass;
			std::uint32_t passId = 0;
			std::uint32_t sub = 0;
			std::string name;  // Effect: for the refusal
			std::shared_ptr<const SkyEffect> effect;
			// The nearest billboard above it (an index in RootObjects::billboards, or -1), and its transform relative to that.
			std::int32_t billboard = -1;
			RE::NiTransform relative;
		};

		/** @brief The sky as taken once per game update (TicketPart::SkyRoot). */
		struct RootObjects
		{
			bool shown = false;  // the sky has a root, objects' first entry, and it is not hidden
			std::vector<RootObject> objects;
			std::vector<Billboard> billboards;
			SkyGlobals globals;
			const RE::BSShader* effectShader = nullptr;  // the engine's BSEffectShader
			PassObject sun;                              // the query geometry; not drawable without one
			std::int32_t sunBillboard = -1;
			RE::NiTransform sunRelative;

			const Billboard* BillboardAt(std::int32_t a_index) const
			{
				return a_index >= 0 && a_index < static_cast<std::int32_t>(billboards.size()) ? &billboards[a_index] : nullptr;
			}
		};

		/** @brief The nearest billboard node above a_object, or null, and a_object's transform relative to it. Reads the engine. */
		const RE::NiNode* BillboardAbove(const RE::NiAVObject* a_object, RE::NiTransform& a_relative)
		{
			if (!a_object)
				return nullptr;
			a_relative = a_object->local;
			for (const RE::NiNode* node = a_object->parent; node; node = node->parent) {  // lifetime-ok: the main thread, on the sun's query geometry
				if (netimmerse_cast<RE::NiBillboardNode*>(const_cast<RE::NiNode*>(node)))
					return node;
				a_relative = node->local * a_relative;
			}
			return nullptr;
		}

		/** @brief The base is the parent's world times the node's local (AE 71061). Reads the engine. */
		Billboard TakeBillboard(const RE::NiNode& a_node)
		{
			return { a_node.parent ? a_node.parent->world * a_node.local : a_node.local, PlacementRows::BillboardFaceMode(&a_node) };
		}

		const RootObjects* TicketRoot()
		{
			return static_cast<const RootObjects*>(TicketPartOf(TicketPart::SkyRoot));
		}

		/**
		 * @brief The ticket's globals with the cloud offsets at the render's game time, so the clouds scroll in every render between the tickets'
		 * offsets. Render owner; made once a render.
		 */
		const SkyGlobals* TicketGlobals()
		{
			const auto* root = TicketRoot();
			if (!root)
				return nullptr;
			struct Presenting
			{
				std::array<Snapshot::Presented<float, Snapshot::WrappedTraits>, 2 * kCloudLayers> offsets;
				SkyGlobals globals;
				const RootObjects* root = nullptr;
				std::uint64_t snapshot = 0;
				double gameTime = -1.0;
			};
			static Presenting presenting;
			const auto& frame = Snapshot::PresentationClock::Current();
			if (presenting.root != root || presenting.snapshot != frame.snapshot || presenting.gameTime != frame.gameTime) {
				presenting.root = root;
				presenting.snapshot = frame.snapshot;
				presenting.gameTime = frame.gameTime;
				presenting.globals = root->globals;
				for (std::size_t i = 0; i < presenting.offsets.size(); ++i)
					presenting.globals.cloudOffsets[i] = Snapshot::PresentationClock::AtGameTime(presenting.offsets[i], root->globals.gameTime, root->globals.cloudOffsets[i]);
			}
			return &presenting.globals;
		}

		/** @brief Appends a_object's subtree in pre-order. a_billboard and a_relative are as in RootObject. */
		void Flatten(RE::NiAVObject* a_object, RootObjects& a_out, std::int32_t a_billboard, const RE::NiTransform& a_relative)
		{
			if (!a_object)
				return;
			const auto flags = a_object->GetFlags();
			if (flags.all(RE::NiAVObject::Flag::kHidden))
				return;
			auto& objects = a_out.objects;
			const auto index = objects.size();
			{
				auto& entry = objects.emplace_back();
				entry.always = flags.all(RE::NiAVObject::Flag::kAlwaysDraw);
				entry.bound = a_object->worldBound;
			}
			if (auto* node = a_object->AsNode()) {
				objects[index].kind = RootObject::Kind::Node;
				std::int32_t billboard = a_billboard;
				RE::NiTransform relative = a_relative;
				if (netimmerse_cast<RE::NiBillboardNode*>(node)) {
					billboard = static_cast<std::int32_t>(a_out.billboards.size());
					a_out.billboards.push_back(TakeBillboard(*node));
					relative = RE::NiTransform();
				}
				for (auto& child : node->GetChildren())
					if (child)
						Flatten(child.get(), a_out, billboard, billboard >= 0 ? relative * child->local : relative);
				objects[index].end = static_cast<std::uint32_t>(objects.size());
				return;
			}
			auto& entry = objects[index];
			entry.billboard = a_billboard;
			entry.relative = a_relative;
			entry.end = static_cast<std::uint32_t>(index + 1);
			auto* geometry = a_object->AsGeometry();
			auto* property = geometry ? geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
			if (!property)
				return;
			// Physical Sky's storm replacement keeps the geometry it replaces out of the engine's culls (its AppendVirtual and
			// GetRenderPasses hooks), so none of its passes register.
			if (globals::features::physicalSky.IsReplacedSkyGeometry(geometry))
				return;
			if (!netimmerse_cast<RE::BSSkyShaderProperty*>(property)) {
				entry.kind = RootObject::Kind::Effect;
				entry.name = geometry->name.c_str();
				entry.effect = TakeEffect(*geometry, *property);
				return;
			}
			const auto passId = PassIdOf(property, Engine::At<std::uint32_t>(property, kSkyObjectType));
			if (!passId)
				return;
			entry.kind = RootObject::Kind::Pass;
			entry.geometry.reset(geometry);
			entry.property.reset(property);
			entry.pass = TakePass(geometry, property, Engine::Global<const RE::BSShader*>(Address::kSkyShader));
			entry.passId = passId;
			entry.sub = IsCloudPass(passId) ? 0u : SubGroupOf(geometry, property);
		}

		std::shared_ptr<const void> CaptureRootObjects()
		{
			auto out = std::make_shared<RootObjects>();
			out->globals = SkyGlobals::Take();
			out->effectShader = Engine::Global<const RE::BSShader*>(Effects::Address::kEffectShader);
			if (const auto& building = Snapshot::Building())
				out->globals.gameTime = building->gameTime;
			out->sun = TakeSunPass(SunQueryGeometryNow());
			if (const auto* node = BillboardAbove(SunQueryGeometryNow(), out->sunRelative)) {
				out->sunBillboard = static_cast<std::int32_t>(out->billboards.size());
				out->billboards.push_back(TakeBillboard(*node));
			}
			auto* sky = CS_ENGINE_READ(Sky, CapturePoint, globals::game::sky);
			if (!sky || !sky->root)
				return out;
			CS_ENGINE_READ_MARK(Scene, CapturePoint);
			Flatten(sky->root.get(), *out, -1, RE::NiTransform());
			out->shown = !out->objects.empty();
			// The sun glare's node is not under the sky root (Main::RenderFirstPersonView culls it on its own), so its subtree follows the root's.
			if (auto* sun = sky->sun; sun && sun->sunGlareNode)
				Flatten(sun->sunGlareNode.get(), *out, -1, RE::NiTransform());
			return out;
		}

		/** @brief What the cull of the sky root registers, in registration order. */
		struct FaceCull
		{
			const ShadowCameras::Planes* planes = nullptr;
			const std::vector<RootObject>* objects = nullptr;
			std::vector<FacePass> passes;
			std::vector<const RootObject*> effects;
			// The main camera's cull registers every sky object that is not hidden, whatever its bound.
			bool noBounds = false;

			/** @brief An always-drawn object skips only its own bound test. */
			void Visit(std::uint32_t a_index, bool a_always)
			{
				if (a_index >= objects->size())
					return;
				const auto& object = (*objects)[a_index];
				const bool always = a_always || object.always;
				if (!always && !noBounds && Family::Outside(object.bound, *planes))
					return;
				switch (object.kind) {
				case RootObject::Kind::Node:
					for (auto child = a_index + 1; child < object.end; child = (*objects)[child].end)
						Visit(child, false);
					break;
				case RootObject::Kind::Effect:
					effects.push_back(&object);
					break;
				case RootObject::Kind::Pass:
					passes.push_back({ &object.pass, object.passId, object.sub, object.billboard, &object.relative });
					break;
				case RootObject::Kind::None:
					break;
				}
			}
		};

		/** @brief The draw order: the batch by technique, sub-group and newest first, then the clouds as registered. */
		void Order(const std::vector<FacePass>& a_registered, std::vector<FacePass>& a_batch, std::vector<FacePass>& a_clouds)
		{
			a_batch.clear();
			a_clouds.clear();
			for (const auto& pass : a_registered)
				if (IsCloudPass(pass.passId))
					a_clouds.push_back(pass);
			for (std::uint32_t passId = kFirstPass; passId <= kLastPass; ++passId) {
				if (IsCloudPass(passId))
					continue;
				for (std::uint32_t sub = 0; sub < 5; ++sub)
					for (auto it = a_registered.rbegin(); it != a_registered.rend(); ++it)
						if (it->passId == passId && it->sub == sub)
							a_batch.push_back(*it);
			}
		}

		const PassObject& ObjectOf(const FacePass& a_pass, const Viewer& a_camera, PassObject& a_turned)
		{
			const auto* root = TicketRoot();
			const auto* billboard = root && a_pass.relative ? root->BillboardAt(a_pass.billboard) : nullptr;
			return Turned(*a_pass.object, billboard, billboard ? *a_pass.relative : RE::NiTransform(), a_camera, a_turned);
		}

		/**
		 * @brief The passes the engine's cull would register, in its draw order: the sky batch, then geometry group 13, which holds the effects
		 * (hint 0x12, newest first) and the cloud layers (hint 0x11, in registration order). Empty while the sky has no root or hides it, as in
		 * an interior. False, with a_why, without the ticket's part.
		 */
		bool RootPasses(const RE::NiFrustum& a_frustum, const RE::NiTransform& a_world, bool a_face, std::vector<FacePass>& a_batch,
			std::vector<const RootObject*>& a_effects, std::vector<FacePass>& a_clouds, std::string& a_why)
		{
			DCLF_ZONE("CS.DCLF.Sky.Native.RootPasses");
			const auto* root = TicketRoot();
			if (!root) {
				a_why = "the frame's ticket holds no sky root";
				return false;
			}
			a_batch.clear();
			a_effects.clear();
			a_clouds.clear();
			if (!root->shown)
				return true;
			ShadowCameras::Planes planes;
			ShadowCameras::FrustumPlanes(a_frustum, a_world, planes);
			// Kept between calls. Render thread.
			static FaceCull cull;
			cull.planes = &planes;
			cull.objects = &root->objects;
			cull.passes.clear();
			cull.effects.clear();
			cull.noBounds = !a_face;
			// TESWaterReflections::Update holds the sky root always drawn while it renders the faces (AE 32160).
			cull.Visit(0, a_face);
			a_effects.assign(cull.effects.rbegin(), cull.effects.rend());
			Order(cull.passes, a_batch, a_clouds);
			return true;
		}
	}

	namespace
	{
		static_assert(sizeof(Scenes::EffectSceneConstants) == kEffectFrameAt, "a sky effect's FrameBuffer rows follow its constants");
		static_assert(kEffectFrameAt + Scenes::kFrameBytes == kEffectBonesAt, "a skinned sky effect's bones follow its FrameBuffer rows");

		/** @brief Appends a skinned effect's palettes, placed as BuildEffect places a rigid effect. */
		void AppendBones(const Frame& a_frame, std::span<const float> a_bones, std::vector<std::byte>& a_bytes)
		{
			std::vector<float> rows(a_bones.begin(), a_bones.end());
			if (a_frame.anchored) {
				const auto current = a_frame.posAdjust - a_frame.snapshotEye;
				const auto previous = a_frame.previousPosAdjust - a_frame.snapshotEye;
				// A row pair holds the previous palette's row, then the current one's. The translation is a row's last value.
				for (std::size_t pair = 0; pair * 8 < rows.size(); ++pair) {
					float* const row = &rows[pair * 8];
					std::copy_n(row + 4, 4, row);
					row[3] += previous[static_cast<std::uint32_t>(pair % 3)];
					row[7] += current[static_cast<std::uint32_t>(pair % 3)];
				}
			}
			const auto bytes = std::as_bytes(std::span(rows));
			a_bytes.insert(a_bytes.end(), bytes.begin(), bytes.end());
		}

		Util::ReasonLog& NothingToDraw()
		{
			static Util::ReasonLog log("[DCLF] sky: a sky-object effect has nothing to draw, as in the engine", spdlog::level::info);
			return log;
		}

		Family::RefusalLog& EffectRefusals()
		{
			static Family::RefusalLog log("[DCLF] sky: a sky-object effect is not drawn");
			return log;
		}

		/** @brief A sky-object effect's draw, as BSEffectShader's Setup functions and RenderPassImmediately make it. a_modes is the pass's state. */
		PassResult BuildEffect(const Frame& a_frame, const RootObject& a_object, const Modes& a_modes, const Viewer& a_camera, Draw& a_draw,
			Family::Owners& a_owners, std::string& a_why)
		{
			namespace EF = Effects::EffectFlag;
			const auto& effect = *a_object.effect;
			const auto* root = TicketRoot();
			const auto* shader = root ? root->effectShader : nullptr;
			if (!shader) {
				a_why = "the engine has no Effect shader";
				return PassResult::Failed;
			}
			const auto& inputs = a_frame.inputs;
			const bool main = inputs.view == View::Main;
			Scenes::Native::EffectFacts facts = effect.facts;
			// The main view's sky is drawn inside CS's deferred pass (State::ModifyShaderLookup).
			if (main)
				facts.pixel |= EF::Deferred;
			if (const auto* billboard = root->BillboardAt(a_object.billboard)) {
				facts.world = TurnedWorld(*billboard, a_object.relative, a_camera);
				facts.previousWorld = facts.world;
			}
			if (a_frame.anchored) {
				const auto rel = facts.world.translate - a_frame.snapshotEye;
				facts.world.translate = a_frame.posAdjust + rel;
				facts.previousWorld.translate = a_frame.previousPosAdjust + rel;
			}
			Scenes::Native::Inputs in;
			in.eye = a_frame.posAdjust;
			in.previousEye = a_frame.previousPosAdjust;
			const auto& frameGlobals = FrameGlobals::Current();
			in.technique = frameGlobals.technique;
			in.material = frameGlobals.material;
			in.camera.frustum = a_frame.frustum;
			Scenes::Native::EffectResult result;
			if (!Scenes::Native::ComputeEffect(in, facts, result, a_why))
				return PassResult::Failed;

			a_draw.key.descriptor = result.pixel | (result.vertex & (EF::Skinned | EF::SkyObject));
			a_draw.key.defineStage = Family::DefineStage::Pixel;
			a_draw.stencilRef = a_frame.stencilRef;
			auto* depthStencil = Pipeline::EngineDepthStencilState(a_modes.depth, a_modes.stencil);
			auto* blend = Pipeline::EngineBlendState(a_modes.blend, a_modes.alphaToCoverage, a_modes.write, a_modes.blendExtra);
			auto* raster = Pipeline::EngineRasterState(a_modes.fill, a_modes.cull, a_modes.depthBias, a_modes.scissor);
			if (!depthStencil || !Family::DescribeStates(a_draw.key, blend, depthStencil, raster)) {
				a_why = "a state with no description";
				return PassResult::Failed;
			}
			if (main)
				std::copy(inputs.colourFormats.begin(), inputs.colourFormats.end(), a_draw.key.colourFormats.begin());
			else
				a_draw.key.colourFormats[0] = inputs.colourFormats[0];
			a_draw.key.depthFormat = inputs.depthFormat;
			bool building = false;
			a_draw.program = SkyDraws::EffectProgram(a_draw.key, &building);
			if (!a_draw.program) {
				a_why = building ? Family::kProgramBuilding : "its program cannot be built";
				return building ? PassResult::LeftOut : PassResult::Failed;
			}

			auto c = result.constants;
			Family::Geometry latched;
			std::string detail;
			const Family::TriShape shape{ effect.shape.vertexBuffer.get(), effect.shape.indexBuffer.get(), effect.shape.vertexDesc };
			if (const auto latchResult = Family::LatchGeometry(&shape, 0, effect.shape.triangles, Family::kEveryAttribute, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, latched, a_owners, &detail);
				latchResult != Family::GeometryResult::Ok) {
				a_why = std::format("geometry: {} {}", Family::ReasonOf(latchResult), detail);
				return PassResult::Failed;
			}
			c.vertexRef = latched.vertexRef;
			c.indexRef = latched.indexRef;
			c.vertexLayout[0] = static_cast<std::uint32_t>(latched.layout);
			c.vertexLayout[1] = static_cast<std::uint32_t>(latched.layout >> 32);
			c.vertexStride = latched.stride;
			c.firstIndex = latched.firstIndex;
			a_draw.indexCount = latched.indexCount;

			// CS's permutation block as its hooks set it inside the world's render.
			using Extra = State::ExtraShaderDescriptors;
			auto& linear = globals::features::linearLighting;
			const bool linearOn = linear.loaded && linear.IsLinearLightingActive();
			c.alphaTestRef = a_modes.alphaTest ? a_frame.alphaRef : 0.0f;
			c.descriptors[0] = result.vertex;
			c.descriptors[1] = result.rawPixel & ~result.pixel;
			c.descriptors[2] = (a_frame.state->permutationData.ExtraShaderDescriptor &
								   ~(static_cast<std::uint32_t>(Extra::SourceAlphaBlend) | static_cast<std::uint32_t>(Extra::ProjectedTextureIsSRGB) |
									   static_cast<std::uint32_t>(Extra::IsAurora))) |
			                   (linearOn && effect.sourceAlpha ? static_cast<std::uint32_t>(Extra::SourceAlphaBlend) : 0u) |
			                   (effect.aurora ? static_cast<std::uint32_t>(Extra::IsAurora) : 0u) | a_frame.reflection;
			c.descriptors[3] = a_frame.state->permutationData.ExtraFeatureDescriptor;
			c.effectRadius = effect.radius;
			c.baseTextureIsWorking = 0;
			c.renderToUI = 0;

			// A slot the record leaves unwritten reads the null view.
			auto null = GpuTextures::Get().NullOf(GpuTextures::ViewKind::Texture2D);
			if (null.index == GpuTextures::kInvalid) {
				a_why = "no null view";
				return PassResult::Failed;
			}
			c.nullTexture = null.index;
			if (null.owner)
				a_owners.push_back(std::move(null.owner));
			for (std::uint32_t t = 0; t < Scenes::kEffectSlots; ++t) {
				const bool written = t < Scenes::kEffectSlotsRead && ((result.record.textureWritten >> t) & 1);
				auto* view = written ? Unwrap(result.record.textures[t]) : nullptr;
				Util::Outcome failure;
				const auto slot = Family::SlotTexture(view, GpuTextures::ViewKind::Texture2D, GpuTextures::Tag(GpuTextures::Source::FrameSlot, t), c.textures[t], a_owners, &failure);
				if (slot == Family::SlotResult::Published) {
					// A target a graph pass writes, such as the depth copy a soft effect samples.
					const auto id = PublishedResources::ExportedId(view);
					if (SkyDraws::ReadPublished(inputs.view, id, c.textures[t]) != Family::InputResult::Graph) {
						a_why = std::format("t{} holds '{}', which its client cannot read", t, id);
						return PassResult::Failed;
					}
				} else if (slot != Family::SlotResult::Ok) {
					a_why = std::format("t{}: {}", t, GpuTextures::DescribeFailure(view, t, failure));
					return Family::ResultOf(failure);
				}
				const std::uint32_t filter = result.record.filterModes[t] == kUnwrittenFilterMode ? 0u : result.record.filterModes[t];
				c.samplers[t] = Family::SlotSampler(written ? result.record.addressModes[t] : 0u, written ? filter : 0u, a_owners);
				if (c.samplers[t] == GpuTextures::kInvalid) {
					a_why = "a sampler with no graph sampler";
					return PassResult::Failed;
				}
			}

			// FrameBuffer (b12).
			float frame[Scenes::kFrameRows][4];
			if (a_frame.face)
				Scenes::Native::CameraFrameRows(a_frame.face->view, a_frame.face->proj, a_frame.face->viewProj, a_frame.face->eye, frame);
			else {
				static_assert(sizeof(globals::FrameBuffer) == Scenes::kFrameBytes, "the per-frame block is 45 rows");
				std::memcpy(frame, &Snapshot::FrameCamera::Main().data, Scenes::kFrameBytes);
			}
			a_draw.effect.resize(kEffectFrameAt + Scenes::kFrameBytes);
			std::memcpy(a_draw.effect.data(), &c, sizeof(c));
			std::memcpy(a_draw.effect.data() + kEffectFrameAt, frame, Scenes::kFrameBytes);
			if (result.vertex & EF::Skinned)
				AppendBones(a_frame, effect.bones, a_draw.effect);
			a_draw.viewport = a_frame.viewport;
			return PassResult::Drawn;
		}

		/**
		 * @brief Updates the state the group's last pass left for an effect's pass: the list's cull mode and alpha test (RenderPersistentPassList,
		 * AE 107630), then BSEffectShader::SetupGeometry's depth mode and depth bias 2 (AE 107527) and the alpha property's blend (AE 108321).
		 */
		void EffectModes(const SkyEffect& a_effect, bool a_face, Modes& a_modes)
		{
			if (!a_face)
				a_modes.cull = a_effect.twoSided ? Family::Mode::kCullNone : Family::Mode::kCullBack;
			a_modes.alphaTest = a_effect.alphaTest;
			if (!a_effect.depthTest)
				a_modes.depth = Family::Mode::kDepthOff;
			else if (!a_effect.depthWrite)
				a_modes.depth = Family::Mode::kDepthTest;
			else if (a_effect.blending)
				a_modes.depth = Family::Mode::kDepthTestWrite;
			a_modes.depthBias = 2;
			// Below full property alpha an unblended pass blends by alpha. A pair the setup does not know leaves the mode as it is.
			if (a_effect.blending) {
				if (a_effect.blendMode)
					a_modes.blend = a_effect.blendMode;
			} else
				a_modes.blend = a_effect.facts.alpha < 1.0f ? Family::Mode::kBlendAlpha : Family::Mode::kBlendOff;
		}

		/**
		 * @brief Draws the batch as RenderBatches does, then group 13 as RenderPersistentPassList does, starting from a_groupModes. An object that
		 * cannot be drawn doesn't stop the rest. a_why says why the last draw that waits for something was left out.
		 */
		void DrawRootPasses(const Frame& a_frame, const std::vector<FacePass>& a_batch, const std::vector<const RootObject*>& a_effects,
			const std::vector<FacePass>& a_clouds, View a_view, Modes a_modes, Modes a_groupModes, const Viewer& a_camera, std::vector<Draw>& a_draws,
			Family::Owners& a_owners, std::string& a_why)
		{
			PassObject turned;
			a_draws.reserve(a_batch.size() + a_effects.size() + a_clouds.size());
			a_owners.reserve(a_owners.size() + 8 * (a_batch.size() + a_effects.size() + a_clouds.size()));
			Modes modes = a_modes;
			std::uint32_t current = UINT32_MAX;
			for (const auto& facePass : a_batch) {
				if (a_view != View::Face)
					modes.cull = (facePass.sub == 2 || facePass.sub == 3) ? Family::Mode::kCullNone : Family::Mode::kCullBack;
				modes.alphaTest = facePass.sub == 1 || facePass.sub == 3 || facePass.sub == 4;
				modes.alphaToCoverage = 0;
				const std::uint32_t technique = TechniqueOf(facePass.passId);
				if (technique != current) {
					if (current != UINT32_MAX)
						modes.Restore();
					modes.Setup(technique);
					current = technique;
				}
				const auto& object = ObjectOf(facePass, a_camera, turned);
				// SetupGeometry: the sun and the moons blend additively.
				if (object.type == 0 || object.type == 6)
					modes.blend = Family::Mode::kBlendAdditive;
				std::string why;
				const auto result = BuildPass(a_frame, object, technique, modes, nullptr, a_draws.emplace_back(), a_owners, why);
				Take(result, a_draws, a_view, technique, std::move(why), a_why);
			}
			// The effects' states carry from pass to pass. The clouds' techniques set every state the effects change.
			modes = a_groupModes;
			for (const auto* object : a_effects) {
				if (object->effect && object->effect->nothing) {
					(void)NothingToDraw().Report(object->name, object->effect->why);
					continue;
				}
				if (!object->effect || !object->effect->drawable) {
					EffectRefusals().Report(object->effect && object->effect->waits ? PassResult::LeftOut : PassResult::Failed, object->name,
						object->effect ? object->effect->why : std::string());
					continue;
				}
				EffectModes(*object->effect, a_view == View::Face, modes);
				std::string why;
				const auto result = BuildEffect(a_frame, *object, modes, a_camera, a_draws.emplace_back(), a_owners, why);
				if (result == PassResult::LeftOut) {
					a_draws.pop_back();
					LeftOut().Report(PassResult::LeftOut, std::format("a {} sky-object effect", a_view == View::Main ? "main" : "face"), why);
					a_why = std::move(why);
				} else if (result == PassResult::Failed) {
					a_draws.pop_back();
					EffectRefusals().Report(object->name, why);
				} else {
					// Once per view, so the log shows the path is in use.
					static std::atomic<bool> loggedMain{ false }, loggedFace{ false };
					auto& logged = a_view == View::Main ? loggedMain : loggedFace;
					if (!logged.exchange(true, std::memory_order_relaxed))
						logger::info("[DCLF] sky: draws sky-object effects in the {} ({} first)", a_view == View::Main ? "main view" : "reflection faces",
							object->name);
				}
			}
			modes = a_groupModes;
			current = UINT32_MAX;
			std::int32_t lastLayer = -1;
			for (const auto& facePass : a_clouds) {
				const auto& object = ObjectOf(facePass, a_camera, turned);
				if (a_view != View::Face)
					modes.cull = object.twoSided ? Family::Mode::kCullNone : Family::Mode::kCullBack;
				modes.alphaTest = object.alphaTest;
				const std::uint32_t technique = TechniqueOf(facePass.passId);
				if (technique != current) {
					if (current != UINT32_MAX)
						modes.Restore();
					modes.Setup(technique);
					current = technique;
				}
				std::string why;
				const auto result = BuildPass(a_frame, object, technique, modes, &lastLayer, a_draws.emplace_back(), a_owners, why);
				Take(result, a_draws, a_view, technique, std::move(why), a_why);
			}
		}

		/** @brief The render frame's main camera (late look's turn of the snapshot's) as a world transform and frustum. False when it has none. */
		bool MainCamera(RE::NiTransform& a_world, RE::NiFrustum& a_frustum, RE::NiPoint3& a_eye)
		{
			const auto& view = Snapshot::FrameCamera::View();
			if (!view.valid)
				return false;
			a_world.rotate = view.rotation;
			a_world.translate = view.position;
			a_world.scale = 1.0f;
			a_frustum = view.frustum;
			a_eye = view.position;
			return true;
		}
	}

	const PassObject* TicketSunPass(const Snapshot::EngineRef& a_geometry)
	{
		const auto* root = TicketRoot();
		if (!root || !root->sun.drawable || !a_geometry.Names(root->sun.geometry))
			return nullptr;
		// The query geometry hangs below the sun's billboard.
		const auto* billboard = root->BillboardAt(root->sunBillboard);
		const auto& view = Snapshot::FrameCamera::View();
		if (!billboard || !view.valid)
			return &root->sun;
		// Valid until the next call. Render thread.
		static PassObject turned;
		return &Turned(root->sun, billboard, root->sunRelative, Viewer::Of(view.rotation, view.position), turned);
	}

	void RegisterRootCapture()
	{
		RegisterTicketPart(TicketPart::SkyRoot, &CaptureRootObjects);
	}

	bool BuildMain(const BatchInputs& a_inputs, std::vector<Draw>& a_draws, Family::Owners& a_owners, std::string& a_why)
	{
		DCLF_ZONE("CS.DCLF.Sky.Native.BuildMain");
		a_draws.clear();
		RE::NiTransform world;
		RE::NiFrustum frustum;
		RE::NiPoint3 eye;
		if (!MainCamera(world, frustum, eye)) {
			a_why = "the adopted snapshot has no main camera";
			return false;
		}
		// Kept between frames. Render thread.
		static std::vector<FacePass> batch, clouds;
		static std::vector<const RootObject*> effects;
		if (!RootPasses(frustum, world, false, batch, effects, clouds, a_why))
			return false;
		if (batch.empty() && effects.empty() && clouds.empty())
			return true;
		Frame frame;
		if (!frame.Read(a_inputs, *TicketGlobals(), a_why))
			return false;
		frame.eye = eye;
		const Modes atBatch = Modes::AtPoint();
		DrawRootPasses(frame, batch, effects, clouds, View::Main, atBatch, CloudModes(atBatch, !batch.empty()), Viewer::Of(world.rotate, eye),
			a_draws, a_owners, a_why);
		return true;
	}

	bool BuildFace(const FaceView& a_view, const BatchInputs& a_inputs, std::vector<Draw>& a_draws, Family::Owners& a_owners, std::string& a_why)
	{
		DCLF_ZONE("CS.DCLF.Sky.Native.BuildFace");
		a_draws.clear();
		static std::vector<FacePass> batch, clouds;
		static std::vector<const RootObject*> effects;
		if (!RootPasses(a_view.frustum, a_view.world, true, batch, effects, clouds, a_why))
			return false;
		if (batch.empty() && effects.empty() && clouds.empty())
			return true;
		Frame frame;
		if (!frame.ReadFace(a_view, a_inputs, *TicketGlobals(), a_why))
			return false;
		DrawRootPasses(frame, batch, effects, clouds, View::Face, Modes::FaceBatch(), Modes::FaceClouds(), Viewer::Of(a_view.world.rotate, a_view.eye),
			a_draws, a_owners, a_why);
		return true;
	}

	namespace
	{
		/** @brief The ticket's sun glare, or null. The capture leaves it out while Sun::Update hides its node (sun occluded or below the horizon). */
		const RootObject* TicketGlare()
		{
			const auto* root = TicketRoot();
			if (!root)
				return nullptr;
			const auto glare = std::ranges::find(root->objects, kGlarePass, &RootObject::passId);
			return glare != root->objects.end() && glare->kind == RootObject::Kind::Pass ? &*glare : nullptr;
		}
	}

	bool GlareVisible()
	{
		return TicketGlare() != nullptr;
	}

	PassResult BuildGlare(const BatchInputs& a_inputs, Draw& a_draw, Family::Owners& a_owners, std::string& a_why)
	{
		DCLF_ZONE("CS.DCLF.Sky.Native.BuildGlare");
		const auto* glare = TicketGlare();
		if (!glare) {
			a_why = "the frame's ticket holds no visible sun glare";
			return PassResult::Failed;
		}
		const auto* root = TicketRoot();
		Frame frame;
		if (!frame.Read(a_inputs, root->globals, a_why))
			return PassResult::Failed;
		RE::NiTransform cameraWorld;
		RE::NiFrustum frustum;
		RE::NiPoint3 eye;
		if (!MainCamera(cameraWorld, frustum, eye)) {
			a_why = "the adopted snapshot has no main camera";
			return PassResult::Failed;
		}
		PassObject turned;
		const auto& object = Turned(glare->pass, root->BillboardAt(glare->billboard), glare->relative, Viewer::Of(cameraWorld.rotate, eye), turned);
		// The group step's cull and alpha test for the glare's sub-group. The resolve functions leave the other modes at 0.
		Modes modes;
		modes.cull = (glare->sub == 2 || glare->sub == 3) ? Family::Mode::kCullNone : Family::Mode::kCullBack;
		modes.alphaTest = glare->sub == 1 || glare->sub == 3 || glare->sub == 4;
		modes.Setup(TechniqueOf(kGlarePass));
		return BuildPass(frame, object, TechniqueOf(kGlarePass), modes, nullptr, a_draw, a_owners, a_why);
	}
}
