#include "EnginePorts/Scaleform/Scaleform.h"

#include "Snapshot/EngineReads.h"

#include "Diagnostics/History/MenuTimes.h"
#include "EnginePorts/CodeCheck.h"
#include "EnginePorts/Scaleform/Display.h"
#include "EnginePorts/Scaleform/DueMenu.h"
#include "EnginePorts/Scaleform/GRendererLayout.h"
#include "EnginePorts/Scaleform/Passes.h"
#include "EnginePorts/Scaleform/UiResources.h"
#include "EnginePorts/Scaleform/UiStream.h"
#include "EnginePorts/Scaleform/UiTrace.h"
#include "EnginePorts/Tripwire/ForeignDraws.h"
#include "EnginePorts/Tripwire/Tripwire.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "RenderGraph/Fatal.h"
#include "RenderGraph/Frame/FrameDriver.h"
#include "RenderGraph/Frame/MemoryDemand.h"
#include "RenderGraph/FrameAnchors.h"
#include "RenderGraph/Native/RenderThread.h"
#include "Snapshot/Publication.h"
#include "Snapshot/Retire.h"
#include "Snapshot/UiCommandStream.h"
#include "State.h"
#include "Utils/Clocks.h"
#include "Utils/Game.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "EnginePorts/Scaleform/Translation.h"

namespace RenderGraph::Engine::Scaleform
{
	namespace
	{
		using namespace Translation;

		// ---------------------------------------------------------------------------------------------------------------------
		// The replay: applies a UI stream's commands to the renderer state CS keeps and draws them through the translation
		// (Translation.cpp).

		// Streams the recorder finished, replays started (a repeated render replays its stream again), and GFx calls dropped on a
		// thread that produces no UI. For the capture's UI trace (DescribeCensus).
		std::atomic<std::uint64_t> g_streamsFinished{ 0 }, g_streamsReplayed{ 0 }, g_offProducerCalls{ 0 };

		struct Replay
		{
			RendererState state;
			std::unordered_map<const RE::GTexture*, std::uint32_t> textures;
			std::shared_ptr<const UiStream> stream;
			std::size_t cursor = 0;
			// Where the arrays that state names are in the stream's payload.
			std::optional<std::size_t> vertexAt, indexAt;
			// The target the replayed frame left bound (ReplaySnapshotUi's a_target), or kNONE to read the engine's shadow state.
			RE::RENDER_TARGET target = RE::RENDER_TARGET::kNONE;
		};

		Replay& Replayer()
		{
			static Replay s_replay;
			return s_replay;
		}

		template <class T>
		const T& PayloadAs(const UiStream& a_stream, const UiCommand& a_command, std::size_t a_offset = 0)
		{
			return *reinterpret_cast<const T*>(a_stream.At(a_command) + a_offset);
		}

		void ReplayCommand(Replay& a_replay, const UiStream& a_stream, const UiCommand& a_command)
		{
			auto& state = a_replay.state;
			const auto& c = a_command;
			switch (c.op) {
			case UiOp::Texture:
				a_replay.textures[c.key] = c.Get<UiOp::Texture>().info;
				break;
			case UiOp::BeginDisplay:
				{
					const auto display = c.Get<UiOp::BeginDisplay>();
					const auto& args = PayloadAs<BeginDisplayArgs>(a_stream, c);
					Viewport viewport;
					std::memcpy(&viewport, args.viewport, sizeof(viewport));
					state.videoModeSet = display.videoModeSet;
					const DisplayTargets* targets = display.targets >= 0 ? &a_stream.targets[display.targets] : nullptr;
					// A record-only stream reads the engine's targets here: its recorded entry is GFx's current target, for a
					// shadow state that names none.
					DisplayTargets engine;
					if (display.readsEngineTargets) {
						switch (ReadEngineTargets(engine, true, a_replay.target)) {
						case EngineTargets::Read:
							targets = &engine;
							break;
						case EngineTargets::None:
							targets = nullptr;
							break;
						case EngineTargets::Renderer:
							break;
						}
					}
					TranslateBeginDisplay(state, args.background, viewport, args.x0, args.x1, args.y0, args.y1, targets);
					break;
				}
			case UiOp::EndDisplay:
				TranslateEndDisplay();
				break;
			case UiOp::SetMatrix:
				std::memcpy(state.matrix, a_stream.At(c), sizeof(state.matrix));
				break;
			case UiOp::SetUserMatrix:
				std::memcpy(state.userMatrix, a_stream.At(c), sizeof(state.userMatrix));
				break;
			case UiOp::SetCxform:
				std::memcpy(state.cxform, a_stream.At(c), sizeof(state.cxform));
				break;
			case UiOp::PushBlendMode:
				TranslatePushBlendMode(static_cast<std::uint32_t>(c.Get<UiOp::PushBlendMode>().mode));
				break;
			case UiOp::PopBlendMode:
				TranslatePopBlendMode();
				break;
			case UiOp::SetPerspective3D:
				state.SetPerspective3D(PayloadAs<float[16]>(a_stream, c));
				break;
			case UiOp::SetView3D:
				state.SetView3D(PayloadAs<float[16]>(a_stream, c));
				break;
			case UiOp::SetWorld3D:
				state.world3D = c.size != 0;
				if (state.world3D)
					std::memcpy(state.worldMatrix, a_stream.At(c), sizeof(state.worldMatrix));
				break;
			case UiOp::SetVertexData:
				{
					const auto array = c.Get<UiOp::SetVertexData>();
					state.SetVertexData(array.present ? a_stream.At(c) : nullptr, array.count, array.format);
					a_replay.vertexAt = array.present ? std::optional<std::size_t>(c.payload) : std::nullopt;
					break;
				}
			case UiOp::SetIndexData:
				{
					const auto array = c.Get<UiOp::SetIndexData>();
					state.SetIndexData(array.present ? a_stream.At(c) : nullptr, array.count, array.format);
					a_replay.indexAt = array.present ? std::optional<std::size_t>(c.payload) : std::nullopt;
					break;
				}
			case UiOp::DrawIndexedTriList:
				if (Capturing()) {
					const auto draw = c.Get<UiOp::DrawIndexedTriList>();
					TranslateDrawIndexedTriList(state, draw.base, draw.start, draw.triangles);
				}
				break;
			case UiOp::DrawLineStrip:
				if (Capturing()) {
					const auto draw = c.Get<UiOp::DrawLineStrip>();
					TranslateDrawLineStrip(state, draw.base, draw.lines);
				}
				break;
			case UiOp::LineStyleDisable:
				state.LineStyleDisable();
				break;
			case UiOp::LineStyleColor:
				state.LineStyleColor(c.Get<UiOp::LineStyleColor>().colour);
				break;
			case UiOp::FillStyleDisable:
				state.FillStyleDisable();
				break;
			case UiOp::FillStyleColor:
				state.FillStyleColor(c.Get<UiOp::FillStyleColor>().colour);
				break;
			case UiOp::FillStyleBitmap:
				state.FillStyleBitmap(PayloadAs<FillTexture>(a_stream, c));
				break;
			case UiOp::FillStyleGouraud:
				{
					const auto* textures = &PayloadAs<FillTexture>(a_stream, c);
					const auto gouraud = c.Get<UiOp::FillStyleGouraud>();
					state.FillStyleGouraud(gouraud.type, gouraud.texture0 ? &textures[0] : nullptr, gouraud.texture1 ? &textures[1] : nullptr, gouraud.texture2);
					break;
				}
			case UiOp::DrawBitmaps:
				if (Capturing()) {
					const auto count = c.Get<UiOp::DrawBitmaps>().count;
					const auto* bitmaps = count > 0 ? &PayloadAs<BitmapDesc>(a_stream, c) : nullptr;
					const auto* matrix = &PayloadAs<float>(a_stream, c, sizeof(BitmapDesc) * static_cast<std::size_t>((std::max)(count, 0)));
					TranslateDrawBitmaps(state, bitmaps, count, const_cast<RE::GTexture*>(c.key), matrix);
				}
				break;
			case UiOp::BeginSubmitMask:
				if (Capturing())
					TranslateBeginSubmitMask(state, c.Get<UiOp::BeginSubmitMask>().mode);
				break;
			case UiOp::EndSubmitMask:
				if (Capturing())
					TranslateEndSubmitMask(state);
				break;
			case UiOp::DisableMask:
				if (Capturing())
					TranslateDisableMask(state);
				break;
			case UiOp::DrawBlurRect:
				if (Capturing()) {
					const auto* rects = c.size ? &PayloadAs<float>(a_stream, c) : nullptr;
					TranslateBlurRect(state, const_cast<RE::GTexture*>(c.key), rects, rects ? rects + 4 : nullptr, rects ? rects + 8 : nullptr);
				}
				break;
			case UiOp::DrawColorMatrixRect:
				if (Capturing() && c.size && c.key) {
					const auto* floats = &PayloadAs<float>(a_stream, c);
					CaptureColorMatrix(state, const_cast<RE::GTexture*>(c.key), floats, floats + 4, floats + 8);
				}
				break;
			case UiOp::PushRenderTarget:
				if (Capturing() && c.size) {
					Flush();
					const auto target = c.Get<UiOp::PushRenderTarget>();
					TranslatePushRenderTarget(state, &PayloadAs<float>(a_stream, c),
						PushedTarget{ const_cast<RE::GTexture*>(c.key), target.width, target.height });
				}
				break;
			case UiOp::PopRenderTarget:
				if (TakesPop()) {
					Flush();
					TranslatePopRenderTarget();
				}
				break;
			case UiOp::SetDisplayRenderTarget:
				if (TakesDisplayTarget()) {
					Flush();
					const auto index = c.Get<UiOp::SetDisplayRenderTarget>().targets;
					TranslateSetDisplayTarget(index >= 0 ? &a_stream.targets[index] : nullptr);
				}
				break;
			case UiOp::ForeignLayer:
				// Other plugins' draws made before the next display, which draws them under its movie.
				QueueForeignLayer(Tripwire::ForeignDraws::UiLayerView(c.Get<UiOp::ForeignLayer>().layer));
				break;
			}
		}

