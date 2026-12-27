// The scene tree's messages from the engine hooks, and its passes on the composer's lane. See SceneTreeLane.h.

#include "SceneRenderer/Gpu/SceneTreeLane.h"
#include "Snapshot/Holders.h"

#include "SceneRenderer/EngineAccess/EngineAccess.h"
#include "SceneRenderer/EngineAccess/EngineReleases.h"
#include "SceneRenderer/EngineAccess/Walkers.h"
#include "SceneRenderer/Gpu/SceneValueLane.h"

#include <ORGModuleServices/Async/SingleConsumerInbox.h>

#include <atomic>
#include <chrono>
#include <deque>

namespace SceneRenderer::ScenePublish::TreeLane
{
	namespace
	{
		struct Edit
		{
			TreeMessage message;
			std::shared_ptr<const SceneCapture::Records> records;
			std::shared_ptr<const AttachValues> values;
			std::vector<TreeGate> gates;
			RE::NiPointer<RE::NiRefObject> held;  // Left's root
		};

		struct Lane
		{
			org::async::SingleConsumerInbox<Edit> inbox;
			Tree tree;
			std::unique_ptr<PlainScene> plain;  // the check's
			std::uint64_t plainFloor = 0;       // the floor at the last Compare
			// The lane's.
			std::deque<Edit> waiting;
		};
		Lane* g_lane = nullptr;  // set at install and never changed or destroyed: nothing may release engine objects at the process's end
		void (*g_wake)() = nullptr;
		std::atomic<std::uint64_t> g_applied{ 0 };
		char g_roots[static_cast<std::size_t>(Root::kCount)];  // the named roots' keys

		// The tree's sizes after the last pass, for the holder rows.
		std::atomic<std::uint64_t> g_kept{ 0 }, g_held{ 0 }, g_entries{ 0 };

		void Send(Edit&& a_edit)
		{
			g_lane->inbox.Push(std::move(a_edit));
			g_wake();
		}

		/** @brief a_node's part in the portal culls, as the engine's OnVisible of its exact class acts: its cull mode and whether its shape is tested. */
		TreeGate GateOf(const RE::NiAVObject& a_node, std::uint32_t a_at)
		{
			constexpr std::uint32_t kAlwaysDraw = 1u << 11;
			const auto kind = GateKindOf(a_node);
			if (!kind || *kind == GateNode::Kind::Shared)
				return { a_at };
			const auto& data = static_cast<const RE::BSMultiBoundNode&>(a_node).GetRuntimeData();
			return { a_at, static_cast<std::uint8_t>(data.cullingMode), *kind == GateNode::Kind::MultiBound && data.multiBound && !(Engine::FlagsOf(&a_node) & kAlwaysDraw) };
		}

		/** @brief The gates of a_records as they act now. They have no write hook, so this is when their values are taken. */
		std::vector<TreeGate> GatesOf(const SceneCapture::Records& a_records)
		{
			std::vector<TreeGate> gates;
			for (std::uint32_t at = 0; at < a_records.nodes.size(); ++at)
				if (a_records.nodes[at].gate)
					gates.push_back(GateOf(*static_cast<const RE::NiAVObject*>(a_records.nodes[at].key), at));  // lifetime-ok: in the attach's hook
			return gates;
		}

		void SendAttached(const RE::NiAVObject& a_root, const void* a_parent, std::uint32_t a_slot, std::uint64_t a_number, std::shared_ptr<const SceneCapture::Records>&& a_captured,
			std::shared_ptr<const AttachValues>&& a_values)
		{
			Edit edit;
			edit.gates = GatesOf(*a_captured);
			edit.records = std::move(a_captured);
			edit.values = std::move(a_values);
			edit.message.number = a_number;
			edit.message.root = &a_root;
			edit.message.parent = a_parent;
			edit.message.slot = a_slot;
			edit.message.thread = ThreadNumber();
			Send(std::move(edit));
		}
	}

	void Install(void (*a_wake)(), bool a_checked)
	{
		g_wake = a_wake;
		auto* lane = new Lane();
		if (a_checked)
			lane->plain = std::make_unique<PlainScene>();
		for (const auto& root : g_roots) {
			lane->tree.AddRoot(&root);
			if (a_checked)
				lane->plain->AddRoot(&root);
		}
		g_lane = lane;
	}

