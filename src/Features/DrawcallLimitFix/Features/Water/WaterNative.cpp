// The draws of the water DCLF does not claim (WaterNative.h). Render thread.
// The engine functions this follows (AE 1.6.1170): RenderBatches 0x1414b4fe0, its technique walk 0x1414f37c0 and group step
// 0x1414f39c0, the pass draw 0x1414f3dc0, BSWaterShader::SetupTechnique 0x1414e0df0 and SetupGeometry 0x1414e1890 (which also
// binds the textures). The constants are the water port's (Port/WaterPort.h).

// volk must precede every Vulkan header in this translation unit.
#include <rhi_interop_vulkan.h>

#include "Features/DrawcallLimitFix/Features/Water/Port/WadingStamps.h"
#include "Features/DrawcallLimitFix/Features/Water/Port/WaterPort.h"
#include "Features/DrawcallLimitFix/Features/Water/Scene/WaterScene.h"
#include "Features/DrawcallLimitFix/Features/Water/WaterNative.h"
#include "RenderGraph/Native/WaterEffects.h"
#include "RenderGraph/Native/WorldPass.h"
#include "SceneRenderer/EngineAccess/Family/DrawHelpers.h"
#include "SceneRenderer/Extensions/ObjectContributors.h"
#include "SceneRenderer/Gpu/Pipelines/ShaderPrograms.h"
#include "SceneRenderer/Render/FrameDriver.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Scene/Model/SceneSet.h"
#include "SceneRenderer/Shading/LightingDescriptors.h"
#include "Snapshot/EngineReads.h"
#include "Snapshot/FrameCamera.h"
#include "Snapshot/Publication.h"
#include "Snapshot/Retire.h"
#include "Snapshot/ShadowCameras.h"
#include "Utils/Zones.h"

#include "EnginePorts/Pipeline/Descriptions.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "Features/LightLimitFix.h"
#include "Features/LinearLighting.h"
#include "Globals.h"
#include "RenderGraph/PublishedResources.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/Logging.h"
#include "Utils/ShaderDescriptor.h"

#include <ankerl/unordered_dense.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <deque>
#include <format>
#include <span>

namespace DCLF::Features::Water::Native
{
	namespace
	{
		namespace Pipeline = ::RenderGraph::Engine::Pipeline;
		using ::RenderGraph::Engine::Tripwire::Unwrap;

		// BSWaterShaderMaterial's texture fields (SetupGeometry): the static cube at +0x38, the normal maps at +0x40..+0x50, the flow
		// normals at +0x58, and the byte that picks the global cube.
		constexpr std::size_t kStaticCube = 0x38, kNormal1 = 0x40, kNormal2 = 0x48, kNormal3 = 0x50, kFlowNormals = 0x58, kGlobalCubeByte = 0x17D;
		// The first of the two wading mask passes (the Stencil technique of a wading property).
		constexpr std::uint32_t kWadingMaskFirst = 0x5C00006F;

		template <std::size_t N>
		void PutRows(const std::array<Port::Row, N>& a_rows, float (*a_out)[4])
		{
			for (std::size_t r = 0; r < N; ++r)
				for (std::uint32_t c = 0; c < 4; ++c)
					a_out[r][c] = (a_rows[r].written >> c) & 1u ? a_rows[r].v[c] : 0.0f;
		}

		/** @brief A draw's program and key, by what makes them. A frame's water uses a handful. The program cache never drops one. */
		struct ProgramInputs
		{
			const void* blend = nullptr;
			const void* depthStencil = nullptr;
			const void* raster = nullptr;
			const RE::BSShader* shader = nullptr;
			std::uint32_t descriptor = 0;
			std::array<std::uint32_t, 4> colourFormats{};
			std::uint32_t depthFormat = 0;
			bool operator==(const ProgramInputs&) const = default;
		};

		struct CachedProgram
		{
			ProgramInputs inputs;
			Family::ProgramKey key;
			std::shared_ptr<const void> program;
		};
		std::vector<CachedProgram> s_programs;  // render thread
		std::uint64_t s_programsEpoch = 0;      // WaterDraws::ProgramEpoch when s_programs was filled

		/** @brief The render state modes a water draw depends on, as the engine leaves them pass by pass. */
		struct Modes
		{
			std::uint32_t depth = 0, stencil = 0, stencilRef = 0, fill = 0, cull = 0, depthBias = 0, scissor = 0;
			std::uint32_t blend = 0, alphaToCoverage = 0, write = 0, blendExtra = 0;

			/** @brief The modes of the RenderWorld point in scope (WorldPass::Scope). */
			static Modes AtPoint()
			{
				const auto& world = *::RenderGraph::Engine::Native::WorldPass::Current();
				Modes m;
				m.depth = world.depthMode;
				m.stencilRef = 255;
				m.cull = 1;
				m.write = 1;
				return m;
			}

			/**
			 * @brief SetupTechnique for a raw descriptor, after the group step: no culling, and the Stencil and Simple
			 * passes (0x5C00006B..70) write the mask's channels, the others kMAIN or kRAW_WATER.
			 */
			void Technique(std::uint32_t a_passEnum, std::uint32_t a_batchBlend)
			{
				cull = 0;
				blend = a_batchBlend;
				write = a_passEnum - 0x5C00006Bu < 6 ? 9u : 1u;
			}