		/**
		 * @brief Starts replaying a_stream from its header, so the replay reads nothing the streams before it left. A
		 * display the stream before left open is drawn first.
		 */
		void StartReplay(Replay& a_replay, const std::shared_ptr<const UiStream>& a_stream)
		{
			auto& capture = Current();
			if (capture.active) {
				FinishCapture();
				ClearDisplay();
			}
			// The stream replayed before goes to the retire queue: the GPU may still read the views it holds.
			Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Render, std::exchange(a_replay.stream, a_stream));
			g_streamsReplayed.fetch_add(1, std::memory_order_relaxed);
			Diagnostics::History::MenuTimes::NoteUiDrawn(a_stream->begun);
			a_replay.cursor = 0;
			a_replay.vertexAt = a_replay.indexAt = std::nullopt;
			a_replay.textures.clear();
			a_replay.state = a_stream->header.state;
			capture.blendMode = a_stream->header.blendMode;
			capture.blendStack = a_stream->header.blendStack;
			std::memset(capture.texgen, 0, sizeof(capture.texgen));
		}

		/**
		 * @brief Replays a_stream's commands not replayed yet, through the next EndDisplay when a_oneDisplay. The uploads of this stream
		 * and the ones before it, replayed or not, are applied first. Render owner.
		 */
		void RunReplay(const std::shared_ptr<const UiStream>& a_stream, bool a_oneDisplay = false)
		{
			auto& replay = Replayer();
			if (replay.stream != a_stream)
				StartReplay(replay, a_stream);
			const auto applied = UiResources::ApplyUploads(a_stream->sequence);
			if (UiTrace::On() && replay.cursor == 0)
				UiTrace::Stream(*a_stream, applied);
			replay.state.stream = a_stream.get();
			replay.state.textures = &replay.textures;
			// The display replayed before may have left its arrays set, and the payload may have moved since: a stream drawn display by display
			// is still being recorded.
			if (replay.vertexAt)
				replay.state.vertexData = a_stream->payload.data() + *replay.vertexAt;
			if (replay.indexAt)
				replay.state.indexData = a_stream->payload.data() + *replay.indexAt;
			while (replay.cursor < a_stream->commands.size()) {
				const auto& command = a_stream->commands[replay.cursor++];
				if (UiTrace::On())
					UiTrace::At(replay.cursor - 1, command.op);
				ReplayCommand(replay, *a_stream, command);
				if (a_oneDisplay && command.op == UiOp::EndDisplay)
					break;
			}
		}

		// ---------------------------------------------------------------------------------------------------------------------
		// The recorder: every GRenderer call on the thread that produces the UI becomes a UI stream command, with what
		// it points at copied. Vertex and index arrays and the world matrix are copied at the first draw that reads them, since GFx's
		// memory is valid while set and GFx may write it until the draw.

		struct Recorder
		{
			std::shared_ptr<UiStream> stream;
			StreamHeader next;  // the header the next stream starts with
			std::uint64_t sequence = 0;
			RendererState mirror;  // what GFx set: arrays, styles, matrices, the colour transform
			bool vertexPending = false;
			bool indexPending = false;
			const float* world = nullptr;
			bool worldPending = false;
			float worldValues[16]{};
			// A repeated render's stream (cadence repeat): GFx's calls are not recorded, and this stream is replayed in their place.
			std::shared_ptr<const UiStream> repeat;
			// The last finished stream's sizes: a new stream reserves them, so it does not grow from empty every frame.
			std::size_t commands = 0, payload = 0, textures = 0;
		};

		Recorder& Rec()
		{
			static Recorder s_recorder;
			return s_recorder;
		}

		/** @brief How the DrawInterface this thread runs is drawn. */
		enum class UiMode : std::uint8_t
		{
			None,        // this thread produces no UI: GFx's calls are dropped
			PerDisplay,  // the render owner records and replays each display at its EndDisplay
			RecordOnly,  // recorded only: the UI point replays the whole stream (ReplaySnapshotUi)
		};

		thread_local UiMode t_uiMode = UiMode::None;

		/** @brief The UI mode for a DrawInterface, which is also the scope of other plugins' UI layers (ForeignDraws::BeginUiLayers). */
		struct UiModeScope
		{
			explicit UiModeScope(UiMode a_mode) :
				previous(std::exchange(t_uiMode, a_mode)) {}
			~UiModeScope() { t_uiMode = previous; }
			UiModeScope(const UiModeScope&) = delete;
			UiModeScope& operator=(const UiModeScope&) = delete;
			UiMode previous;
			Tripwire::ForeignDraws::UiLayerScope layers;
		};

		std::atomic<std::uint64_t> g_strayCalls{ 0 };  // GFx calls on the render owner outside DrawInterface
		std::atomic<std::uint64_t> g_otherWork{ 0 };   // engine render work inside a record-only DrawInterface
		std::atomic<std::uint64_t> g_recordOnly{ 0 }, g_perDisplay{ 0 };

		/** @brief Whether GFx's setter calls update the recorder's mirror: inside a DrawInterface this thread produces. */
		bool Mirroring()
		{
			if (t_uiMode != UiMode::None)
				return true;
			// The render owner's GFx calls all come through DrawInterface. One outside it would be lost.
			if (!FrameAnchors::IsRenderOwner())
				g_offProducerCalls.fetch_add(1, std::memory_order_relaxed);
			else if (g_strayCalls.fetch_add(1, std::memory_order_relaxed) == 0)
				logger::warn("[ORG] Scaleform: GFx called the renderer on the render owner outside DrawInterface; the call is not drawn (counted in a capture's UI trace)");
			return false;
		}

		/** @brief Whether GFx's calls are recorded: mirroring, outside a repeated render. */
		bool Recording()
		{
			return Mirroring() && !Rec().repeat;
		}

		/**
		 * @brief The open stream, opened with the header the last one left. Streams are per DrawInterface: its end finishes the one it
		 * opened. UI producer.
		 */
		UiStream& Stream()
		{
			auto& recorder = Rec();
			if (!recorder.stream) {
				recorder.stream = std::make_shared<UiStream>();
				recorder.stream->commands.reserve(recorder.commands);
				recorder.stream->payload.reserve(recorder.payload);
				recorder.stream->textures.reserve(recorder.textures);
				recorder.stream->sequence = ++recorder.sequence;
				recorder.stream->begun = Util::ClockNs();
				recorder.stream->header = recorder.next;
				UiResources::OpenStream(recorder.stream->sequence);
				// The new stream carries its own copies.
				recorder.vertexPending = recorder.mirror.vertexData != nullptr;
				recorder.indexPending = recorder.mirror.indexData != nullptr;
				recorder.worldPending = recorder.world != nullptr;
			}
			return *recorder.stream;
		}

		/** @brief Finishes the open stream: it is immutable from here. Null when none is open. UI producer; nothing is replayed. */
		std::shared_ptr<const UiStream> FinishStream()
		{
			auto& recorder = Rec();
			if (!recorder.stream)
				return nullptr;
			recorder.stream->named.clear();
			recorder.commands = recorder.stream->commands.size();
			recorder.payload = recorder.stream->payload.size();
			recorder.textures = recorder.stream->textures.size();
			recorder.next = recorder.stream->EndState();
			UiResources::CloseStream(recorder.stream->sequence);
			g_streamsFinished.fetch_add(1, std::memory_order_relaxed);
			std::shared_ptr<const UiStream> finished = std::move(recorder.stream);
			recorder.stream.reset();
			return finished;
		}