	std::shared_ptr<const SceneCapture::Records> Capture(const RE::NiAVObject& a_root)
	{
		auto records = std::make_unique<SceneCapture::Records>();
		Engine::ForEachLive(&a_root, [&](RE::NiAVObject& a_object, std::uint32_t) {
			records->nodes.push_back(SceneCapture::CaptureNode(a_object));
			records->pins.emplace_back(&a_object);
		});
		return Share(std::move(records));
	}

	void Attached(const RE::NiAVObject& a_root, const RE::NiAVObject& a_parent, std::uint32_t a_slot, std::uint64_t a_number, std::shared_ptr<const SceneCapture::Records> a_captured,
		std::shared_ptr<const AttachValues> a_values)
	{
		SendAttached(a_root, &a_parent, a_slot, a_number, std::move(a_captured), std::move(a_values));
	}

	void Attached(const RE::NiAVObject& a_root, Root a_under, std::uint64_t a_number, std::shared_ptr<const SceneCapture::Records> a_captured, std::shared_ptr<const AttachValues> a_values)
	{
		SendAttached(a_root, &g_roots[static_cast<std::size_t>(a_under)], 0, a_number, std::move(a_captured), std::move(a_values));
	}

	void Leaving(const RE::NiAVObject& a_child, bool a_listed)
	{
		// The list is a parent: no object goes as ended before this arrived.
		const SceneCapture::SequenceHold hold;
		Edit edit;
		edit.message.kind = TreeMessage::Kind::Leaving;
		edit.message.number = SceneCapture::NextSequence();
		edit.message.root = &a_child;
		edit.message.parent = a_listed ? &g_roots[static_cast<std::size_t>(Root::Listed)] : nullptr;
		Send(std::move(edit));
	}

	void Left(const RE::NiAVObject& a_child, const RE::NiAVObject& a_parent)
	{
		Edit edit;
		edit.message.kind = TreeMessage::Kind::Left;
		edit.message.number = SceneCapture::NextSequence();
		edit.message.root = &a_child;
		edit.message.parent = &a_parent;
		// The caller's hold may end as the last one, and the engine's destructors would run in its hook.
		edit.held.reset(const_cast<RE::NiAVObject*>(&a_child));
		Send(std::move(edit));
	}

	void Slots(const RE::NiNode& a_node)
	{
		// It names a parent, as an attach.
		SceneCapture::HoldSequence("a child list's capture", &a_node, [&] {
			Edit edit;
			edit.message.kind = TreeMessage::Kind::Slots;
			edit.message.number = SceneCapture::NextSequence();
			edit.message.root = edit.message.parent = &a_node;
			const auto children = Engine::Children(a_node);
			for (std::uint32_t slot = 0; slot < children.size(); ++slot)
				if (const auto* child = children[slot].get(); child && child->parent == &a_node)  // lifetime-ok: in the writer's hook
					edit.message.objects.push_back({ .key = child, .slot = slot });
			Send(std::move(edit));
		});
	}

	std::shared_ptr<SceneCapture::Records> Share(std::unique_ptr<SceneCapture::Records> a_records)
	{
		if (!a_records || !g_lane)
			return a_records;
		return { a_records.release(), [](SceneCapture::Records* a_last) {
					EngineReleases::PushReferences(std::move(a_last->pins));
					delete a_last;
				} };
	}

