#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <source_location>

/**
* @brief The live-read detector. CS reads engine singletons through CS_ENGINE_READ, which counts each read at its call site. A read inside
* a CaptureScope is a capture. Any other is a live read, which native's frame should not make. CS_SNAPSHOT_DETECT=1 logs the table at exit
* and at each load.
*
* Development builds also check a live read against the thread that makes it (Site::Misplaced), log each site once and list the sites in
* the test report. A release build counts nothing.
*/
namespace Snapshot::EngineReads
{
	enum class Object : std::uint8_t
	{
		Sky,                 // RE::Sky, its weather and climate
		TES,                 // RE::TES, cells and the land
		Player,              // RE::PlayerCharacter
		Camera,              // RE::PlayerCamera, the world root camera, NiCamera state
		ShadowState,         // BSGraphics::RendererShadowState
		GraphicsState,       // BSGraphics::State
		Renderer,            // BSGraphics::Renderer and its render targets
		ShaderManagerState,  // BSShaderManager::State
		Accumulator,         // the current BSShaderAccumulator
		Shaders,             // the engine's current shaders, state flags and BSUtilityShader
		Timer,               // BSTimer and the game time globals
		Calendar,            // RE::Calendar
		Ini,                 // INI and game setting collections, GetINISetting
		UI,                  // RE::UI, MenuControls, MenuTopicManager
		ImageSpace,          // ImageSpaceManager
		Water,               // TESWaterSystem
		Data,                // TESDataHandler, ProcessLists, the grass manager and other game data
		BoundState,          // GPU state the engine bound to the D3D11 context
		ShadowLights,        // ShadowSceneNode's shadow lights: their NiLights, descriptors, cameras and the selection's results
		Scene,               // a walk of the scene graph: nodes, geometry, properties and materials (counted once per walk)
		Count
	};

	enum class Category : std::uint8_t
	{
		CapturePoint,  // in a hook that captures game state, scattered across the engine's render sequence
		RecordTime,    // while CS records its frame (commits, passes, feature draw code)
		BoundState,    // what the engine bound to the D3D11 context
		Other,         // setup, settings UI, load-time work, game-thread work outside the frame's recording
		Count
	};

	/** @brief RenderGraph::Frame::Kind's values. */
	inline constexpr std::uint32_t kKinds = 5;
	inline constexpr std::array<const char*, kKinds> kKindKeys{ "world", "frozen_world", "main_menu", "loading", "bink" };
	/** @brief 0 for the thread that began the current frame, 1 for any other. */
	inline constexpr std::uint32_t kThreads = 2;

	/** @brief The parts of a native world frame on the render thread: the frame driver's recording, and the Present hook's body. */
	enum class Half : std::uint8_t
	{
		Record,
		FrameEnd,
		Count
	};
	inline constexpr std::uint32_t kHalves = static_cast<std::uint32_t>(Half::Count);

	/** @brief One call site's counters, listed at its first read. */
	struct Site
	{
		constexpr Site(Object a_object, Category a_category, std::source_location a_where) noexcept :
			where(a_where), object(a_object), category(a_category) {}
		Site(const Site&) = delete;
		Site& operator=(const Site&) = delete;

#ifdef CS_RELEASE_PROFILE
		void Count() noexcept {}
#else
		void Count() noexcept;
#endif
		/** @brief Every thread and kind. */
		std::uint64_t Live() const noexcept;
		/**
		* @brief Whether a live read here is on the wrong side of native's split frame: the render side reads an object the game update writes,
		* whatever the tag says, or the game side makes a read tagged as part of CS's recording. False while one thread runs both sides.
		*/
		bool Misplaced() const noexcept;