			/**
			 * @brief SetupGeometry's depth and stencil for a pass of a property with water-type bit a_bit. A stamp is the mask of water
			 * whose mask DCLF drew already: it tests the depth and leaves it.
			 */
			void Geometry(std::uint32_t a_passEnum, std::uint32_t a_descriptor, std::uint32_t a_bit, bool a_stamp)
			{
				const std::uint32_t technique = Port::TechniqueOf(a_descriptor);
				// Bit 1 is index 0; anything that is not one bit up to 0x80 takes the stencil off.
				const std::uint32_t index = std::has_single_bit(a_bit) && a_bit <= 0x80 ? static_cast<std::uint32_t>(std::countr_zero(a_bit)) : 0xFFu;
				stencil = 0;
				stencilRef = 0xFF;
				if (a_passEnum - kWadingMaskFirst < 2) {
					// The wading mask increments where a surface wrote the water type's bit: modes 0x20-0x26 for bits 2-0x80.
					depth = 1;
					depthBias = 1;
					if (index >= 1 && index <= 7)
						stencil = 0x1F + index;
				} else if (!(a_descriptor & Port::Flag::kWading)) {
					if (technique == Port::kTechniqueStencil) {
						// The mask writes the water type's bit: modes 2-9 for bits 1-0x80, the bit as reference.
						depth = a_stamp ? 1 : 3;
						if (index <= 7) {
							stencil = 2 + index;
							stencilRef = a_bit;
						}
					} else {
						depth = 1;
						stencil = 0x1E;
						stencilRef = 1;
					}
				} else {
					// A wading surface draws where its mask incremented the bit: modes 0xE-0x14, reference the bit and 1.
					depth = 1;
					depthBias = 1;
					if (index >= 1 && index <= 7) {
						stencil = 0xD + index;
						stencilRef = a_bit | 1u;
					}
				}
			}
		};

		/** @brief What every pass of a batch reads alike, at the batch's call. */
		struct Frame
		{
			BatchInputs inputs;
			State* state = nullptr;
			Port::FrameInputs port;
			const Port::GameBlock* game = nullptr;  // the rendered snapshot's
			Modes start;
			std::array<std::int32_t, 2> targets{ -1, -1 };  // the view's colour targets
			std::array<std::uint8_t, 2> colours{};          // their indices in kMaskTargets or kSurfaceTargets
			std::array<std::uint32_t, 4> colourFormats{};
			std::array<std::byte, kStrictLightBytes> strictLights{};
			bool llf = false;

			bool Read(const BatchInputs& a_inputs, std::string& a_why)
			{
				inputs = a_inputs;
				state = globals::state;
				if (!state || !globals::shaderCache) {
					a_why = "no CS state";
					return false;
				}
				game = Snapshot::CurrentBlock<Port::GameBlock>();
				if (!game) {
					a_why = "no snapshot";
					return false;
				}
				port = Port::CaptureFrame();
				start = Modes::AtPoint();
				// The mask's targets are the point's. The surface's RT0 is SetupTechnique's: kRAW_WATER for ISWaterBlend, else kMAIN.
				if (a_inputs.view == View::Mask) {
					const auto& world = *::RenderGraph::Engine::Native::WorldPass::Current();
					targets = { world.colours[0], world.colours[1] };
				} else {
					targets = { port.rawWater ? 88 : 1, -1 };
				}
				const auto& allowed = a_inputs.view == View::Mask ? kMaskTargets : kSurfaceTargets;
				for (std::uint32_t i = 0; i < TargetsOf(a_inputs.view); ++i) {
					const auto found = std::ranges::find(allowed, targets[i]);
					if (targets[i] < 0 || found == allowed.end()) {
						a_why = std::format("colour target {} its view's client does not import", targets[i]);
						return false;
					}
					colours[i] = static_cast<std::uint8_t>(found - allowed.begin());
					colourFormats[i] = Family::ColourFormat(static_cast<std::uint32_t>(targets[i]));
					if (!colourFormats[i]) {
						a_why = "a colour target with no format";
						return false;
					}
				}
				// Light Limit Fix's block for water: its room and the drawn eye.
				auto& lightLimitFix = globals::features::lightLimitFix;
				llf = lightLimitFix.loaded;
				if (llf) {
					static_assert(sizeof(LightLimitFix::StrictLightDataCB) == kStrictLightBytes, "Light Limit Fix's PS b3");
					std::memcpy(strictLights.data(), &lightLimitFix.strictLightData, kStrictLightBytes);
				}
				return true;
			}

			void StrictLights(const RE::NiNode* a_room, std::byte* a_out) const
			{
				std::memcpy(a_out, strictLights.data(), kStrictLightBytes);
				if (!llf)
					return;
				auto data = reinterpret_cast<LightLimitFix::StrictLightDataCB*>(a_out);
				data->ShadowBitMask = 0;
				data->RoomIndex = globals::features::lightLimitFix.GetRoomIndexForRoom(a_room);
			}
		};

		/** @brief A slot's view and sampler modes, as SetupGeometry binds it. A null view reads zero. */
		struct Slot
		{
			ID3D11ShaderResourceView* view = nullptr;
			std::uint32_t address = 0, filter = 0;
		};