		void RecordArrays(UiStream& a_stream, bool a_indices)
		{
			auto& recorder = Rec();
			const auto& mirror = recorder.mirror;
			if (recorder.vertexPending) {
				recorder.vertexPending = false;
				const std::size_t size = mirror.vertexData ? static_cast<std::size_t>((std::max)(mirror.vertexCount, 0)) * mirror.vertexStride : 0;
				a_stream.Add<UiOp::SetVertexData>({ .count = mirror.vertexCount, .format = mirror.vertexFormat, .present = mirror.vertexData != nullptr },
					mirror.vertexData, size);
			}
			if (a_indices && recorder.indexPending) {
				recorder.indexPending = false;
				const std::size_t size = mirror.indexData ? static_cast<std::size_t>((std::max)(mirror.indexCount, 0)) * IndexSize(mirror.indexFormat) : 0;
				const std::int32_t format = mirror.indexFormat == DXGI_FORMAT_R16_UINT ? 1 : mirror.indexFormat == DXGI_FORMAT_R32_UINT ? 2 :
				                                                                                                                          0;
				a_stream.Add<UiOp::SetIndexData>({ .count = mirror.indexCount, .format = format, .present = mirror.indexData != nullptr }, mirror.indexData, size);
			}
		}

		/** @brief The world matrix GFx points at, when it changed since the stream last held it. */
		void RecordWorld(UiStream& a_stream)
		{
			auto& recorder = Rec();
			if (!recorder.world || (!recorder.worldPending && std::memcmp(recorder.worldValues, recorder.world, sizeof(recorder.worldValues)) == 0))
				return;
			recorder.worldPending = false;
			std::memcpy(recorder.worldValues, recorder.world, sizeof(recorder.worldValues));
			a_stream.Add(UiOp::SetWorld3D, recorder.worldValues, sizeof(recorder.worldValues));
		}

		/** @brief Names the textures a draw with a_style reads, by ApplyFillStyle's rules. */
		void RecordStyleTextures(UiStream& a_stream, const FillStyle& a_style)
		{
			if (a_style.mode == 2 || a_style.mode == 3)
				a_stream.NoteTexture(a_style.textures[0].texture);
			if (a_style.mode == 3 && a_style.textures[0].texture && static_cast<std::uint32_t>(a_style.gouraudType) - 1u >= 2u)
				a_stream.NoteTexture(a_style.textures[1].texture);
		}

		/** @brief The setter or call with no data. */
		UiCommand& RecordPlain(UiOp a_op)
		{
			return Stream().Add(a_op);
		}

		// ---------------------------------------------------------------------------------------------------------------------
		// The vtable slots. CS takes every D3D1x slot but the destructor: it records every call into the
		// UI stream, draws the stream's replay, and keeps GFx's textures, render targets, target stack and video mode itself
		// (UiResources). The slots
		// that are GFx's base class code (frame and user-data no-ops, event handlers, MakeViewAndPersp3D) stay GFx's.

		void BeginDisplay(void*, const std::uint32_t* a_background, const Viewport* a_viewport, float a_x0, float a_x1, float a_y0, float a_y1)
		{
			const bool renderTexture = (a_viewport->flags & kViewportRenderTexture) != 0;
			if (!Mirroring())
				return;
			// Other plugins' draws made since the last display go under this one. A repeated render cuts them too, and its stream
			// already places the layers.
			const int foreignLayer = renderTexture ? -1 : Tripwire::ForeignDraws::CutUiLayer();
			const bool videoMode = UiResources::VideoModeSet();
			if (videoMode)
				Rec().world = nullptr;  // BeginDisplay resets the world matrix
			if (!Recording())
				return;
			auto& stream = Stream();
			if (foreignLayer >= 0)
				stream.Add<UiOp::ForeignLayer>({ .layer = foreignLayer });
			DisplayTargets targets;
			std::int32_t targetIndex = -1;
			// A record-only producer reads no engine state: the replay reads the engine's targets, and the stream keeps GFx's
			// current target for a shadow state that names none.
			const bool targetsAtReplay = !renderTexture && t_uiMode == UiMode::RecordOnly;
			if (targetsAtReplay ? ReadCurrentTarget(targets) : ReadTargets(targets, renderTexture)) {
				targetIndex = static_cast<std::int32_t>(stream.targets.size());
				stream.targets.push_back(std::move(targets));
			}
			BeginDisplayArgs args{ *a_background, {}, a_x0, a_x1, a_y0, a_y1 };
			std::memcpy(args.viewport, a_viewport, sizeof(args.viewport));
			stream.Add<UiOp::BeginDisplay>({ .targets = targetIndex, .videoModeSet = videoMode, .readsEngineTargets = targetsAtReplay }, &args, sizeof(args));
		}

		void EndDisplay(void*)
		{
			// CS's textures need no release queue: GFx's references and the streams' own keep them.
			if (!Mirroring())
				return;
			auto& recorder = Rec();
			const bool perDisplay = t_uiMode == UiMode::PerDisplay;
			if (recorder.repeat) {
				// A repeated render draws the snapshot's display where GFx ends its own.
				if (perDisplay)
					RunReplay(recorder.repeat, true);
				return;
			}
			RecordPlain(UiOp::EndDisplay);
			if (perDisplay)
				RunReplay(recorder.stream);
		}

		void SetDisplayRenderTarget(void*, void* a_target, bool)
		{
			// SE 82919 sets +0x740 and binds the target's views. CS keeps the target; the replay draws onto it.
			NativeTargets().current = a_target;
			if (!Recording())
				return;
			auto& stream = Stream();
			DisplayTargets targets;
			std::int32_t targetIndex = -1;
			if (ReadTargetViews(a_target, targets)) {
				targetIndex = static_cast<std::int32_t>(stream.targets.size());
				stream.targets.push_back(std::move(targets));
			}
			stream.Add<UiOp::SetDisplayRenderTarget>({ .targets = targetIndex });
		}

		void DrawBlurRect(void*, RE::GTexture* a_source, const float* a_sourceRect, const float* a_destRect, const void* a_params)
		{
			if (!Recording())
				return;
			auto& stream = Stream();
			RecordWorld(stream);
			stream.NoteTexture(a_source);
			const bool valid = a_sourceRect && a_destRect && a_params;
			std::array<std::byte, sizeof(float) * 8 + sizeof(BlurParams)> bytes{};
			if (valid) {
				std::memcpy(bytes.data(), a_sourceRect, sizeof(float) * 4);
				std::memcpy(bytes.data() + sizeof(float) * 4, a_destRect, sizeof(float) * 4);
				std::memcpy(bytes.data() + sizeof(float) * 8, a_params, sizeof(BlurParams));
			}
			stream.Add(UiOp::DrawBlurRect, bytes.data(), valid ? bytes.size() : 0).key = a_source;
		}

		void DrawColorMatrixRect(void*, RE::GTexture* a_source, const float* a_sourceRect, const float* a_destRect, const float* a_matrix)
		{
			const bool valid = a_source && a_sourceRect && a_destRect && a_matrix;
			if (!Recording())
				return;
			auto& stream = Stream();
			RecordWorld(stream);
			stream.NoteTexture(a_source);
			std::array<float, 28> floats{};
			if (valid) {
				std::memcpy(floats.data(), a_sourceRect, sizeof(float) * 4);
				std::memcpy(floats.data() + 4, a_destRect, sizeof(float) * 4);
				std::memcpy(floats.data() + 8, a_matrix, sizeof(float) * 20);
			}
			stream.Add(UiOp::DrawColorMatrixRect, floats.data(), valid ? sizeof(floats) : 0).key = a_source;
		}

		void PushBlendMode(void*, std::uint32_t a_mode)
		{
			if (Recording())
				Stream().Add<UiOp::PushBlendMode>({ .mode = static_cast<std::int32_t>(a_mode) });
		}

		void PopBlendMode(void*)
		{
			if (Recording())
				RecordPlain(UiOp::PopBlendMode);
		}

		void DrawIndexedTriList(void*, std::int32_t a_base, std::int32_t, std::int32_t, std::int32_t a_start, std::int32_t a_triangles)
		{
			if (!Recording())
				return;
			auto& stream = Stream();
			RecordArrays(stream, true);
			RecordWorld(stream);
			RecordStyleTextures(stream, Rec().mirror.fill);
			stream.Add<UiOp::DrawIndexedTriList>({ .base = a_base, .start = a_start, .triangles = a_triangles });
		}

