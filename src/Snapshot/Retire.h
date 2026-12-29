#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <typeinfo>
#include <vector>

namespace RE
{
	class NiRefObject;
	template <class T>
	class NiPointer;
}

/**
 * @brief Snapshot lifetimes.
 *
 * What a snapshot, or anything the render side keeps for it, references stays alive until the render side is done with it, and is then let go
 * through one of three lanes:
 * - The engine lane holds engine objects and their owners. Dropping an engine object's last reference runs its destructors, which touch scene graph,
 *   renderer and texture database state with no lock. So the main thread drains the lane right after Main::DrawFrame's wait for the frame jobs, when
 *   no engine job runs beside it. Any thread may drop a reference that is not the last, so the drain hands plain ones to a worker (ReleaseOnWorker).
 * - The frame lane holds the few big things each frame lets go on the main thread: snapshots, DCLF's frame tickets and installed frames. It is
 *   drained before the engine lane and without a budget, so thousands of released scene objects never keep a frame's state alive.
 * - The render lane holds CS objects and the tripwire's handles (UI streams, upload textures), which any thread may release. The render side drains
 *   it, so a loading screen's streams don't pile up while the main thread loads.
 *
 * An entry waits for the GPU to finish the render frame it names (RenderGraph::FrameClock::GpuCompleted). Frame 0 retires at the next drain. The
 * queues are never cleaned up at the process's end, since nothing may release engine objects while the process is torn down.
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

		/** @brief Push's body. a_kind names the object's type for the stall probe. */
		void PushKind(Lane a_lane, std::shared_ptr<const void> a_object, std::uint64_t a_afterFrame, const std::type_info& a_kind);

		/** @brief The newest render frame begun. */
		std::uint64_t NewestFrame();

		/** @brief Any thread. Keeps a_object until the GPU finished render frame a_afterFrame (0: none), then lets it go on a_lane's drain. */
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

		void GatherKept(std::shared_ptr<const void> a_object);

		/**
		 * @brief Any thread. AfterThisFrame on the engine lane, for small objects pushed by the thousand each second: up to 64 share a lane entry, since the
		 * drain costs time per entry.
		 */
		template <class T>
		void Gather(std::shared_ptr<T> a_object)
		{
			GatherKept(std::move(a_object));
		}

		/** @brief One engine reference, which the drain hands to the worker (ReleaseOnWorker). */
		void Gather(RE::NiPointer<RE::NiRefObject>&& a_reference);

		/**
		 * @brief Any thread. Drops a_reference and empties it, unless it is the last one to its object. The test and the decrement are one exchange, so the
		 * last one is never dropped here whoever else drops one at the same moment.
		 */
		bool ReleaseUnlessLast(RE::NiPointer<RE::NiRefObject>& a_reference);

		/** @brief Any thread. For a reference nothing reads afterwards, the GPU included: dropped at once, or gathered when it is the last. */
		void Release(RE::NiPointer<RE::NiRefObject>&& a_reference);

		/**
		 * @brief Main thread, in the engine lane's drain: a worker drops a_references and a_plain (owners of memory that holds no engine reference) once the
		 * drain is over. The references that turn out to be the last go back to the lane.
		 */
		void ReleaseOnWorker(std::vector<RE::NiPointer<RE::NiRefObject>>&& a_references, std::vector<std::shared_ptr<void>>&& a_plain = {});

		/** @brief Main thread, in the engine lane's drain. A node's last reference hands its children back to the lane first, to spread the subtree. */
		void ReleaseEngine(RE::NiRefObject* a_object);

		/** @brief The same for a smart pointer, which it empties. */
		void ReleaseEngine(RE::NiPointer<RE::NiRefObject>& a_reference);

		/** @brief Render side, at adoption: retires the snapshot it rendered last in a_lastFrame. */
		void RenderedSnapshot(std::shared_ptr<const FrameSnapshot>&& a_snapshot, std::uint64_t a_lastFrame);

		/** @brief Any thread. A producer lets go of a snapshot at the frame lane's next drain. */
		void LetGo(std::shared_ptr<const FrameSnapshot>&& a_snapshot);

		/** @brief Main thread, after the update's frame jobs. Drains the frame lane too. */
		void DrainEngine();

		/** @brief Render side, at adoption. */
		void DrainRender();

		/** @brief For the snapshot log: what is alive, and each lane's counts since the last line. */
		std::string TakeStatsLine();

		struct LiveCount
		{
			LiveCount();
			LiveCount(const LiveCount&);
			LiveCount& operator=(const LiveCount&) { return *this; }
			~LiveCount();
		};
	}

	/**
	 * @brief A reference a snapshot block holds to an engine object, so the object's address stays its own while any snapshot names it. The render side
	 * only compares it. Made, copied and let go on the main thread only, which the lanes guarantee for snapshots. Anywhere else is fatal.
	 */
	class EngineRef
	{
	public:
		EngineRef() = default;
		explicit EngineRef(RE::NiRefObject* a_object);
		EngineRef(const EngineRef& a_other);
		EngineRef(EngineRef&& a_other) noexcept :
			object(a_other.object) { a_other.object = nullptr; }
		EngineRef& operator=(const EngineRef& a_other);
		EngineRef& operator=(EngineRef&& a_other) noexcept;
		~EngineRef();

		/** @brief 0 when empty. */
		std::uintptr_t Key() const { return reinterpret_cast<std::uintptr_t>(object); }
		/** @brief Never true for null. */
		bool Names(const void* a_object) const { return object && a_object == object; }
		explicit operator bool() const { return object != nullptr; }
		bool operator==(const EngineRef& a_other) const { return object == a_other.object; }

	private:
		void Let();
		RE::NiRefObject* object = nullptr;
	};
}