	bool Pass(std::uint64_t a_floor, const std::function<bool()>& a_more, const std::function<void(const AttachValues&)>& a_values, bool a_tidy)
	{
		auto& tree = g_lane->tree;
		auto& waiting = g_lane->waiting;
		std::vector<std::shared_ptr<const SceneCapture::Records>> applied;
		(void)g_lane->inbox.TakeAll([&](Edit&& a_edit) { waiting.push_back(std::move(a_edit)); });
		for (; !waiting.empty() && a_more(); waiting.pop_front()) {
			auto& edit = waiting.front();
			if (edit.records && !TreeObjectsOf(edit.records->nodes, edit.gates, edit.message.objects)) {
				logger::error("[SimPub] the attach {} of {:p} under {:p} brought {} records that are not a walk of its subtree: its objects stay unknown", edit.message.number,
					edit.message.root, edit.message.parent, edit.records->nodes.size());
				continue;
			}
			tree.Apply(edit.message);
			if (g_lane->plain)
				g_lane->plain->Add(edit.message);
			if (edit.values)
				a_values(*edit.values);
			applied.push_back(std::move(edit.records));
			if (edit.held && !Snapshot::Retire::ReleaseUnlessLast(edit.held))
				EngineReleases::Push(std::move(edit.held));
		}
		// A share at a time: a cut waits for one.
		constexpr std::size_t kShare = 256;
		if (waiting.empty() && a_tidy) {
			const auto now = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
			while (!tree.Collect(a_floor, kShare, now) && a_more()) {}
			// The rest of the kept objects' round. A share a pass would take minutes over a few thousand objects, and the subtrees that
			// left go a level a round.
			while (!tree.TidyKept(kShare, now) && a_more()) {}
		}
		std::vector<RE::NiPointer<RE::NiRefObject>> gone;
		tree.Publish([&](Types::Ref&& a_ref) { gone.emplace_back(std::move(a_ref)); });
		// Release: pairs with Applied's acquire, so whoever reads the floor finds this version or a newer one.
		if (waiting.empty())
			g_applied.store(a_floor, std::memory_order_release);
		applied.clear();
		EngineReleases::PushReferences(std::move(gone));
		g_kept.store(tree.Kept(), std::memory_order_relaxed);
		g_held.store(tree.Held(), std::memory_order_relaxed);
		g_entries.store(tree.Size(), std::memory_order_relaxed);
		return waiting.empty();
	}

	bool Compare(const std::function<const SortPlace*(const void*)>& a_place, TreeReport& a_report)
	{
		// An end may be numbered below the floor and not be here yet. One from before the last call is.
		g_lane->plain->Settle(std::exchange(g_lane->plainFloor, Applied()));
		return g_lane->plain->Compare(g_lane->tree.Last(), a_place, a_report);
	}

	Tree& LaneTree() { return g_lane->tree; }
	Tree::Reader Read() { return g_lane->tree.Read(); }
	std::uint64_t Applied() { return g_applied.load(std::memory_order_acquire); }

	namespace
	{
		// As the tree lane's last pass left them. The lane wakes itself while it keeps anything, so out of the world they still move.
		[[maybe_unused]] const bool g_sceneTreeKeptHolders = Snapshot::Holders::Register({ .name = "DCLF.SceneTree.Kept", .bound = Snapshot::Holders::Bound::Process, .side = Snapshot::Holders::Side::Any, .count = [] { return Snapshot::Holders::Count{ .items = g_kept.load(std::memory_order_relaxed) }; }, .limit = "what left the world in the last minute (kKeptFor): its key and the owner it had, for late names; no reference", .varies = "what left the world in the last minute", .holds = "an object that left the world and is still known by its key; the tree let go of its reference when it left" });
		[[maybe_unused]] const bool g_sceneTreeHeldHolders = Snapshot::Holders::Register({ .name = "DCLF.SceneTree.Held", .bound = Snapshot::Holders::Bound::Record, .side = Snapshot::Holders::Side::Any, .count = [] { return Snapshot::Holders::Count{ .items = g_held.load(std::memory_order_relaxed) }; }, .holds = "an object in the world that a capture described, its reference held by the scene tree until it leaves" });
		[[maybe_unused]] const bool g_sceneTreeEntryHolders = Snapshot::Holders::Register({ .name = "DCLF.SceneTree.Entries", .bound = Snapshot::Holders::Bound::Process, .side = Snapshot::Holders::Side::Any, .count = [] { return Snapshot::Holders::Count{ .items = g_entries.load(std::memory_order_relaxed) }; }, .limit = "the world's objects, and what left it in the last minute (kKeptFor)", .varies = "what left the world in the last minute", .holds = "a scene tree entry: an object in the world, or one that left it in the last minute, by its key" });
	}
}