		std::source_location where;
		Object object;
		Category category;
		std::atomic<bool> listed{ false };
		Site* next = nullptr;
		std::atomic<std::uint64_t> captured{ 0 };
		std::atomic<std::uint64_t> ui{ 0 };          // live reads inside the ImGui frame
		std::atomic<std::uint64_t> half[kHalves]{};  // live reads in world frames inside a RenderHalfScope, outside the ImGui frame
		std::atomic<std::uint64_t> frameStart{ 0 };  // live reads inside a FrameStartScope
		std::atomic<bool> warned{ false };           // a live camera read in the record half was logged
		std::atomic<std::uint64_t> misplaced{ 0 };   // development builds
		std::atomic<std::uint64_t> live[kThreads][kKinds]{};
	};

	/** @brief Reads on this thread are captures while one is alive. Nests. */
	class CaptureScope
	{
	public:
		CaptureScope() noexcept;
		~CaptureScope();
		CaptureScope(const CaptureScope&) = delete;
		CaptureScope& operator=(const CaptureScope&) = delete;
	};

	/** @brief Live reads on this thread count as a_half's while one is alive. The innermost wins. */
	class RenderHalfScope
	{
	public:
		explicit RenderHalfScope(Half a_half) noexcept;
		~RenderHalfScope();
		RenderHalfScope(const RenderHalfScope&) = delete;
		RenderHalfScope& operator=(const RenderHalfScope&) = delete;

	private:
		std::uint8_t outer;
	};

	bool InCapture() noexcept;

	/** @brief Around DCLF's render half, so the table shows what it still reads of the engine. Nests. */
	class FrameStartScope
	{
	public:
		FrameStartScope() noexcept;
		~FrameStartScope();
		FrameStartScope(const FrameStartScope&) = delete;
		FrameStartScope& operator=(const FrameStartScope&) = delete;
	};

	/** @brief Around the ImGui frame on this thread (GameThread::UiFrameScope). Nests. */
	void EnterUiFrame() noexcept;
	void LeaveUiFrame() noexcept;

	bool InUiFrame() noexcept;

	/** @brief Renderer::Begin, before the frame's work, on the render thread. a_kind is RenderGraph::Frame::Kind. Then calls g_frameObserver. */
	void BeginFrame(std::uint8_t a_kind) noexcept;

	/** @brief The engine-render detector sets it; null without one. */
	inline constinit std::atomic<void (*)(std::uint8_t a_previous, std::uint8_t a_kind) noexcept> g_frameObserver{ nullptr };

	/** @brief For machine-code stubs that read it by address. */
	const std::atomic<std::uint8_t>* CurrentKindAddress() noexcept;

	std::uint32_t ThreadIndex() noexcept;

	/** @brief Whether CS_SNAPSHOT_DETECT=1 is set. */
	bool Logging();

	/** @brief Logs the table (under CS_SNAPSHOT_DETECT=1) and writes its summary to the test status. */
	void Report(const char* a_when);
}

/**
* @brief Reads an engine object through the detector and returns the expression exactly as written.
* @code auto* sky = CS_ENGINE_READ(Sky, RecordTime, globals::game::sky);
*/
#define CS_ENGINE_READ(a_object, a_category, ...)                                                                                                                  \
	([&]() -> decltype(auto) {                                                                                                                                     \
		static constinit ::Snapshot::EngineReads::Site csEngineReadSite{ ::Snapshot::EngineReads::Object::a_object, ::Snapshot::EngineReads::Category::a_category, \
			std::source_location::current() };                                                                                                                     \
		csEngineReadSite.Count();                                                                                                                                  \
		return (__VA_ARGS__);                                                                                                                                      \
	}())

/** @brief For a read with no single expression to wrap. A statement. */
#define CS_ENGINE_READ_MARK(a_object, a_category)                                                                                                                  \
	do {                                                                                                                                                           \
		static constinit ::Snapshot::EngineReads::Site csEngineReadSite{ ::Snapshot::EngineReads::Object::a_object, ::Snapshot::EngineReads::Category::a_category, \
			std::source_location::current() };                                                                                                                     \
		csEngineReadSite.Count();                                                                                                                                  \
	} while (false)
