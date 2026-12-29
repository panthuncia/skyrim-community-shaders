#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

namespace RE
{
	class NiRefObject;
	template <class T>
	class NiPointer;
}

/**
 * @brief Snapshot lifetimes. What the render side may still use stays alive until the GPU finished the render frame it names (0: the next drain), and is
 * then let go through a lane:
 * - Engine: an engine object's last reference runs destructors that touch scene graph, renderer and texture database state with no lock. So the main thread
 * drains it right after the frame-job wait. Any thread may drop a reference that is not the last.
 * - Frame: the few big things each frame lets go. Drained before the engine lane and without a budget, so thousands of released objects never keep a
 * frame's state alive.
 * - Render: CS objects and the tripwire's handles, drained by the render side, so a loading screen's streams don't pile up while the main thread loads.
 *
 * The queues are never cleaned up, since nothing may release engine objects while the process is torn down.
 */
namespace Snapshot
{
	struct FrameSnapshot;

	namespace Retire
	{
		enum class Lane : std::uint8_t
		{
			Engine,  // on the main thread, after the update's frame jobs
			Frame,   // a frame's holders, on the main thread before the engine lane
			Render,  // on the render side, at its frame start
		};

		/** @brief a_kind names the object's type for the stall probe. */
		void PushKind(Lane a_lane, std::shared_ptr<const void> a_object, std::uint64_t a_afterFrame, const std::type_info& a_kind);

		std::uint64_t NewestFrame();

		/** @brief Any thread. Lets a_object go once the GPU finished render frame a_afterFrame (0: none). */
		template <class T>
		void Push(Lane a_lane, std::shared_ptr<T> a_object, std::uint64_t a_afterFrame)
		{
			PushKind(a_lane, std::move(a_object), a_afterFrame, typeid(T));
		}

		/** @brief Any thread. Push, for the newest render frame begun. */
		template <class T>
		void AfterThisFrame(Lane a_lane, std::shared_ptr<T> a_object)
		{
			PushKind(a_lane, std::move(a_object), NewestFrame(), typeid(T));
		}

		/**
		 * @brief AfterThisFrame on the engine lane, for small objects pushed by the thousand each second: up to 64 share an entry, since the drain costs
		 * time per entry.
		 */
		void Gather(std::shared_ptr<const void> a_object);

		void Gather(RE::NiPointer<RE::NiRefObject>&& a_reference);

		/** @brief Any thread. Drops and empties a_reference unless it is the last one to its object, by one atomic exchange. */
		bool ReleaseUnlessLast(RE::NiPointer<RE::NiRefObject>& a_reference);

		/** @brief Any thread. For a reference nothing reads afterwards, the GPU included. */
		void Release(RE::NiPointer<RE::NiRefObject>&& a_reference);

		/**
		 * @brief Main thread, in the engine lane's drain: a worker drops both after the drain, and references that turn out to be the last go back to the
		 * lane. a_plain owns memory without engine references.
		 */
		void ReleaseOnWorker(std::vector<RE::NiPointer<RE::NiRefObject>>&& a_references, std::vector<std::shared_ptr<void>>&& a_plain = {});

		/** @brief Main thread, in the engine lane's drain. A node's children go back to the lane first, to spread the subtree. */
		void ReleaseEngine(RE::NiRefObject* a_object);

		void ReleaseEngine(RE::NiPointer<RE::NiRefObject>& a_reference);

		/** @brief Render side, at adoption: retires the snapshot it rendered last in a_lastFrame. */
		void RenderedSnapshot(std::shared_ptr<const FrameSnapshot>&& a_snapshot, std::uint64_t a_lastFrame);

		/** @brief Any thread. A producer lets go of a snapshot at the frame lane's next drain. */
		void LetGo(std::shared_ptr<const FrameSnapshot>&& a_snapshot);

		/** @brief Main thread, after the update's frame jobs. Drains the frame lane first. */
		void DrainEngine();

		/** @brief Render side, at adoption. */
		void DrainRender();

		std::string TakeStatsLine();
	}

	/**
	 * @brief Keeps an engine object's address its own while a snapshot names it. The render side only compares it. Made, copied and let go on the main
	 * thread, or it is fatal.
	 */
	class EngineRef
	{
	public:
		EngineRef() = default;
		explicit EngineRef(RE::NiRefObject* a_object);
		EngineRef(const EngineRef& a_other);
		EngineRef(EngineRef&& a_other) noexcept :
			object(std::exchange(a_other.object, nullptr)) {}
		EngineRef& operator=(const EngineRef& a_other);
		EngineRef& operator=(EngineRef&& a_other) noexcept;
		~EngineRef();

		std::uintptr_t Key() const { return reinterpret_cast<std::uintptr_t>(object); }
		bool Names(const void* a_object) const { return object && a_object == object; }
		explicit operator bool() const { return object != nullptr; }
		bool operator==(const EngineRef& a_other) const { return object == a_other.object; }

	private:
		void Let();
		RE::NiRefObject* object = nullptr;
	};
}