		/** @brief SetupGeometry's textures for a raw descriptor, then the cubemap fix's rewrite. Only the surface view samples any. */
		bool SlotsOf(const Frame& a_frame, std::uint32_t a_descriptor, const std::byte* a_material, std::array<Slot, kMaterialSlots>& a_slots, std::string& a_why)
		{
			a_slots = {};
			if (a_frame.inputs.view != View::Surface)
				return true;
			auto* renderer = CS_ENGINE_READ(Renderer, RecordTime, globals::game::renderer);
			const auto& targets = renderer->GetRuntimeData().renderTargets;
			const auto bind = [&](std::uint32_t a_slot, ID3D11ShaderResourceView* a_view, std::uint32_t a_address, std::uint32_t a_filter) {
				a_slots[a_slot] = { Unwrap(a_view), a_address, a_filter };
			};
			const auto normal = [&](std::uint32_t a_slot, std::size_t a_field) {
				const void* texture = Engine::At<const void*>(a_material, a_field);
				bind(a_slot, texture ? Family::ViewOf(texture) : a_frame.game->whiteView, 3, 3);
			};
			ID3D11ShaderResourceView* reflections = REX::W32::AsReal(renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGET_CUBEMAP::kREFLECTIONS].SRV);
			if (a_descriptor & Port::Flag::kReflections) {
				bind(10, REX::W32::AsReal(targets[RE::RENDER_TARGET::kSSR].SRV), 0, 1);
				bind(11, REX::W32::AsReal(targets[RE::RENDER_TARGET::kSSR_RAW].SRV), 0, 1);
				// The material's static cube, or the global reflections cube when it has none or its byte picks the global one.
				const void* cube = Engine::At<const void*>(a_material, kStaticCube);
				auto* view = !Engine::At<std::uint8_t>(a_material, kGlobalCubeByte) && cube ? Family::ViewOf(cube) : Unwrap(reflections);
				// The cubemap fix leaves kREFLECTIONS unbound in interiors, outside the map menu.
				if (a_frame.port.cubemapFixInterior && !a_frame.port.mapMenuOpen && view == Unwrap(reflections))
					view = nullptr;
				bind(3, view, 0, 1);
			}
			if (a_descriptor & Port::Flag::kRefractions)
				bind(1, REX::W32::AsReal(targets[RE::RENDER_TARGET::kMAIN].SRVCopy), 0, 1);
			if (a_descriptor & Port::Flag::kWading) {
				// The texture the simulation's last step wrote.
				const auto target = ::RenderGraph::Engine::Native::WaterEffects::DisplacementTarget();
				if (target < 0 || target >= RE::RENDER_TARGET::kTOTAL) {
					a_why = std::format("a wading pass whose displacement target is {}", target);
					return false;
				}
				bind(2, REX::W32::AsReal(targets[target].SRV), 3, 1);
			}
			if ((a_descriptor & (Port::Flag::kDepth | Port::Flag::kVertexAlphaDepth)) == Port::Flag::kDepth)
				bind(7, REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV), 0, 0);
			const bool flowmap = (a_descriptor & Port::Flag::kFlowmap) != 0;
			if (flowmap) {
				if (a_frame.game->flowMapView)
					bind(8, a_frame.game->flowMapView, 3, 0);
				normal(9, kFlowNormals);
				normal(4, kNormal1);
			}
			// A flowmap without BlendNormals binds only t4 for the surface, underwater and LOD techniques.
			const std::uint32_t technique = Port::TechniqueOf(a_descriptor);
			const bool onlyFirst = flowmap && !(a_descriptor & Port::Flag::kBlendNormals) && (technique == 0 || technique >= 8);
			if (!onlyFirst) {
				normal(4, kNormal1);
				normal(5, kNormal2);
				normal(6, kNormal3);
			}
			return true;
		}

		using MaterialCopy = std::array<std::byte, Port::kMaterialBytes>;

		/**
		 * @brief What a pass's draw reads of its geometry, property and material, as the game half took them into the frame ticket.
		 */
		struct PassObject
		{
			bool water = false;                      // a BSWaterShaderProperty
			bool triShape = false;                   // a BSTriShape
			const MaterialCopy* material = nullptr;  // its water material's bytes, in the ticket's part
			Port::ObjectInputs object;
			const Family::TriShape* shape = nullptr;  // the geometry's renderer data
			std::uint32_t triangles = 0;
			// The room the geometry is under. Light Limit Fix numbers the rooms on the render thread, so the number is looked up there.
			const RE::NiNode* room = nullptr;  // lifetime-ok: a key, only looked up
		};

		/** @brief Takes a_out from a geometry and its property, its material from a_copyOf. Reads the engine, in the game half's capture. */
		template <class CopyOf>
		void TakeObject(const RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_property, const CopyOf& a_copyOf, PassObject& a_out)
		{
			a_out = {};
			a_out.water = a_geometry && a_property && a_property->GetRTTI() == globals::rtti::BSWaterShaderPropertyRTTI.get();
			if (!a_out.water)
				return;
			a_out.triShape = a_geometry->GetType().get() == RE::BSGeometry::Type::kTriShape;
			const auto& water = static_cast<const RE::BSWaterShaderProperty&>(*a_property);
			const auto* material = static_cast<const RE::BSWaterShaderMaterial*>(water.material);
			if (material && material->GetType() == RE::BSShaderMaterial::Type::kWater)
				a_out.material = a_copyOf(*material);
			if (!a_out.triShape || !a_out.material)
				return;
			a_out.object = Port::CaptureObject(water, *a_geometry);
			a_out.shape = reinterpret_cast<const Family::TriShape*>(a_geometry->GetGeometryRuntimeData().rendererData);
			a_out.triangles = static_cast<const RE::BSTriShape*>(a_geometry)->GetTrishapeRuntimeData().triangleCount;
			if (globals::features::lightLimitFix.loaded)
				a_out.room = globals::features::lightLimitFix.GetRoomNode(const_cast<RE::BSGeometry*>(a_geometry));
		}

		/**
		 * @brief One pass's draw, as SetupTechnique, SetupMaterial, SetupGeometry and CS's hooks on them would make it, from a_object.
		 * Of a_pass only the shader and the pass enum are read. a_stamp: Modes::Geometry's.
		 */
		bool BuildPass(const Frame& a_frame, RE::BSRenderPass* a_pass, const PassObject& a_object, bool a_stamp, Modes& a_modes, Draw& a_draw,
			Family::Owners& a_owners, std::string& a_why)
		{
			if (!a_object.water) {
				a_why = "a pass that is not a BSWaterShaderProperty's";
				return false;
			}
			if (!a_object.triShape) {
				a_why = "a water pass that is not a TriShape";
				return false;
			}
			if (!a_object.material) {
				a_why = "a water property with no water material";
				return false;
			}
			auto* state = a_frame.state;
			const auto& shader = *a_pass->shader;
			const std::uint32_t descriptor = Port::RawDescriptor(a_pass->passEnum);
			std::uint32_t vertexDescriptor = descriptor, pixelDescriptor = descriptor;
			state->ModifyShaderLookup(shader, vertexDescriptor, pixelDescriptor);

			a_modes.Technique(a_pass->passEnum, a_frame.start.blend);
			a_modes.Geometry(a_pass->passEnum, descriptor, a_object.object.stencilBit, a_stamp);
			auto* depthStencil = Pipeline::EngineDepthStencilState(a_modes.depth, a_modes.stencil);
			auto* blend = Pipeline::EngineBlendState(a_modes.blend, a_modes.alphaToCoverage, a_modes.write, a_modes.blendExtra);
			auto* raster = Pipeline::EngineRasterState(a_modes.fill, a_modes.cull, a_modes.depthBias, a_modes.scissor);
			if (!depthStencil) {
				a_why = "a depth-stencil state with no description";
				return false;
			}
			const ProgramInputs inputs{ .blend = blend, .depthStencil = depthStencil, .raster = raster, .shader = &shader, .descriptor = vertexDescriptor, .colourFormats = a_frame.colourFormats, .depthFormat = a_frame.inputs.depthFormat };
			if (const auto epoch = WaterDraws::ProgramEpoch(); epoch != s_programsEpoch) {
				s_programs.clear();
				s_programsEpoch = epoch;
			}
			if (const auto cached = std::ranges::find(s_programs, inputs, &CachedProgram::inputs); cached != s_programs.end()) {
				a_draw.key = cached->key;
				a_draw.program = cached->program;
			} else {
				// The vertex stage reads Wading, which State strips from the pixel descriptor, so the key is the vertex descriptor.
				a_draw.key.descriptor = vertexDescriptor;
				a_draw.key.defineStage = Family::DefineStage::Vertex;
				if (!Family::DescribeStates(a_draw.key, blend, depthStencil, raster)) {
					a_why = "a depth-stencil, blend or rasterizer state with no description";
					return false;
				}
				a_draw.key.colourFormats = a_frame.colourFormats;
				a_draw.key.depthFormat = a_frame.inputs.depthFormat;
				bool building = false;
				a_draw.program = WaterDraws::Program(a_draw.key, shader, &building);
				if (!a_draw.program) {
					a_why = building ? Family::kProgramBuilding : "its program cannot be built";
					return false;
				}
				// Bounded: the states come from fixed engine tables, so only a changed target format makes new entries.
				if (s_programs.size() >= 256)
					s_programs.clear();
				s_programs.push_back({ inputs, a_draw.key, a_draw.program });
			}
			a_draw.colours = a_frame.colours;
			a_draw.stencilRef = a_modes.stencilRef;

			// The constants: the port's rows, written in the engine's order.
			auto frame = a_frame.port;
			frame.linearLighting = globals::features::linearLighting.IsLinearLightingActive();
			const auto& object = a_object.object;
			const Port::MaterialBytes bytes(*a_object.material);
			const auto rows = Port::Assemble(Port::EvaluateTechnique(descriptor, frame), Port::EvaluateMaterial(bytes, frame), Port::EvaluateObject(object, descriptor, frame),
				Port::EvaluateGeometry(object, frame));
			auto& c = a_draw.latch.constants;
			PutRows(rows.vsTechnique, c.vsTechnique);
			PutRows(rows.vsMaterial, c.vsMaterial);
			PutRows(rows.vsGeometry, c.vsGeometry);
			PutRows(rows.psTechnique, c.psTechnique);
			PutRows(rows.psMaterial, c.psMaterial);
			PutRows(rows.psGeometry, c.psGeometry);
			a_frame.StrictLights(a_object.room, a_draw.latch.strictLights);
			std::memcpy(a_draw.latch.directionalShadow, a_frame.inputs.directionalShadow, kDirectionalShadowBytes);
			// CS's permutation block, as its BeginTechnique hook sets it for the engine's draws. The water shaders read the
			// extra descriptor's InWorld and WaterFlowmapAtlas bits.
			const auto& permutation = state->permutationData;
			c.descriptors[0] = descriptor;
			c.descriptors[1] = Util::ShaderDescriptor::UploadedPixelDescriptor(descriptor, pixelDescriptor, State::GetRuntimePixelBits(shader));
			c.descriptors[2] = Port::ExtraShaderDescriptor(permutation.ExtraShaderDescriptor, frame);
			c.descriptors[3] = permutation.ExtraFeatureDescriptor;
			c.physSky = a_frame.inputs.physSky;

			// The geometry: the TriShape's buffers and its whole index range, as the dispatcher draws it.
			Family::Geometry latched;
			std::string detail;
			if (const auto result = Family::LatchGeometry(a_object.shape, 0, a_object.triangles, Family::kEveryAttribute, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, latched, a_owners, &detail);
				result != Family::GeometryResult::Ok) {
				a_why = std::format("geometry: {} {}", Family::ReasonOf(result), detail);
				return false;
			}
			c.vertexRef = latched.vertexRef;
			c.indexRef = latched.indexRef;
			c.vertexLayout[0] = static_cast<std::uint32_t>(latched.layout);
			c.vertexLayout[1] = static_cast<std::uint32_t>(latched.layout >> 32);
			c.vertexStride = latched.stride;
			c.firstIndex = latched.firstIndex;
			a_draw.indexCount = latched.indexCount;

			// The textures. An unbound slot reads zero, with the first sampler.
			std::array<Slot, kMaterialSlots> slots;
			if (!SlotsOf(a_frame, descriptor, a_object.material->data(), slots, a_why))
				return false;
			for (std::uint32_t t = 0; t < kMaterialSlots; ++t) {
				const auto& slot = slots[t];
				Util::Outcome failure;
				const auto result = Family::SlotTexture(slot.view, MaterialKind(t), GpuTextures::Tag(GpuTextures::Source::FrameSlot, t), c.textures[t], a_owners, &failure);
				if (result == Family::SlotResult::Published) {
					// An engine target a graph pass writes is read by published id, so the graph orders the write before the water.
					const auto id = PublishedResources::ExportedId(slot.view);
					if (const auto read = WaterDraws::ReadPublished(a_frame.inputs.view, id, c.textures[t]); read != Family::InputResult::Graph) {
						a_why = std::format("t{} holds '{}': {}", t, id, Family::ReasonOf(read));
						return false;
					}
				} else if (result != Family::SlotResult::Ok) {
					a_why = std::format("t{}: {}", t, GpuTextures::DescribeFailure(slot.view, t, failure));
					return false;
				}
				c.samplers[t] = Family::SlotSampler(slot.address, slot.filter, a_owners);
				if (c.samplers[t] == GpuTextures::kInvalid) {
					a_why = "its sampler modes have no graph sampler";
					return false;
				}
			}
			a_draw.viewport = Family::LatchViewport(a_modes.depthBias);
			return true;
		}
	}

	namespace
	{
		// The accumulation hint the accumulator files into geometry group 10, which FinishAccumulatingPostResolveDepth draws just before
		// the water batch (the wading surface).
		constexpr std::uint8_t kGroup10Hint = 13;
		// The main accumulator's render mode. The engine's global render mode is not it: that holds the mode of the scene submitted last,
		// which can be a local map a plugin draws in a menu.
		constexpr auto kMainRenderMode = static_cast<std::uint32_t>(RE::BSShaderAccumulator::RENDER_MODE::kNormal);
		// BSWaterShaderProperty +0xC0: the stencil pass id GetRenderPasses cached the first time.
		constexpr std::size_t kCachedStencilPass = 0xC0;

		/** @brief One tracked water shape as the game half took it: what the main camera's batch reads of it. */
		struct SceneShape
		{
			RE::NiBound bound;
			std::uint32_t cachedStencil = 0;  // GetRenderPasses' cached stencil pass id, or 0
			std::uint32_t sub = 0;            // the pass group's sub-group
			PassObject object;
		};

		/**
		 * @brief The tracked water shapes the main camera's cull would reach and that the frame's own batches may draw, taken once per game
		 * update against the claims the same ticket carries (TicketPart::WaterScene). So no shape is drawn by both or by neither, and the
		 * render thread walks no water that DCLF draws. Without shapes of a type drawn over segments (terrain LOD water's
		 * BSSubIndexTriShape), which only DCLF draws: a batch's draw takes the whole index range, with the segments that are off.
		 */
		struct SceneShapes
		{
			std::vector<SceneShape> shapes;      // neither claimed nor waiting to be
			std::vector<SceneShape> stamps;      // claimed, with a water-type bit that a wading shape above may test (Stamps)
			std::deque<MaterialCopy> materials;  // one per material: a lake's tiles share theirs. The shapes point into it.
		};

		/**
		 * @brief The ticket's part: the shapes, and a reference on each texture their material bytes name. The engine replaces a water
		 * material's textures in place, so without it one could be freed while a render of the ticket reads it. The ticket lets the
		 * part go on the game thread, through the frame lane.
		 */
		struct ScenePart
		{
			std::shared_ptr<SceneShapes> scene;
			std::vector<Snapshot::EngineRef> textures;
		};

		/**
		 * @brief Whether the main camera's cull would reach an object: it hangs under the world root, and neither it nor an ancestor is
		 * app-culled (NiAVObject::Cull skips such an object with everything under it). A shape detached by a cell change stays tracked
		 * until Core lets it go, and is not reached. Each node's answer is kept for one capture: the tracked shapes share their
		 * ancestors (about 1,400 water tiles hang under a few nodes), so each ancestor is walked once a capture, not once per shape.
		 */
		class ReachedMemo
		{
		public:
			void Clear(const RE::NiAVObject* a_worldRoot)
			{
				answers.clear();
				worldRoot = a_worldRoot;
			}
			bool operator()(const RE::NiAVObject* a_object)
			{
				chain.clear();
				bool reached = false;
				for (std::uint32_t depth = 0; a_object && depth < 128; a_object = a_object->parent, ++depth) {
					if (const auto it = answers.find(a_object); it != answers.end()) {
						reached = it->second;
						break;
					}
					chain.push_back(a_object);
					if (a_object->GetFlags().any(RE::NiAVObject::Flag::kHidden))
						break;
					if (a_object == worldRoot) {
						reached = true;
						break;
					}
				}
				for (const auto* node : chain)
					answers.emplace(node, reached);
				return reached;
			}

		private:
			ankerl::unordered_dense::map<const RE::NiAVObject*, bool> answers;
			std::vector<const RE::NiAVObject*> chain;
			const RE::NiAVObject* worldRoot = nullptr;
		};

		/** @brief The water-type bit a wading mask may test, or 0. Bit 0 is not a water type's. */
		std::uint32_t WaterTypeBit(std::uint32_t a_bits)
		{
			return std::has_single_bit(a_bits) ? a_bits & 0xFEu : 0u;
		}

		/** @brief The tracked shapes, split by the claims in force. Game half: split again only when either changed. */
		struct TrackedByClaim
		{
			std::vector<const void*> tracked;
			std::uint64_t version = 0;
			std::shared_ptr<const SetSnapshot> claims;  // held, so no other set can take its address
			std::vector<const void*> undrawn;           // neither claimed nor waiting to be
			std::vector<const void*> drawn;             // members of the main phase

			void Update(std::shared_ptr<const SetSnapshot> a_claims)
			{
				const auto before = version;
				WaterScene::TrackedShapes(tracked, version);
				if (version == before && a_claims == claims)
					return;
				claims = std::move(a_claims);
				undrawn.clear();
				drawn.clear();
				for (const void* entry : tracked) {
					const auto* geometry = static_cast<const RE::BSGeometry*>(entry);  // lifetime-ok: a key, only looked up
					if (!(claims->ClaimedPhasesOf(geometry) & kSetMain))
						undrawn.push_back(entry);
					else if (claims->PhasesOf(geometry) & kSetMain)
						drawn.push_back(entry);
				}
			}
		};

		/** @brief The game half's capture (TicketPart::WaterScene): SceneShapes, of what is under the world root and not hidden. */
		std::shared_ptr<const void> CaptureSceneShapes()
		{
			// The claims this ticket carries. Without any DCLF draws no world, and neither do the batches.
			auto claims = Scene::FrameView::Get().FrameClaims();
			if (!claims)
				return std::make_shared<ScenePart>(ScenePart{ std::make_shared<SceneShapes>(), {} });
			static TrackedByClaim byClaim;
			byClaim.Update(std::move(claims));
			CS_ENGINE_READ_MARK(Scene, CapturePoint);
			const auto* worldRoot = static_cast<const RE::NiAVObject*>(CS_ENGINE_READ(Data, CapturePoint, RE::Main::WorldRootNode()));
			static ReachedMemo reached;
			reached.Clear(worldRoot);
			// A capture the renders let go is filled again, so an update allocates nothing for it.
			static std::array<std::shared_ptr<SceneShapes>, 4> spares;
			std::shared_ptr<SceneShapes> out;
			for (auto& spare : spares) {
				if (spare && spare.use_count() == 1) {
					out = spare;
					break;
				}
				if (!spare) {
					out = spare = std::make_shared<SceneShapes>();
					break;
				}
			}
			if (!out)
				out = std::make_shared<SceneShapes>();
			auto part = std::make_shared<ScenePart>();
			part->scene = out;
			static ankerl::unordered_dense::set<const void*> held;
			held.clear();
			static ankerl::unordered_dense::map<const void*, const MaterialCopy*> copies;
			copies.clear();
			const auto copyOf = [&](const RE::BSWaterShaderMaterial& a_material) {
				const auto [it, added] = copies.try_emplace(&a_material, nullptr);
				if (added) {
					auto& copy = out->materials.emplace_back();
					std::ranges::copy(Port::BytesOf(a_material), copy.begin());
					it->second = &copy;
					for (const std::uint16_t field : WaterScene::kMaterialTextureFields)
						if (auto* texture = Engine::At<RE::NiSourceTexture*>(copy.data(), field); texture && held.insert(texture).second)
							part->textures.emplace_back(texture);
				}
				return it->second;
			};
			out->materials.clear();
			out->shapes.clear();
			out->stamps.clear();
			const auto propertyOf = [](const RE::BSGeometry* a_geometry) -> const RE::BSShaderProperty* {
				const auto* property = a_geometry ? a_geometry->GetGeometryRuntimeData().shaderProperty.get() : nullptr;
				return property && property->GetRTTI() == globals::rtti::BSWaterShaderPropertyRTTI.get() &&
				               !Extensions::GeometryTypeRanged(static_cast<std::uint8_t>(a_geometry->GetType().get())) ?
				           property :
				           nullptr;
			};
			const auto take = [&](const RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_property, std::vector<SceneShape>& a_shapes) {
				auto& shape = a_shapes.emplace_back();
				shape.bound = a_geometry->worldBound;
				shape.cachedStencil = Engine::At<std::uint32_t>(a_property, kCachedStencilPass);
				const auto* alpha = a_geometry->GetGeometryRuntimeData().alphaProperty.get();
				shape.sub = SubPassOf(alpha && alpha->GetAlphaTesting(), a_property->flags.underlying());
				TakeObject(a_geometry, a_property, copyOf, shape.object);
			};
			std::uint32_t tested = 0;
			for (const void* entry : byClaim.undrawn) {
				const auto* geometry = static_cast<const RE::BSGeometry*>(entry);
				const auto* property = propertyOf(geometry);
				if (!property || !reached(geometry))
					continue;
				take(geometry, property, out->shapes);
				const auto& shape = out->shapes.back();
				// Its stencil pass is a wading mask: by the wading flag, or by the id the engine cached.
				if ((shape.object.object.waterFlags & 1u) || shape.cachedStencil - kWadingMaskFirst < 2)
					tested |= WaterTypeBit(shape.object.object.stencilBit);
			}
			for (const void* entry : tested ? std::span<const void* const>(byClaim.drawn) : std::span<const void* const>()) {
				const auto* geometry = static_cast<const RE::BSGeometry*>(entry);  // lifetime-ok: tracked shapes are alive
				const auto* property = propertyOf(geometry);
				const auto* water = static_cast<const RE::BSWaterShaderProperty*>(property);  // lifetime-ok: the live geometry's own
				if (water && (WaterTypeBit(water->unk8C) & tested) && reached(geometry))
					take(geometry, property, out->stamps);
			}
			TracyPlot("CS.DCLF.Water.Undrawn", static_cast<std::int64_t>(out->shapes.size()));
			return part;
		}

		/** @brief A water shape's pass as the main camera's registration would hold it. */
		struct ScenePass
		{
			const SceneShape* shape = nullptr;
			std::uint32_t passEnum = 0;
			std::uint8_t hint = 0;
			bool stamp = false;  // Stamps
		};

		/**
		 * @brief The mask passes that write the water-type bits of claimed water. TESWaterSystem::Update clears the bits and hands them out
		 * again in every update, so DCLF's mask, whose pipelines are fixed, leaves the stencil alone. Only a wading mask reads a bit,
		 * so a_out gets a stamp for each shape in view that DCLF draws, whose bit one of its wading passes tests and that can lie under a
		 * pixel of that pass, and none in other frames.
		 * DCLF's mask is drawn first and the wading passes last (their pass ids are above the plain mask's), as the engine orders them.
		 */
		void Stamps(const SceneShapes& a_scene, const BatchInputs& a_inputs, const Port::FrameInputs& a_port, const RE::NiPoint3& a_eye,
			const ShadowCameras::Planes& a_planes, std::vector<ScenePass>& a_out)
		{
			const auto sphereOf = [](const RE::NiBound& a_bound) {
				return Port::Sphere{ { a_bound.center.x, a_bound.center.y, a_bound.center.z }, a_bound.radius };
			};
			struct Wading
			{
				std::uint32_t bit = 0;
				Port::Sphere sphere;
			};
			static thread_local std::vector<Wading> t_wading;
			t_wading.clear();
			for (const auto& pass : a_out)
				if (pass.passEnum - kWadingMaskFirst < 2)
					if (const auto bit = WaterTypeBit(pass.shape->object.object.stencilBit))
						t_wading.push_back({ bit, sphereOf(pass.shape->bound) });
			if (t_wading.empty())
				return;
			const std::array<float, 3> eye{ a_eye.x, a_eye.y, a_eye.z };
			for (const auto& shape : a_scene.stamps) {
				const std::uint32_t bit = WaterTypeBit(shape.object.object.stencilBit);
				if (Family::Outside(shape.bound, a_planes) || std::ranges::none_of(t_wading, [&](const Wading& a_wading) {
						return a_wading.bit == bit && Port::ShareAPixel(sphereOf(shape.bound), a_wading.sphere, eye);
					}))
					continue;
				const auto passes = Port::DeriveRenderPasses(shape.object.object, kMainRenderMode, a_port);
				const auto& stencil = passes.stencil;
				if (stencil.present && stencil.passEnum < kWadingMaskFirst && stencil.passEnum >= a_inputs.first && stencil.passEnum <= a_inputs.last)
					a_out.push_back({ &shape, stencil.passEnum, stencil.accumulationHint, true });
			}
		}

		/**
		 * @brief The passes the main camera's registration would hold in a batch's range and group: each water shape of the frame ticket
		 * (those DCLF does not draw this frame: refused, or not claimed yet) in the render frame's main frustum (the snapshot's camera,
		 * turned by late look), with GetRenderPasses' passes, in the batch's draw order (technique, then sub-group). None while no
		 * claims are published: DCLF draws no world then. False, with a_why,
		 * without a main camera.
		 */
		bool ScenePasses(const SceneShapes& a_scene, const BatchInputs& a_inputs, const Port::FrameInputs& a_port, std::vector<ScenePass>& a_out, std::string& a_why)
		{
			DCLF_ZONE("CS.DCLF.Water.Native.ScenePasses");
			a_out.clear();
			const auto* view = &Snapshot::FrameCamera::View();
			if (!view->valid) {
				a_why = "the adopted snapshot has no main camera";
				return false;
			}
			RE::NiTransform world;
			world.rotate = view->rotation;
			world.translate = view->position;
			world.scale = 1.0f;
			ShadowCameras::Planes planes;
			ShadowCameras::FrustumPlanes(view->frustum, world, planes);
			// A stop withdraws the claims from the renders at once, also from those of a ticket taken before it.
			if (!Scene::FrameView::Get().FrameClaims())
				return true;
			const bool group10 = a_inputs.group == 10;
			for (const auto& shape : a_scene.shapes) {
				if (Family::Outside(shape.bound, planes))
					continue;
				const auto passes = Port::DeriveRenderPasses(shape.object.object, kMainRenderMode, a_port);
				if (passes.none || passes.localMap)
					continue;
				auto stencil = passes.stencil;
				if (shape.cachedStencil)
					stencil.passEnum = shape.cachedStencil;
				for (const auto& spec : { stencil, passes.surface }) {
					if (!spec.present || spec.passEnum < a_inputs.first || spec.passEnum > a_inputs.last || group10 != (spec.accumulationHint == kGroup10Hint))
						continue;
					a_out.push_back({ &shape, spec.passEnum, spec.accumulationHint });
				}
			}
			if (a_inputs.view == View::Mask)
				Stamps(a_scene, a_inputs, a_port, view->position, planes, a_out);
			std::ranges::stable_sort(a_out, [](const ScenePass& a_left, const ScenePass& a_right) {
				return a_left.passEnum != a_right.passEnum ? a_left.passEnum < a_right.passEnum : a_left.shape->sub < a_right.shape->sub;
			});
			return true;
		}
	}

	namespace
	{
		/** @brief A batch's scene passes, computed once per batch: SceneHasPasses' test and BuildScene share them. Render thread. */
		struct SceneBatch
		{
			std::uint32_t frame = UINT32_MAX;
			std::uint32_t first = 0, last = 0;
			std::int32_t group = -2;
			bool ok = false;
			std::string why;
			std::vector<ScenePass> passes;  // point into the rendered ticket's part, which lives through the frame
		};
		SceneBatch s_sceneBatch;

		const SceneBatch& SceneBatchOf(const BatchInputs& a_inputs, const Port::FrameInputs& a_port)
		{
			auto& batch = s_sceneBatch;
			const auto frame = Family::RenderFrame();
			if (batch.frame == frame && batch.first == a_inputs.first && batch.last == a_inputs.last && batch.group == a_inputs.group)
				return batch;
			batch.frame = frame;
			batch.first = a_inputs.first;
			batch.last = a_inputs.last;
			batch.group = a_inputs.group;
			batch.why.clear();
			batch.passes.clear();
			const auto* part = static_cast<const ScenePart*>(TicketPartOf(TicketPart::WaterScene));
			if (!part) {
				batch.ok = false;
				batch.why = "the frame's ticket holds no water shapes";
				return batch;
			}
			batch.ok = ScenePasses(*part->scene, a_inputs, a_port, batch.passes, batch.why);
			return batch;
		}
	}

	void RegisterSceneCapture()
	{
		RegisterTicketPart(TicketPart::WaterScene, &CaptureSceneShapes);
	}

	bool SceneHasPasses(const BatchInputs& a_inputs)
	{
		const auto& batch = SceneBatchOf(a_inputs, Port::CaptureFrame());
		return !batch.ok || !batch.passes.empty();
	}

	namespace
	{
		/** @brief Draws left out while their program builds or a texture streams in. */
		Family::RefusalLog& LeftOut()
		{
			static Family::RefusalLog log("[DCLF] water: a draw is left out until its program is built and its textures have streamed in");
			return log;
		}
	}

	bool BuildScene(const BatchInputs& a_inputs, std::vector<Draw>& a_draws, Family::Owners& a_owners, std::string& a_why)
	{
		DCLF_ZONE("CS.DCLF.Water.Native.BuildScene");
		a_draws.clear();
		Frame frame;
		if (!frame.Read(a_inputs, a_why))
			return false;
		const auto& batch = SceneBatchOf(a_inputs, frame.port);
		if (!batch.ok) {
			a_why = batch.why;
			return false;
		}
		const auto& passes = batch.passes;
		auto* shader = const_cast<RE::BSShader*>(ShaderPrograms::FamilyShader(Api::ProgramFamily::Water));
		if (!passes.empty() && !shader) {
			a_why = "the engine has not loaded the water shader yet (a later batch takes it)";
			return false;
		}
		Modes modes = frame.start;
		for (const auto& scenePass : passes) {
			// BuildPass reads only the shader and the pass enum of the pass.
			RE::BSRenderPass pass{};
			pass.shader = shader;
			pass.passEnum = scenePass.passEnum;
			pass.accumulationHint = scenePass.hint;
			if (BuildPass(frame, &pass, scenePass.shape->object, scenePass.stamp, modes, a_draws.emplace_back(), a_owners, a_why))
				continue;
			a_why = std::format("pass {:#x}: {}", scenePass.passEnum, a_why);
			if (!Family::DrawnLater(a_why))
				return false;
			// Only this object waits; the rest of the batch is drawn.
			a_draws.pop_back();
			LeftOut().Report(a_inputs.view == View::Mask ? "a mask draw" : "a surface draw", a_why);
			a_why.clear();
		}
		return true;
	}
}
