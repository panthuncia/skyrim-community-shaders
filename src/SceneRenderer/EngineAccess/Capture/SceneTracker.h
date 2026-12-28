#pragma once

#include "SceneRenderer/EngineAccess/Capture/ChangeOrder.h"
#include "SceneRenderer/EngineAccess/Capture/PushStack.h"
#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"

#include <ORGModuleServices/Async/PinnedVersions.h>

#include <atomic>
#include <memory>
#include <span>
#include <vector>

namespace SceneRenderer
{
	/**
	 * @brief The scene's event stack: attaches, detaches, hook value updates and channel events, from any thread.
	 * SceneWriterFramework hooks the NiNode child functions, and this subscribes to them. A detach names only its root; the scene pass finds what
	 * was under it in the mirror. Every event goes onto one lock-free stack so they apply in push order, a plain detach after the wait
	 * described at PushHeldDetaches. References are released with their
	 * batch on the main thread.
	 */
	class SceneTracker
	{
	public:
		enum class EventType : std::uint8_t
		{
			Attached,
			Detached,
			Updated,  // in the same order as the attaches and detaches
			Stacked,  // after what its thread pushed before it
		};

		struct Event
		{
			Event* next = nullptr;
			EventType type = EventType::Attached;
			RE::NiPointer<RE::NiAVObject> node;
			std::shared_ptr<SceneCapture::Records> captured;  // its nodes are also the scene tree's (ScenePublish::TreeLane)
			// Identity only. The scene pass lists what it takes with it from the mirror (SceneMirror::Below).
			const void* detachedRoot = nullptr;
			// A detach's number (SceneCapture::NextSequence at its hook). The mirror keeps the records a capture took after it.
			std::uint64_t sequence = 0;
			// The node's ancestors at the hook, identities only. Entry candidates among them are planned again.
			std::vector<const void*> ancestors;
			// An Updated event's values, or an attach's write of its parent (SceneCapture::CaptureChildEdit), applied after its capture.
			SceneCapture::Update update;
			// The event's own references, released with the batch on the main thread. They belong to the event, not the update, because
			// the mirror keeps copies of updates whose last release would otherwise land on the scene work.
			std::vector<RE::NiPointer<RE::NiRefObject>> pins;
			// The game half's own captures, for the mirror alone. Ordered with the hooks' events so a capture never overwrites a newer write.
			bool mirrorOnly = false;
			// An unheld root leaving its owner's array. The category capture follows it with a diff, so it forces no full capture.
			bool unheldExit = false;
			// Push time (steady clock, ns) and frame, for latency reports.
			std::uint64_t stampNs = 0;
			std::uint32_t stampFrame = 0;
			// A Stacked event's channel, wake, token, pinned roots (held in `pins`) and named roots (keys only, the pusher holds them).
			std::uint32_t stackedChannel = ~0u;
			bool stackedWakes = false;
			std::uint64_t stackedToken = 0;
			std::vector<const void*> stackedPinned, stackedNamed;
		};

		static SceneTracker& Get();

		void Install();
		bool IsInstalled() const { return installed; }

		/** @brief Takes every pending event, oldest first. The caller owns the list. */
		Event* Drain();
		static void FreeEvents(Event* a_head);

		/**
		 * @brief An attach, after the engine's. a_parent is the node whose array took the child, which differs for a parentless root an
		 * array owns, such as the particle manager's master systems.
		 */
		void PushAttached(RE::NiAVObject* a_child, const RE::NiAVObject* a_parent = nullptr);
		static void CollectAncestors(const RE::NiAVObject* a_node, std::vector<const void*>& a_out);
		/** @brief A detach, before the engine's, while the child is still in its array. */
		void PushDetached(RE::NiAVObject* a_child, const RE::NiAVObject* a_parent = nullptr);
		/** @brief Main thread, at the game update's capture. Pushes detaches held back for an attach of the same child. */
		void PushHeldDetaches();
		/** @brief How many times the held detaches were pushed. */
		static std::uint64_t HeldDetachRounds();
		/** @brief A hook's values, after its write: a_read makes the SceneCapture::Update from the live object. Any thread. */
		template <class Read>
		void PushWritten(Read&& a_read)
		{
			ChangeOrder::PushNumbered<SceneCapture::SequenceHold>(&SceneCapture::NextSequence, std::forward<Read>(a_read), [&](SceneCapture::Update&& a_update, std::uint64_t a_number) {
					a_update.sequence = a_number;
					PushUpdate(std::move(a_update)); }, [] { SceneCapture::NoteAbandoned("a value's capture", nullptr); });
		}
		/**
		 * @brief An update numbered by the caller, whose SequenceHold is open. On the same stack as attaches and detaches, so a reused address
		 * never gets an earlier object's values.
		 */
		void PushUpdate(SceneCapture::Update&& a_update, std::vector<RE::NiPointer<RE::NiRefObject>>&& a_pins = {});
		/**
		 * @brief Game thread, in the game half. Pushes its own capture, marked mirror-only. The stack owns a_event from here. a_root is the captured
		 * root of an Attached capture: its held detach is pushed just before it.
		 */
		void PushCaptured(Event* a_event, const RE::NiAVObject* a_root = nullptr);
		/** @brief A channel's event, on the pushing thread, applied after the attaches it pushed before. */
		void PushStacked(std::uint32_t a_channel, std::uint64_t a_token, std::span<RE::NiAVObject* const> a_pinned, std::span<RE::NiAVObject* const> a_named,
			bool a_wakes);