		void DrawLineStrip(void*, std::int32_t a_base, std::int32_t a_lines)
		{
			if (!Recording())
				return;
			auto& stream = Stream();
			RecordArrays(stream, false);
			RecordWorld(stream);
			RecordStyleTextures(stream, Rec().mirror.line);
			stream.Add<UiOp::DrawLineStrip>({ .base = a_base, .lines = a_lines });
		}

		void DrawBitmaps(void*, const BitmapDesc* a_bitmaps, std::int32_t, std::int32_t a_start, std::int32_t a_count, RE::GTexture* a_texture,
			const float* a_matrix, void*)
		{
			if (!Recording())
				return;
			auto& stream = Stream();
			RecordWorld(stream);
			stream.NoteTexture(a_texture);
			const std::int32_t count = a_bitmaps && a_matrix ? (std::max)(a_count, 0) : 0;
			std::vector<std::byte> bytes(sizeof(BitmapDesc) * static_cast<std::size_t>(count) + sizeof(float) * 6);
			if (count)
				std::memcpy(bytes.data(), a_bitmaps + a_start, sizeof(BitmapDesc) * static_cast<std::size_t>(count));
			if (a_matrix)
				std::memcpy(bytes.data() + sizeof(BitmapDesc) * static_cast<std::size_t>(count), a_matrix, sizeof(float) * 6);
			stream.Add<UiOp::DrawBitmaps>({ .count = count }, bytes.data(), bytes.size()).key = a_texture;
		}

		void BeginSubmitMask(void*, std::int32_t a_mode)
		{
			if (Recording())
				Stream().Add<UiOp::BeginSubmitMask>({ .mode = a_mode });
		}

		void EndSubmitMask(void*)
		{
			if (Recording())
				RecordPlain(UiOp::EndSubmitMask);
		}

		void DisableMask(void*)
		{
			if (Recording())
				RecordPlain(UiOp::DisableMask);
		}

		// The pure setters: the recorder's mirror follows GFx (repeated renders too) and the calls are recorded. Nothing is forwarded.

		template <UiOp Op, std::size_t Floats>
		void SetFloats(void*, const float* a_values)
		{
			if (!Mirroring())
				return;
			auto& mirror = Rec().mirror;
			if constexpr (Op == UiOp::SetMatrix)
				std::memcpy(mirror.matrix, a_values, sizeof(mirror.matrix));
			else if constexpr (Op == UiOp::SetUserMatrix)
				std::memcpy(mirror.userMatrix, a_values, sizeof(mirror.userMatrix));
			else if constexpr (Op == UiOp::SetPerspective3D)
				mirror.SetPerspective3D(*reinterpret_cast<const float (*)[16]>(a_values));
			else if constexpr (Op == UiOp::SetView3D)
				mirror.SetView3D(*reinterpret_cast<const float (*)[16]>(a_values));
			if (Recording())
				Stream().Add(Op, a_values, sizeof(float) * Floats);
		}

		void SetCxform(void*, const float* a_cxform)
		{
			if (!Mirroring())
				return;
			std::memcpy(Rec().mirror.cxform, a_cxform, sizeof(Rec().mirror.cxform));
			if (Recording())
				Stream().Add(UiOp::SetCxform, a_cxform, sizeof(float) * 8);
		}

		void SetWorld3D(void*, const float* a_world)
		{
			if (!Mirroring())
				return;
			auto& recorder = Rec();
			recorder.world = a_world;
			if (a_world)
				recorder.worldPending = true;
			else if (Recording())
				RecordPlain(UiOp::SetWorld3D);
		}

		void SetVertexData(void*, const void* a_data, std::int32_t a_count, std::int32_t a_format, void*)
		{
			if (!Mirroring())
				return;
			Rec().mirror.SetVertexData(a_data, a_count, a_format);
			Rec().vertexPending = true;
		}

		void SetIndexData(void*, const void* a_data, std::int32_t a_count, std::int32_t a_format, void*)
		{
			if (!Mirroring())
				return;
			Rec().mirror.SetIndexData(a_data, a_count, a_format);
			Rec().indexPending = true;
		}

		void LineStyleDisable(void*)
		{
			if (!Mirroring())
				return;
			Rec().mirror.LineStyleDisable();
			if (Recording())
				RecordPlain(UiOp::LineStyleDisable);
		}

		void LineStyleColor(void*, const std::uint32_t* a_color)
		{
			if (!Mirroring())
				return;
			Rec().mirror.LineStyleColor(*a_color);
			if (Recording())
				Stream().Add<UiOp::LineStyleColor>({ .colour = *a_color });
		}

		void FillStyleDisable(void*)
		{
			if (!Mirroring())
				return;
			Rec().mirror.FillStyleDisable();
			if (Recording())
				RecordPlain(UiOp::FillStyleDisable);
		}

		void FillStyleColor(void*, const std::uint32_t* a_color)
		{
			if (!Mirroring())
				return;
			Rec().mirror.FillStyleColor(*a_color);
			if (Recording())
				Stream().Add<UiOp::FillStyleColor>({ .colour = *a_color });
		}

		void FillStyleBitmap(void*, const FillTexture* a_texture)
		{
			if (!Mirroring())
				return;
			Rec().mirror.FillStyleBitmap(*a_texture);
			if (Recording())
				Stream().Add(UiOp::FillStyleBitmap, a_texture, sizeof(FillTexture));
		}

		void FillStyleGouraud(void*, std::int32_t a_type, const FillTexture* a_texture0, const FillTexture* a_texture1, const FillTexture* a_texture2)
		{
			if (!Mirroring())
				return;
			Rec().mirror.FillStyleGouraud(a_type, a_texture0, a_texture1, a_texture2 != nullptr);
			if (!Recording())
				return;
			FillTexture textures[2]{};
			if (a_texture0)
				textures[0] = *a_texture0;
			if (a_texture1)
				textures[1] = *a_texture1;
			Stream().Add<UiOp::FillStyleGouraud>(
				{ .type = a_type, .texture0 = a_texture0 != nullptr, .texture1 = a_texture1 != nullptr, .texture2 = a_texture2 != nullptr }, textures, sizeof(textures));
		}

		// The D3D1x renderer's own slots past drawing, which are CS's.

		/** @brief CreateTexture (SE 82832 / AE 84953). */
		RE::GTexture* CreateTexture(void* a_renderer)
		{
			return UiResources::CreateTexture(a_renderer);
		}

		/** @brief CreateTextureYUV (SE 82833 / AE 84954): only GFx's video player asks, and Skyrim does not link it. */
		RE::GTexture* CreateTextureYUV(void*)
		{
			static std::atomic_flag logged;
			if (!logged.test_and_set())
				logger::warn("[ORG] Scaleform: GFx asked for a YUV texture, which CS does not make (the D3D1x renderer's is for GFx's video player)");
			return nullptr;
		}

		/** @brief CreateRenderTarget (SE 82830 / AE 84951). */
		void* CreateRenderTarget(void* a_renderer)
		{
			return UiResources::CreateRenderTarget(a_renderer);
		}

		/** @brief ReleaseTempRenderTargets (SE 82895 / AE 85012). */
		void ReleaseTempRenderTargets(void*, std::uint32_t a_keepPixels)
		{
			UiResources::ReleaseTempTargets(a_keepPixels);
		}

		/** @brief GetRenderCaps (SE 82852 / AE 84973): the D3D1x renderer's caps once a video mode is set. */
		bool GetRenderCaps(void*, std::uint32_t* a_caps)
		{
			if (!UiResources::VideoModeSet())
				return false;
			a_caps[0] = 0xC8F384;  // cap bits
			a_caps[1] = 0x1B;      // blend modes
			a_caps[2] = 0x36B;     // vertex formats
			a_caps[3] = 0x800;     // max texture size
			return true;
		}

		/** @brief CheckFilterSupport (SE 82825 / AE 84948): multi-pass (3) for large or multi-pass blurs, else one pass (1). */
		std::uint32_t CheckFilterSupport(void*, const std::uint8_t* a_params)
		{
			constexpr float kOnePassArea = 32.0f;  // SE 237628
			float blurX = 0.0f, blurY = 0.0f;
			std::uint32_t passes = 0;
			std::memcpy(&blurX, a_params + 4, sizeof(blurX));
			std::memcpy(&blurY, a_params + 8, sizeof(blurY));
			std::memcpy(&passes, a_params + 0xC, sizeof(passes));
			return (passes > 1 || kOnePassArea < blurY * blurX) ? 3u : 1u;
		}

		/** @brief GetRenderStats (SE 82853): CS keeps no D3D1x statistics, so they read zero. */
		void GetRenderStats(void*, std::uint8_t* a_stats, bool)
		{
			if (a_stats)
				std::memset(a_stats, 0, 0x14);
		}

		/** @brief ReleaseResources (SE 82893): CS's objects need no device reset, so nothing is let go. */
		void ReleaseResources(void*)
		{
			static std::atomic_flag logged;
			if (!logged.test_and_set())
				logger::info("[ORG] Scaleform: GFx asked the renderer to release its resources; CS's UI objects stay valid (the device is never reset)");
		}

		/** @brief SetDependentVideoMode (SE 82918 / AE 85033): keeps the engine's device and context, and the video mode is set. */
		void SetDependentVideoMode(void*, ID3D11Device* a_device, ID3D11DeviceContext* a_context, std::uint32_t)
		{
			UiResources::SetVideoMode(a_device, a_context);
		}

		/** @brief ResetVideoMode (SE 82908). */
		bool ResetVideoMode(void*)
		{
			UiResources::ResetVideoMode();
			return true;
		}

		/** @brief GetDisplayStatus (SE 82824): 1 (no video mode) until one is set, then 0. */
		std::uint32_t GetDisplayStatus(void*)
		{
			return UiResources::VideoModeSet() ? 0u : 1u;
		}

		ID3D11Device* GetDevice(void*)
		{
			return UiResources::Device();
		}

		ID3D11DeviceContext* GetContext(void*)
		{
			return UiResources::Context();
		}

		/**
		 * @brief PushRenderTarget, in place of the engine's (SE 82887): the frame is saved and the target becomes current, then the
		 * D3D1x push's vtable calls are made the same way (a camera for the target's frame through GFx's MakeViewAndPersp3D, then
		 * SetView3D, SetPerspective3D and no world matrix), so the stream gets the same commands.
		 */
		void PushRenderTarget(void* a_renderer, const float* a_frame, void* a_target)
		{
			if (!a_frame || !a_target)
				RenderGraph::Fatal("Scaleform", "GFx pushed a render target without a frame or a target");
			const PushedTarget pushed = ReadPushedTarget(a_target);
			auto& targets = NativeTargets();
			auto& recorder = Rec();
			PushedFrame& frame = targets.pushed.emplace_back();
			frame.target = targets.current;
			std::memcpy(frame.view, recorder.mirror.view3D, sizeof(frame.view));
			std::memcpy(frame.perspective, recorder.mirror.perspective3D, sizeof(frame.perspective));
			frame.world = recorder.world;
			targets.current = a_target;
			if (Recording()) {
				auto& stream = Stream();
				stream.NoteTexture(pushed.texture);
				stream.Add<UiOp::PushRenderTarget>({ .width = pushed.width, .height = pushed.height }, a_frame,
						  sizeof(float) * 4)
					.key = pushed.texture;
			}
			// The D3D1x push's field of view and Y flip (SE 291823 holds 55).
			constexpr float kPushFov = 55.0f;
			float view[16]{}, perspective[16]{};
			for (int i = 0; i < 4; ++i)
				view[i * 5] = perspective[i * 5] = 1.0f;
			using MakeViewAndPerspFn = void (*)(void*, const float*, float*, float*, float, bool);
			Original<MakeViewAndPerspFn>(kMakeViewAndPersp3D)(a_renderer, a_frame, view, perspective, kPushFov, true);
			SetFloats<UiOp::SetView3D, 16>(a_renderer, view);
			SetFloats<UiOp::SetPerspective3D, 16>(a_renderer, perspective);
			SetWorld3D(a_renderer, nullptr);
		}

		/** @brief PushTempRenderTarget: CS's port of the D3D1x pool, then the push. */
		RE::GTexture* PushTempRenderTarget(void* a_renderer, const float* a_frame, std::uint32_t a_width, std::uint32_t a_height, bool a_stencil)
		{
			auto* target = UiResources::AcquireTempTarget(a_renderer, a_width, a_height, a_stencil);
			PushRenderTarget(a_renderer, a_frame, target);
			return target->target;
		}

		/**
		 * @brief PopRenderTarget, in place of the engine's (SE 82882): a pooled target lets its depth-stencil go (the flag
		 * PushTempRenderTarget set), the saved target becomes current again and its 3D matrices are set back through the slots.
		 */
		void PopRenderTarget(void* a_renderer)
		{
			auto& targets = NativeTargets();
			if (targets.pushed.empty())
				RenderGraph::Fatal("Scaleform", "GFx popped a render target it never pushed");
			if (UiResources::IsRenderTarget(targets.current)) {
				auto* popped = static_cast<UiResources::RenderTarget*>(targets.current);
				if (popped->pooled && popped->depth) {
					UiResources::Release(popped->depth);
					popped->depth = nullptr;
				}
			}
			const PushedFrame frame = targets.pushed.back();
			targets.pushed.pop_back();
			targets.current = frame.target;
			if (Recording())
				RecordPlain(UiOp::PopRenderTarget);
			SetFloats<UiOp::SetView3D, 16>(a_renderer, frame.view);
			SetFloats<UiOp::SetPerspective3D, 16>(a_renderer, frame.perspective);
			SetWorld3D(a_renderer, frame.world);
		}

		/** @brief Holds the lock the engine draws its movies under (BSScaleformManager's renderer). */
		class MovieLock
		{
		public:
			MovieLock() :
				renderer(RE::BSScaleformManager::GetSingleton()->renderer)
			{
				static const REL::Relocation<void (*)(void*)> lock{ RELOCATION_ID(80605, 82732) };
				lock(renderer);
			}
			~MovieLock()
			{
				static const REL::Relocation<void (*)(void*)> unlock{ RELOCATION_ID(80606, 82733) };
				unlock(renderer);
			}
			MovieLock(const MovieLock&) = delete;
			MovieLock& operator=(const MovieLock&) = delete;

		private:
			void* renderer;
		};

		/**
		* @brief An offscreen menu's PreDisplay. The frame calls it before the world, through the offscreen menus' loop (SE 79948 /
		* AE 82085). It runs at DrawInterface's start instead, inside the UI stage, where its draws are
		* CS's steps. Nothing in the world reads the targets they draw, so the move changes no image.
		* - BookMenu::PreDisplay (SE 50121 / AE 51052): the page copies into kBOOK_TEXT_n and the pages' displays.
		* - MapMenu::PreDisplay (SE 52216 / AE 53103, vtable slot 7): the local map's render while the local map shows (LocalMapRenderer::
		*   Render, SE 16094 / AE 16335): its land and objects and its fog of war into kLOCAL_MAP_SWAP, and ISLocalMap into kLOCAL_MAP.
		*
		* The targets have memory only while their menu is open (MemoryDemand). Both functions draw everything again in every call, and
		* the loop calls them in every frame, so a call before the memory is there is left out and a later one draws it all.
		*
		* In an unpaused update the UI job handles the UI's messages between the loop and DrawInterface, and may close the menu (DueMenu).
		*/
		template <Frame::MemoryDemand::Use Memory>
		struct OffscreenPreDisplay
		{
			static void thunk(void* a_menu)
			{
				if (running || (!FrameAnchors::IsRenderOwner() && !Native::RenderThread::InPreDisplay()))
					return func(a_menu);
				Frame::MemoryDemand::Want(Memory);
				due.Set(a_menu);
			}

			/**
			 * @brief DrawInterface's start: the call the loop left, under the movie lock its loop takes, with the target and depth put back.
			 * a_repeat: a repeated render, whose displays come from the first one's stream.
			 */
			static void RunDue(bool a_repeat = false)
			{
				// The UI job is joined and this is the thread that would handle messages, so the stack stays as it is through the call.
				auto* menu = due.Take(CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton())->menuStack);
				if (!Frame::MemoryDemand::Held(Memory))
					drawn.store(false, std::memory_order_relaxed);
				// A repeat's stream has no displays of a call that was left out.
				if (!menu || !Frame::MemoryDemand::Held(Memory) || (a_repeat && !drawn.load(std::memory_order_relaxed)))
					return;
				// DrawInterface keeps the bound target and depth when one is set, so the pages' targets must not stay bound.
				auto& shadow = CS_ENGINE_READ(ShadowState, RecordTime, RE::BSGraphics::RendererShadowState::GetSingleton())->GetRuntimeData();
				const auto target = shadow.renderTargets[0];
				const auto depth = shadow.depthStencil;
				const auto slice = shadow.depthStencilSlice;
				running = true;
				{
					const MovieLock movies;
					func(menu);
				}
				running = false;
				drawn.store(true, std::memory_order_relaxed);
				if (shadow.renderTargets[0] != target || shadow.depthStencil != depth || shadow.depthStencilSlice != slice) {
					shadow.renderTargets[0] = target;
					shadow.setRenderTargetMode[0] = RE::BSGraphics::SetRenderTargetMode::SRTM_NO_CLEAR;
					shadow.depthStencil = depth;
					shadow.depthStencilSlice = slice;
					shadow.setDepthStencilMode = RE::BSGraphics::SetRenderTargetMode::SRTM_NO_CLEAR;
					shadow.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
				}
			}