		/** @brief An edit under the watched subtree: a hidden store, a detach or an attach. The node is an identity, never dereferenced. */
		struct SubtreeEvent
		{
			enum class Kind : std::uint8_t
			{
				Hidden,
				Shown,
				Removed,
				Attached,
			};
			const RE::NiAVObject* node = nullptr;
			Kind kind = Kind::Hidden;
		};
		/** @brief Game thread, in the game half. The root whose subtree edits are pushed onto SubtreeEvents from now on. The root's own stores are not pushed. */
		static void WatchSubtree(const RE::NiAVObject* a_root);
		/**
		 * @brief Game thread, in the game half. The watched subtree's members, as keys. Hidden stores are pushed only for members, because the stored
		 * object may be under construction, so the hook looks it up instead of walking its parents.
		 */
		static void WatchSubtreeMembers(std::vector<const void*> a_members);
		/**
		 * @brief The watched subtree's edits, for their one consumer on the game thread. A stack, because the consumer takes every edit
		 * finished before its drain as applied: it reads live bits beside them, and starts a new root by dropping what was pushed before.
		 */
		static PushStack<SubtreeEvent>& SubtreeEvents();

		/** @brief Game thread, in the game half. The nodes the category capture finds category nodes through. Their edits count CategoryEdits. */
		static void WatchCategoryNodes(std::vector<const void*> a_nodes);
		/** @brief Any thread. Edits of watched category nodes since the start. */
		static std::uint64_t CategoryEdits();
		/** @brief Game thread, in the game half, once a frame. Frees replaced sets no reader holds. */
		static void RetireCategoryNodes();

		/**
		 * @brief Any thread. Marks a read of a lock-free published set from before its load to after its last use, so a replaced set
		 * is freed only once no such read is in.
		 */
		class SetRead
		{
		public:
			SetRead() = default;
			SetRead(const SetRead&) = delete;
			SetRead& operator=(const SetRead&) = delete;

		private:
			org::async::ReaderEpochs::Pin pin;
		};
		/** @brief Game thread, after the replacement's seq_cst store. Frees a replaced set once no SetRead can have it. */
		static void RetireSet(std::unique_ptr<const std::vector<const void*>> a_set);

		/** @brief Game thread, in the game half. The unheld roots' owner, whose child edits count UnheldEdits instead of CategoryEdits. */
		static void WatchUnheldOwner(const RE::NiAVObject* a_owner);
		/** @brief Any thread. A parentless root came or went apart from the owner's child edits (GeometryRoots). After its event's push. */
		static void CountUnheldEdit();
		/** @brief Any thread. The unheld roots owner's child edits and the edits CountUnheldEdit counted, since the start. */
		static std::uint64_t UnheldEdits();

		/** @brief Any thread. Held detaches PushCaptured pushed ahead of a capture of their root since the last call. */
		static std::uint64_t TakeHeldDetachesBeforeCapture();

	private:
		void Push(Event* a_event);
		void PushAttachedHeld(RE::NiAVObject* a_child, const RE::NiAVObject* a_parent);
		void PushDetachedInHook(RE::NiAVObject* a_child, const RE::NiAVObject* a_parent);
		/** @brief An exception ended a hook of a_child. A move of it that is open on this thread ends, and the scene pass gets what it held. */
		void AbandonMove(const RE::NiAVObject* a_child);
		/** @brief The first attach in the world pushes the world root's capture before its own, under its SequenceHold. */
		void PushWorldRoot();
		void CaptureWorldRoot(RE::NiAVObject& a_root);
		/** @brief Links a chain onto the stack at once, then wakes the pump. */
		void PushChain(Event* a_oldest, Event* a_newest, std::uint32_t a_wakes);
		/**
		 * @brief Counts a child edit (a_attached: after an attach; else before a detach). Returns whether a_parent is the unheld roots' owner.
		 * With a_categoryEdit, a category edit is reported there instead of counted, for the caller to count after its push.
		 */
		static bool NoteEdit(const RE::NiAVObject* a_child, const RE::NiAVObject* a_parent, bool a_inWorld, bool a_attached, std::uint64_t a_ticket,
			const std::shared_ptr<SceneCapture::Records>& a_captured = nullptr, std::uint32_t a_slot = 0, bool* a_categoryEdit = nullptr);
		static void CountCategoryEdit();

		// Newest first. The events hold engine references, so what is left at process end stays.
		org::runtime::IntrusiveStack<Event, &Event::next, org::runtime::QueueTeardown::Leak> head;
		bool installed = false;
	};
}