			static inline DueMenu due;
			static inline bool running = false;
			/** @brief Whether the menu drew into the memory its targets have now. */
			static inline std::atomic<bool> drawn{ false };
			static inline REL::Relocation<decltype(thunk)> func;
		};
		using BookPreDisplay = OffscreenPreDisplay<Frame::MemoryDemand::Use::Book>;
		using MapPreDisplay = OffscreenPreDisplay<Frame::MemoryDemand::Use::LocalMap>;

		/**
		 * @brief The UI point's render-side work: Upscaling's PostDisplay (the full resolution viewport and camera),
		 * then temporal off until the scope ends. Render owner.
		 */
		struct UiPoint
		{
			UiPoint()
			{
				auto& upscaling = globals::features::upscaling;
				if (upscaling.loaded)
					upscaling.PostDisplay();
				globals::state->UpdateSharedData(false);
				temporal = Util::GetTemporal();
				Util::SetTemporal(false);
			}
			~UiPoint() { Util::SetTemporal(temporal); }
			UiPoint(const UiPoint&) = delete;
			UiPoint& operator=(const UiPoint&) = delete;
			bool temporal = false;
		};

		/** @brief SetOffscreenDraw's, from install on. */
		void (*g_offscreenDraw)(bool) = nullptr;

		/**
		 * @brief Whether the render owner's DrawInterface for a_snapshot records only and the UI point replays after it: a game update's
		 * unpaused world frame without the map or a menu's 3D scene, by the snapshot and by the UI at DrawInterface's start, and no
		 * offscreen PreDisplay due. In those only GFx records inside DrawInterface. Other
		 * frames (menus that pause, the map, the book, loading screens, frame-only snapshots) have menu scenes, ImageSpace effects or
		 * PreDisplay draws recorded inline, so each display is replayed at its EndDisplay to keep their order.
		 */
		bool RecordOnlyFrame(const Snapshot::FrameSnapshot& a_snapshot);

		/**
		 * @brief The menus' 3D scenes the engine lists (UI3DSceneManager's light schemes, the last one current) and the menus on the stack,
		 * as one number. 0 without a current scheme, and for a loading screen's, which MenuSceneUp answers for itself.
		 */
		std::uint64_t MenuScenesKey();

		/**
		 * @brief Which listed menu scenes are really drawn. A plugin that starts a second scene inside a menu makes the engine forget the
		 * menu's own when both end, and that scheme stays current with nothing left to draw it. Every menu with a scene calls
		 * UI3DSceneManager::Render from each DrawInterface, so an inline DrawInterface without a call says the list is a leftover, until the
		 * list or the menus change. Game updates only, on the game thread.
		 */
		struct MenuSceneUse
		{
			std::uint64_t leftover = 0;  // MenuScenesKey's value that drew no scene. 0: none
			std::uint64_t drawn = 0;     // the last value that drew one. It is never a leftover, so a scene drawn now and then keeps its frames
			bool asked = false;          // a scene was asked for in the DrawInterface that runs
		};
		MenuSceneUse g_menuSceneUse;

		struct DrawInterface
		{
			/**
			 * @brief MenuManager::DrawInterface (SE 79947 / AE 82084). Its UI stream goes into the snapshot being built in a
			 * game update (Snapshot::Building), else into the frame-only snapshot the frame adopted (a loading screen's on the serving
			 * thread, a main-thread frame outside Main::Update).
			 */
			static void thunk(void* a_manager)
			{
				// Another plugin's redirect of DrawFrame's interface call, called by CS's game frame after the interface's record.
				if (Native::RenderThread::InInterfaceRedirect())
					return;
				if (!FrameAnchors::IsRenderOwner())
					return func(a_manager);
				const auto snapshot = Snapshot::InGameUpdate() ? Snapshot::Building() : Snapshot::Current();
				if (snapshot && RecordOnlyFrame(*snapshot)) {
					RecordOnly(a_manager, *snapshot);
					ReplaySnapshotUi(*snapshot);
					return;
				}
				PerDisplay(a_manager, snapshot.get());
			}

			/**
			 * @brief Records GFx's calls into a_snapshot's holder and replays nothing. A snapshot whose stream is set already is a
			 * repeated render (cadence repeat): GFx draws again and nothing is recorded. UI producer.
			 */
			static void RecordOnly(void* a_manager, const Snapshot::FrameSnapshot& a_snapshot, void (*a_body)(void*) = nullptr)
			{
				const auto body = a_body ? a_body : func.get();
				const auto& holder = a_snapshot.ui;
				if (!holder)
					RenderGraph::Fatal("Scaleform", "a record-only DrawInterface for a snapshot without a UI stream holder");
				if (g_recordOnly.fetch_add(1, std::memory_order_relaxed) == 0)
					logger::info("[ORG] Scaleform: first record-only DrawInterface (snapshot {}): GFx's calls are recorded, the UI point replays them after it",
						a_snapshot.id);
				auto& recorder = Rec();
				const UiModeScope mode(UiMode::RecordOnly);
				if (auto repeat = holder->Get()) {
					recorder.repeat = std::move(repeat);
					body(a_manager);
					recorder.repeat.reset();
					return;
				}
				body(a_manager);
				if (auto finished = FinishStream())
					holder->Set(std::move(finished));
			}

			/**
			 * @brief The render owner records and replays each display at its EndDisplay, the tail at the end, inside the UI point. A
			 * repeated render (the snapshot's stream is set) records nothing and draws each display from the snapshot's stream where GFx
			 * ends its own. Menu scenes and the interface's ImageSpace effects run where DrawInterface calls them, between the displays.
			 */
			static void PerDisplay(void* a_manager, const Snapshot::FrameSnapshot* a_snapshot)
			{
				g_perDisplay.fetch_add(1, std::memory_order_relaxed);
				const UiPoint point;
				auto& recorder = Rec();
				auto& replay = Replayer();
				const Snapshot::UiCommandStream* holder = a_snapshot ? a_snapshot->ui.get() : nullptr;
				const auto repeat = holder ? holder->Get() : nullptr;
				if (repeat) {
					recorder.repeat = repeat;
					// The replay starts again from the stream's header.
					Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Render, std::exchange(replay.stream, nullptr));
				}
				{
					const UiModeScope mode(UiMode::PerDisplay);
					if (g_offscreenDraw)
						g_offscreenDraw(static_cast<bool>(MapPreDisplay::due) || (a_snapshot && a_snapshot->menus.map));
					BookPreDisplay::RunDue(repeat != nullptr);
					MapPreDisplay::RunDue(repeat != nullptr);
					const bool update = Snapshot::InGameUpdate();
					const std::uint64_t scenes = update ? MenuScenesKey() : 0;
					if (update)
						g_menuSceneUse.asked = false;
					func(a_manager);
					if (scenes && !g_menuSceneUse.asked && scenes != g_menuSceneUse.drawn && std::exchange(g_menuSceneUse.leftover, scenes) != scenes)
						logger::info("[ORG] Scaleform: a menu's 3D scene is still listed, but no menu draws it: the interface is recorded alone again");
				}
				if (repeat) {
					RunReplay(repeat);
					recorder.repeat.reset();
					return;
				}
				if (recorder.stream)
					RunReplay(recorder.stream);
				auto finished = FinishStream();
				if (finished && holder)
					holder->Set(std::exchange(finished, nullptr));
				// A stream no snapshot took still went to the GPU through its replay.
				Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Render, std::move(finished));
			}

			static inline REL::Relocation<decltype(thunk)> func;
		};

		std::uint64_t MenuScenesKey()
		{
			const auto* manager = CS_ENGINE_READ(UI, CapturePoint, RE::UI3DSceneManager::GetSingleton());
			const auto* ui = CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton());
			if (!manager || !ui)
				return 0;
			const auto& schemes = manager->GetSchemeData();
			if (schemes.currentlightScheme == RE::INTERFACE_LIGHT_SCHEME::kJournal || schemes.currentlightScheme == RE::INTERFACE_LIGHT_SCHEME::kLoading)
				return 0;
			std::uint64_t key = 0xcbf29ce484222325ull;
			const auto add = [&key](std::uint64_t a_value) { key = (key ^ a_value) * 0x100000001b3ull; };
			add(static_cast<std::uint64_t>(schemes.currentlightScheme));
			add(schemes.lightSchemes.size());
			for (const auto scheme : schemes.lightSchemes)
				add(static_cast<std::uint64_t>(scheme));
			for (const auto& menu : ui->menuStack)
				add(reinterpret_cast<std::uintptr_t>(menu.get()));
			return key ? key : 1;
		}

		/**
		 * @brief Whether a menu's 3D scene can draw in this DrawInterface: UI3DSceneManager::Render draws only the current light scheme's
		 * scene, and a menu makes its scheme current when it is made and takes it back when it is destroyed (0 is none). The loading
		 * menu also pushes the Mist Menu's scheme and never takes it back, so after a load that scheme stays current without a scene, and
		 * the Mist Menu itself answers for it. The pause count is no answer: a load door opens the Mist Menu, which doesn't pause, some
		 * updates before its load starts. A scheme that a plugin left behind is told by what the menus draw (MenuSceneUse).
		 */
		bool MenuSceneUp()
		{
			const auto* manager = CS_ENGINE_READ(UI, CapturePoint, RE::UI3DSceneManager::GetSingleton());
			if (!manager)
				return false;
			const auto scheme = manager->GetSchemeData().currentlightScheme;
			if (scheme == RE::INTERFACE_LIGHT_SCHEME::kLoading)
				return RE::MistMenu::GetSingleton() != nullptr;
			return scheme != RE::INTERFACE_LIGHT_SCHEME::kJournal && MenuScenesKey() != g_menuSceneUse.leftover;
		}

		bool RecordOnlyFrame(const Snapshot::FrameSnapshot& a_snapshot)
		{
			if (!Snapshot::InGameUpdate() || a_snapshot.kind != Snapshot::FrameKind::World || a_snapshot.menus.paused || a_snapshot.menus.map ||
				BookPreDisplay::due || MapPreDisplay::due)
				return false;
			// A menu the update's UI jobs opened after the capture draws in this DrawInterface already (its first frame), so the menus
			// are asked again here. The UI is game state and DrawInterface's start is a capture point.
			auto* ui = CS_ENGINE_READ(UI, CapturePoint, RE::UI::GetSingleton());
			return ui && !ui->GameIsPaused() && !ui->IsMenuOpen(RE::MapMenu::MENU_NAME) && !MenuSceneUp();
		}

		/** @brief Stops the game when a slot holds another function of the game: the slots CS replaces are then not the ones it knows. A plugin's hook passes. */
		void CheckRenderer(void* const* a_vtable)
		{
			const std::pair<Slot, REL::RelocationID> checks[] = {
				{ kBeginDisplay, REL::RelocationID(82819, 84942) },
				{ kEndDisplay, REL::RelocationID(82841, 84962) },
				{ kDrawIndexedTriList, REL::RelocationID(82838, 84959) },
				{ kDrawBitmaps, REL::RelocationID(82835, 84956) },
				{ kBeginSubmitMask, REL::RelocationID(82820, 84943) },
			};
			for (const auto& [slot, id] : checks)
				if (const auto held = reinterpret_cast<std::uintptr_t>(a_vtable[slot]); held != id.address() && !CodeCheck::IsHook(held))
					RenderGraph::Fatal("Scaleform", fmt::format("the renderer is not the GRendererD3D1x CS knows: its {} is another function", magic_enum::enum_name(slot)));
		}

		/** @brief Puts CS's vtable on the renderer, a copy of its own with CS's slots. */
		void Wrap(void* a_renderer)
		{
			auto** vtable = *static_cast<void***>(a_renderer);
			CheckRenderer(vtable);
			std::memcpy(g_original.data(), vtable - 1, sizeof(g_original));
			g_vtable = g_original;
			auto set = [](Slot a_slot, auto a_function) {
				auto& entry = g_vtable[a_slot + 1];
				if (const auto held = reinterpret_cast<std::uintptr_t>(entry); CodeCheck::IsHook(held))
					logger::warn("[ORG] Scaleform: {} has a hook on the renderer's {}; Community Shaders draws the menus itself, so that hook does not run",
						CodeCheck::ModuleName(held), magic_enum::enum_name(a_slot));
				entry = reinterpret_cast<void*>(a_function);
			};
			set(kSetDisplayRenderTarget, &SetDisplayRenderTarget);
			set(kPushRenderTarget, &PushRenderTarget);
			set(kPopRenderTarget, &PopRenderTarget);
			set(kPushTempRenderTarget, &PushTempRenderTarget);
			set(kBeginDisplay, &BeginDisplay);
			set(kEndDisplay, &EndDisplay);
			set(kPushBlendMode, &PushBlendMode);
			set(kPopBlendMode, &PopBlendMode);
			set(kDrawIndexedTriList, &DrawIndexedTriList);
			set(kDrawLineStrip, &DrawLineStrip);
			set(kDrawBitmaps, &DrawBitmaps);
			set(kBeginSubmitMask, &BeginSubmitMask);
			set(kEndSubmitMask, &EndSubmitMask);
			set(kDisableMask, &DisableMask);
			set(kDrawBlurRect, &DrawBlurRect);
			set(kDrawColorMatrixRect, &DrawColorMatrixRect);
			set(kSetMatrix, &SetFloats<UiOp::SetMatrix, 6>);
			set(kSetUserMatrix, &SetFloats<UiOp::SetUserMatrix, 6>);
			set(kSetCxform, &SetCxform);
			set(kSetPerspective3D, &SetFloats<UiOp::SetPerspective3D, 16>);
			set(kSetView3D, &SetFloats<UiOp::SetView3D, 16>);
			set(kSetWorld3D, &SetWorld3D);
			set(kSetVertexData, &SetVertexData);
			set(kSetIndexData, &SetIndexData);
			set(kLineStyleDisable, &LineStyleDisable);
			set(kLineStyleColor, &LineStyleColor);
			set(kFillStyleDisable, &FillStyleDisable);
			set(kFillStyleColor, &FillStyleColor);
			set(kFillStyleBitmap, &FillStyleBitmap);
			set(kFillStyleGouraud, &FillStyleGouraud);
			// And the renderer's own slots: textures, targets and the video mode are CS's.
			UiResources::Install();
			set(kGetRenderCaps, &GetRenderCaps);
			set(kCreateTexture, &CreateTexture);
			set(kCreateTextureYUV, &CreateTextureYUV);
			set(kCreateRenderTarget, &CreateRenderTarget);
			set(kReleaseTempRenderTargets, &ReleaseTempRenderTargets);
			set(kCheckFilterSupport, &CheckFilterSupport);
			set(kGetRenderStats, &GetRenderStats);
			set(kReleaseResources, &ReleaseResources);
			set(kSetDependentVideoMode, &SetDependentVideoMode);
			set(kResetVideoMode, &ResetVideoMode);
			set(kGetDisplayStatus, &GetDisplayStatus);
			set(kGetDevice, &GetDevice);
			set(kGetContext, &GetContext);
			g_ownsRenderer.store(true, std::memory_order_release);
			*static_cast<void***>(a_renderer) = g_vtable.data() + 1;
			logger::info("[ORG] Scaleform: the renderer has CS's vtable; it records the UI stream, whose replay is drawn on the render graph");
		}

		/** @brief The renderer's factory, SE 82831 / AE 84952, called by BSScaleformManager::InitRenderer (SE 80603 / AE 82730). */
		struct CreateRenderer
		{
			static void* thunk()
			{
				void* renderer = func();
				if (renderer)
					Wrap(renderer);
				return renderer;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	}

	bool OpenStreamDrew(const RE::GTexture* a_texture, const float (&a_uv)[4])
	{
		// Only the thread that records the UI may look at its stream.
		if (t_uiMode == UiMode::None || !Rec().stream)
			return false;
		const auto& stream = *Rec().stream;
		const auto named = stream.named.find(a_texture);
		if (named == stream.named.end())
			return false;
		const auto view = ReadTextureInfo(a_texture).view;
		if (stream.textures[named->second].view != view)
			return false;
		// Back to where the stream first named the texture with this view.
		for (auto it = stream.commands.rbegin(); it != stream.commands.rend(); ++it) {
			if (it->key != a_texture)
				continue;
			if (it->op == UiOp::Texture && stream.textures[it->Get<UiOp::Texture>().info].view != view)
				return false;
			if (it->op != UiOp::DrawBitmaps)
				continue;
			const auto count = it->Get<UiOp::DrawBitmaps>().count;
			const auto* bitmaps = count > 0 ? &PayloadAs<BitmapDesc>(stream, *it) : nullptr;
			for (std::int32_t i = 0; i < count; ++i) {
				const auto& uv = bitmaps[i].texCoords;
				if (uv[0] < a_uv[2] && uv[2] > a_uv[0] && uv[1] < a_uv[3] && uv[3] > a_uv[1])
					return true;
			}
		}
		return false;
	}

	void Install()
	{
		logger::info("[ORG] Scaleform: hooking the renderer's factory");
		stl::detour_thunk<CreateRenderer>(REL::RelocationID(82831, 84952));
		stl::detour_thunk<DrawInterface>(REL::RelocationID(79947, 82084));
		stl::detour_thunk<BookPreDisplay>(REL::RelocationID(50121, 51052));
		// MapMenu::PreDisplay is a jump into its local map menu's, so the vtable slot is replaced.
		REL::Relocation<std::uintptr_t> mapMenu{ RE::VTABLE_MapMenu[0] };
		MapPreDisplay::func = mapMenu.write_vfunc(7, MapPreDisplay::thunk);
		if (!DrawInterface::func.address() || !BookPreDisplay::func.address())
			RenderGraph::Fatal("Scaleform", "DrawInterface or BookMenu::PreDisplay could not be hooked");
	}

	bool BookPagesDrawn()
	{
		return !BookPreDisplay::func.address() || BookPreDisplay::drawn.load(std::memory_order_relaxed);
	}

	bool OwnsRenderer()
	{
		return g_ownsRenderer.load(std::memory_order_acquire);
	}

	std::string DescribeCensus()
	{
		auto& counters = Count();
		std::string out;
		{
			std::scoped_lock lock(counters.mutex);
			out += fmt::format("  displays: {} on the graph, {} with draws left out, {} not on the graph; {} graph segments ({} into scratch images)\n",
				counters.graph.load(), counters.mixed.load(), counters.lost.load(), counters.segments.load(), counters.scratchSegments.load());
			for (const auto& [reason, count] : counters.reasons)
				out += fmt::format("  left out or lost: {} x {}\n", count, reason);
		}
		out += fmt::format("  seen: {} 3D draws, {} blur filters, {} colour matrices, {} pushed targets, {} display target switches\n", counters.draws3D.load(),
			counters.blurs.load(), counters.colorMatrices.load(), counters.pushes.load(), counters.displayTargets.load());
		out += fmt::format(
			"  streams: {} finished, {} replays started; DrawInterface {} record-only, {} per display; {} GFx calls on the render owner outside DrawInterface, "
			"{} on other threads outside a UI producer (dropped); {} engine render calls inside a record-only DrawInterface\n",
			g_streamsFinished.load(), g_streamsReplayed.load(), g_recordOnly.load(), g_perDisplay.load(), g_strayCalls.load(), g_offProducerCalls.load(), g_otherWork.load());
		out += fmt::format("  {}\n", Passes::DescribeInstances());
		out += fmt::format("  uploads: next stream {}, applied through stream {}; {} textures given new memory after a draw read them\n", UiResources::UploadSequence(),
			UiResources::AppliedSequence(), UiResources::NewVersions());
		return out;
	}

	namespace
	{
		/** @brief Marks the thread's allocations as the UI's for a scope, as DrawInterface does: the context id in the executable's TLS block. */
		class UiMemoryContext
		{
		public:
			UiMemoryContext()
			{
				constexpr std::uint32_t kUiContext = 0x46;
				constexpr std::size_t kContextInTls = 0x768;
				static const REL::Relocation<std::uint32_t*> tlsIndex{ RELOCATION_ID(528600, 415542) };
				auto* const* tls = reinterpret_cast<std::byte* const*>(__readgsqword(0x58));  // the thread's TLS blocks, one a module
				context = reinterpret_cast<std::uint32_t*>(tls[*tlsIndex.get()] + kContextInTls);
				saved = std::exchange(*context, kUiContext);
			}
			~UiMemoryContext() { *context = saved; }
			UiMemoryContext(const UiMemoryContext&) = delete;
			UiMemoryContext& operator=(const UiMemoryContext&) = delete;

		private:
			std::uint32_t* context;
			std::uint32_t saved;
		};

		/**
		* @brief MenuManager::DrawInterface's display loop (AE 82084) without its render state. The engine's loop: the TLS memory
		* context of the UI, the movie lock, the menu stack lock (SE 525557 / AE 412033), then from the topmost menu that hides the ones below
		* it (kTopmostRenderedMenu) or the bottom up to the top, each menu's PostDisplay (vfunc +0x30), then the render pass free list's returns
		* (SE 100722 / AE 107502). Left out: the per-frame buffers, the target and depth binds, ApplyState, each menu's viewport, VParams
		* at 1, and the ISCopy into the framebuffer when the bound target is not it (ReplaySnapshotUi ports the binds' rule).
		*/
		void DisplayMenus(void* a_ui)
		{
			auto* ui = static_cast<RE::UI*>(a_ui);
			if (!ui->GetRuntimeData().menuSystemVisible)
				return;
			const UiMemoryContext context;
			static const REL::Relocation<RE::BSSpinLock*> stackLock{ RELOCATION_ID(525557, 412033) };
			{
				const MovieLock movies;
				const RE::BSSpinLockGuard guard(*stackLock.get());
				auto& stack = ui->menuStack;
				if (!stack.empty()) {
					std::uint32_t first = stack.size() - 1;
					while (first > 0 && !stack[first]->TopmostRenderedMenu())
						--first;
					for (std::uint32_t i = first; i < stack.size(); ++i)
						if (const auto& menu = stack[i]) {
							// A plugin's PostDisplay hook may also draw from its Present hook, which can run on another thread.
							constexpr std::size_t kPostDisplay = 6;
							const auto* postDisplay = (*reinterpret_cast<void* const* const*>(menu.get()))[kPostDisplay];
							const auto serial = Tripwire::ForeignDraws::SerializeForeignHook(postDisplay);
							menu->PostDisplay();
						}
				}
			}
			static const REL::Relocation<void (*)()> returnPasses{ RELOCATION_ID(100722, 107502) };
			returnPasses();
		}
	}

	void ProduceUi(RE::UI* a_ui)
	{
		const auto& snapshot = Snapshot::Building();
		if (!snapshot)
			RenderGraph::Fatal("Scaleform", "a game-side UI producer before the first game update's snapshot");
		DrawInterface::RecordOnly(a_ui, *snapshot, &DisplayMenus);
	}

	bool RecordsUiOnly(const Snapshot::FrameSnapshot& a_snapshot)
	{
		return RecordOnlyFrame(a_snapshot);
	}

	void ReplaySnapshotUi(const Snapshot::FrameSnapshot& a_snapshot, RE::RENDER_TARGET a_target)
	{
		if (!FrameAnchors::IsRenderOwner())
			RenderGraph::Fatal("Scaleform", "the UI point's replay off the render owner");
		const UiPoint point;
		// DrawInterface's binds before its displays: no bound target means kMAIN. The record-only stream reads the targets here.
		if (auto* shadow = globals::game::shadowState; shadow && a_target == RE::RENDER_TARGET::kNONE) {
			auto& rss = shadow->GetRuntimeData();
			if (static_cast<std::int32_t>(rss.renderTargets[0]) == -1) {
				rss.renderTargets[0] = static_cast<std::remove_cvref_t<decltype(rss.renderTargets[0])>>(RE::RENDER_TARGET::kMAIN);
				rss.setRenderTargetMode[0] = RE::BSGraphics::SetRenderTargetMode::SRTM_NO_CLEAR;
				rss.stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
			}
		}
		// The map menu's frames are never recorded alone (RecordOnlyFrame).
		if (g_offscreenDraw)
			g_offscreenDraw(false);
		const auto stream = a_snapshot.ui ? a_snapshot.ui->Get() : nullptr;
		if (!stream)
			return;
		auto& replay = Replayer();
		// The replay starts from the stream's header, a repeated render's too.
		Snapshot::Retire::AfterThisFrame(Snapshot::Retire::Lane::Render, std::exchange(replay.stream, nullptr));
		replay.target = a_target;
		RunReplay(stream);
	}

	bool InMapPreDisplay()
	{
		return MapPreDisplay::running;
	}

	void SetOffscreenDraw(void (*a_draw)(bool a_mapMenu))
	{
		g_offscreenDraw = a_draw;
	}

	bool BeginMenuScene()
	{
		if (t_uiMode != UiMode::None && Snapshot::InGameUpdate()) {
			g_menuSceneUse.asked = true;
			g_menuSceneUse.drawn = MenuScenesKey();
			g_menuSceneUse.leftover = 0;
		}
		NoteOtherUiWork("a menu scene");
		return t_uiMode != UiMode::RecordOnly;
	}

	void NoteOtherUiWork(const char* a_what)
	{
		if (t_uiMode != UiMode::RecordOnly)
			return;
		if (g_otherWork.fetch_add(1, std::memory_order_relaxed) == 0)
			logger::warn("[ORG] Scaleform: {} inside a record-only DrawInterface: it draws before the UI point's displays instead of between them (counted in a capture's UI trace)", a_what);
	}
}
