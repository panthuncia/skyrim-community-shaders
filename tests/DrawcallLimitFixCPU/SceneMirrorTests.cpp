// The scene mirror's order rules: an attach's child edit against its parent's captures, detaches and other attaches, and a field's
// updates against each other and against captures, applied in every order the event stack can give them. Also what the geometries on one
// skin share, and which changes the mirror reports. The scene is made of keys: the mirror never reads an object.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>
#include <vector>

#include <fmt/format.h>

// The engine names the records and the walkers use. Nothing here is ever an object.
namespace RE
{
	enum class FormType : std::uint8_t
	{
		ActorCharacter = 62
	};
	struct NiRTTI
	{
		const char* name = nullptr;
	};
	class BSFixedString
	{
	public:
		const char* c_str() const { return ""; }
	};
	class NiRefObject
	{};
	template <class T>
	class NiPointer
	{
	public:
		T* get() const { return object; }
		explicit operator bool() const { return object != nullptr; }

	private:
		T* object = nullptr;
	};
	class NiNode;
	class BSGeometry;
	class NiAVObject : public NiRefObject
	{
	public:
		const NiNode* AsNode() const { return nullptr; }
		NiNode* parent = nullptr;
	};
	class NiNode : public NiAVObject
	{
	public:
		struct Children
		{
			const NiPointer<NiAVObject>* begin() const { return nullptr; }
			std::uint16_t free_idx() const { return 0; }
		};
		const Children& GetChildren() const { return children; }
		Children children;
	};
	class BSGeometry : public NiAVObject
	{};
	class BSShaderMaterial;
	class BSLightingShaderMaterialBase;
	class BSShaderProperty;
	class NiAlphaProperty;
	class BSRenderPass;
}

#include "SceneRenderer/EngineAccess/Capture/HiddenSweepRules.h"
#include "SceneRenderer/EngineAccess/Capture/SceneRecords.cpp"
#include "SceneRenderer/Scene/Model/SceneMirror.cpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>

using namespace SceneRenderer;
using SceneCapture::AlphaRecord;
using SceneCapture::GeometryRecord;
using SceneCapture::NodeRecord;
using SceneCapture::PropertyRecord;

namespace
{
	void Check(bool a_condition, const char* a_what)
	{
		if (a_condition)
			return;
		std::printf("FAILED: %s\n", a_what);
		std::exit(1);
	}

	const void* Object(std::uintptr_t a_index) { return reinterpret_cast<const void*>(0x1000 + a_index * 0x100); }
	const void* const kWorld = Object(0);
	const void* const kCell = Object(1);
	const void* const kOther = Object(2);
	const void* const kA = Object(10);
	const void* const kB = Object(11);
	const void* const kC = Object(12);

	using Children = std::vector<const void*>;

	NodeRecord Node(const void* a_key, const void* a_parent, Children a_children = {})
	{
		NodeRecord record;
		record.key = a_key;
		record.parent = a_parent;
		record.kind = SceneCapture::kKindNode;
		record.children = std::move(a_children);
		return record;
	}

	struct Scene
	{
		SceneMirror mirror;
		std::uint64_t floor = 1, round = 0;

		/** @brief Begins a batch. Everything numbered below a_floor is in it or an earlier one. */
		void Batch(std::uint64_t a_floor)
		{
			floor = a_floor;
			++round;
			mirror.BeginBatch(a_floor);
		}
		void Capture(std::uint64_t a_number, std::vector<NodeRecord> a_nodes)
		{
			SceneCapture::Records records;
			records.nodes = std::move(a_nodes);
			records.sequence = a_number;
			mirror.Apply(records);
		}
		void Edit(std::uint64_t a_number, const void* a_parent, const void* a_child, std::uint32_t a_slot)
		{
			SceneCapture::Update update{ NodeRecord::kChildren, Node(a_parent, nullptr) };
			update.sequence = a_number;
			update.child = a_child;
			update.childSlot = a_slot;
			mirror.UpdateTaking(update);
		}
		/** @brief An attach's event: its capture, then the edit of its parent with the same number. */
		void Attach(std::uint64_t a_number, const void* a_child, const void* a_parent, std::uint32_t a_slot)
		{
			Capture(a_number, { Node(a_child, a_parent) });
			Edit(a_number, a_parent, a_child, a_slot);
		}
		void Detach(std::uint64_t a_number, const void* a_root) { mirror.Detach(a_root, mirror.Below(a_root, a_number), a_number); }
		/** @brief The batch's end: what left with no detach to come. */
		std::size_t Orphans()
		{
			const auto orphans = mirror.TakeOrphans(round);
			for (const auto& [key, number] : orphans)
				Detach(number, key);
			return orphans.size();
		}
		Children Under(const void* a_key) const
		{
			const auto* record = mirror.Node(a_key);
			return record ? record->children : Children{ nullptr };
		}
	};

	/** @brief The world with one empty cell, captured with number 1. */
	Scene World()
	{
		Scene scene;
		scene.Batch(1);
		scene.Capture(1, { Node(kWorld, nullptr, { kCell, kOther }), Node(kCell, kWorld), Node(kOther, kWorld) });
		return scene;
	}

	void AnAttachTakesItsSlot()
	{
		auto scene = World();
		scene.Attach(2, kA, kCell, 2);
		Check(scene.Under(kCell) == Children{ nullptr, nullptr, kA }, "an attach past the list's end");
		scene.Attach(3, kB, kCell, 0);
		Check(scene.Under(kCell) == Children{ kB, nullptr, kA }, "an attach into an empty slot");
		scene.Detach(4, kA);
		Check(scene.Under(kCell) == Children{ kB } && !scene.mirror.Node(kA), "a detach empties its slot");
		scene.Attach(5, kB, kCell, 1);
		Check(scene.Under(kCell) == Children{ nullptr, kB }, "a child is listed once");
	}

	void AParentCapturedLater()
	{
		// The parent's own capture read its list before the attach, and is pushed after it.
		auto scene = World();
		scene.Attach(6, kA, kC, 1);
		Check(!scene.mirror.Node(kC), "a parent no capture brought");
		scene.Capture(5, { Node(kC, kCell, { kB }), Node(kB, kC) });
		Check(scene.Under(kC) == Children{ kB, kA }, "the edit goes onto an older capture of the parent");
		scene.Capture(7, { Node(kC, kCell, { kA, kB }), Node(kA, kC), Node(kB, kC) });
		Check(scene.Under(kC) == Children{ kA, kB }, "a newer capture already has the edit");
	}

	void AParentCapturedBatchesLater()
	{
		// A loader's capture can be open for many batches. The floor stays at its number until it is pushed.
		auto scene = World();
		scene.Batch(5);
		scene.Attach(6, kA, kC, 1);
		for (int i = 0; i < 8; ++i)
			scene.Batch(5);
		scene.Capture(5, { Node(kC, kCell, { kB }), Node(kB, kC) });
		Check(scene.Under(kC) == Children{ kB, kA }, "an edit is kept while an older capture may come");
		for (int i = 0; i < 4; ++i)
			scene.Batch(7);
		Check(scene.mirror.TakeWork().forgotten > 0, "an edit every capture is newer than is let go");
	}

	void ADisplacedChild()
	{
		auto scene = World();
		scene.Attach(2, kA, kCell, 0);
		scene.Attach(3, kB, kCell, 0);
		Check(scene.Under(kCell) == Children{ kB }, "the newer child has the slot");
		Check(scene.Orphans() == 0 && scene.mirror.Node(kA), "the displaced child's detach may still come");
		scene.Batch(4);
		scene.Batch(4);
		Check(scene.Orphans() == 1 && !scene.mirror.Node(kA), "with none to come it leaves");
		Check(scene.Under(kCell) == Children{ kB }, "and takes nothing with it");

		scene = World();
		scene.Attach(2, kA, kCell, 0);
		scene.Attach(4, kB, kCell, 0);
		// A held detach of the old child, pushed after the attach that took its slot.
		scene.Detach(3, kA);
		Check(scene.Under(kCell) == Children{ kB } && !scene.mirror.Node(kA), "a held detach leaves the slot's new child");
		scene.Batch(5);
		scene.Batch(5);
		Check(scene.Orphans() == 0, "its own detach was enough");
	}

	void TwoAttachesPushedInTheOtherOrder()
	{
		auto scene = World();
		scene.Attach(3, kB, kCell, 0);
		scene.Attach(2, kA, kCell, 0);
		Check(scene.Under(kCell) == Children{ kB }, "the newer attach keeps the slot however late the older one is pushed");
	}

	void AMovedChild()
	{
		// Detached from the cell and attached elsewhere, with the detach held past the attach.
		auto scene = World();
		scene.Attach(2, kA, kCell, 0);
		scene.Attach(4, kA, kOther, 0);
		Check(scene.Under(kCell).empty() && scene.Under(kOther) == Children{ kA }, "a moved child leaves the old list at once");
		scene.Detach(3, kA);
		Check(scene.Under(kOther) == Children{ kA } && scene.mirror.Parent(kA) == kOther, "the late detach of the move takes nothing");

		// The older attach pushed last.
		scene = World();
		scene.Attach(4, kA, kOther, 0);
		scene.Attach(2, kA, kCell, 0);
		Check(scene.Under(kCell).empty() && scene.Under(kOther) == Children{ kA }, "an older attach does not take a moved child back");
	}

	void ACaptureOlderThanADetach()
	{
		// One thread captures, another detaches and pushes first.
		auto scene = World();
		scene.Detach(3, kA);
		scene.Attach(2, kA, kCell, 0);
		Check(scene.Orphans() == 1 && !scene.mirror.Node(kA) && scene.Under(kCell).empty(), "what left after the capture leaves again");

		// The same with both in one batch, whose floor has passed both numbers.
		scene = World();
		scene.Batch(5);
		scene.Detach(3, kA);
		scene.Attach(2, kA, kCell, 0);
		Check(scene.Orphans() == 1 && !scene.mirror.Node(kA), "a capture behind its detach in one batch");

		// The detach of a node above takes the attach's parent.
		scene = World();
		scene.Detach(3, kCell);
		scene.Attach(2, kA, kCell, 0);
		const std::vector<const void*> ancestors{ kCell, kWorld };
		Check(scene.mirror.Node(kA) && scene.mirror.LeftAfter(ancestors, 2) == 3 && scene.mirror.LeftAfter(ancestors, 3) == 0, "a detach above is remembered");

		// A new attach after the detach stays.
		scene = World();
		scene.Attach(2, kA, kCell, 0);
		scene.Attach(4, kA, kCell, 1);
		scene.Detach(3, kA);
		scene.Capture(1, { Node(kA, kCell) });
		Check(scene.Orphans() == 1 && scene.mirror.Node(kA) && scene.Under(kCell) == Children{ nullptr, kA }, "a newer attach outranks the detach");
		scene.Batch(5);
		scene.Batch(6);
		Check(scene.mirror.LeftAfter(std::vector<const void*>{ kA }, 0) == 0, "a detach no capture can be older than is forgotten");
	}

	void AWholeListStillApplies()
	{
		// A child its parent's array does not hold sends the whole list.
		auto scene = World();
		SceneCapture::Update update{ NodeRecord::kChildren | NodeRecord::kSwitch, Node(kCell, kWorld, { kA, kB }) };
		std::get<NodeRecord>(update.record).switchIndex = 1;
		update.sequence = 2;
		scene.mirror.UpdateTaking(update);
		Check(scene.Under(kCell) == Children{ kA, kB } && scene.mirror.Node(kCell)->switchIndex == 1, "a whole list");
	}

	const void* const kProperty = Object(20);
	const void* const kSkin = Object(30);
	const void* const kOldPartition = Object(31);
	const void* const kNewPartition = Object(32);
	using Shown = std::vector<std::uint8_t>;

	GeometryRecord Skinned(const void* a_key, const void* a_partition, Shown a_shown, bool a_ownBuffers = false)
	{
		GeometryRecord record;
		record.key = a_key;
		record.skin = kSkin;
		record.skinPartition = a_partition;
		// The mirror only passes the mesh on, so the partition's address stands for one.
		if (!a_ownBuffers)
			record.mesh = { std::shared_ptr<const void>(), static_cast<const SkinMesh*>(a_partition) };
		record.shown = std::move(a_shown);
		record.ownBuffers = a_ownBuffers;
		record.property = kProperty;
		return record;
	}
	void CaptureSkinned(Scene& a_scene, std::uint64_t a_number, GeometryRecord a_geometry, std::uint64_t a_flags = 0)
	{
		SceneCapture::Records records;
		records.nodes.push_back(Node(a_geometry.key, kCell));
		PropertyRecord property;
		property.key = a_geometry.property;
		property.flags = a_flags;
		records.properties.push_back(std::move(property));
		records.geometries.push_back(std::move(a_geometry));
		records.sequence = a_number;
		a_scene.mirror.Apply(records);
	}
	void WriteFlags(Scene& a_scene, std::uint64_t a_number, std::uint64_t a_flags)
	{
		PropertyRecord property;
		property.key = kProperty;
		property.flags = a_flags;
		SceneCapture::Update update{ PropertyRecord::kFlags, std::move(property) };
		update.sequence = a_number;
		a_scene.mirror.UpdateTaking(update);
	}
	/** @brief The dismember setter's update, which knows the skin alone. */
	void ShowPartitions(Scene& a_scene, std::uint64_t a_number, Shown a_shown)
	{
		GeometryRecord record;
		record.skin = kSkin;
		record.shown = std::move(a_shown);
		SceneCapture::Update update{ GeometryRecord::kDismember, std::move(record) };
		update.sequence = a_number;
		a_scene.mirror.UpdateTaking(update);
	}
	void WriteSkin(Scene& a_scene, std::uint64_t a_number, GeometryRecord a_record)
	{
		SceneCapture::Update update{ GeometryRecord::kSkin, std::move(a_record) };
		update.sequence = a_number;
		a_scene.mirror.UpdateTaking(update);
	}
	std::uint32_t Changed(SceneMirror::FieldMap& a_changes, const void* a_key, RecordType a_type)
	{
		const auto it = a_changes.find(SceneMirror::Key(a_key, a_type));
		return it != a_changes.end() ? it->second : 0u;
	}

	void TwoWritesPushedInTheOtherOrder()
	{
		auto scene = World();
		CaptureSkinned(scene, 2, Skinned(kA, kOldPartition, { 1 }));
		WriteFlags(scene, 5, 0b100);
		WriteFlags(scene, 4, 0b10);
		Check(scene.mirror.Property(kProperty)->flags == 0b100, "the later write of a field stays however late the older one is pushed");
		CaptureSkinned(scene, 3, Skinned(kB, kOldPartition, { 1 }), 0b1);
		Check(scene.mirror.Property(kProperty)->flags == 0b100, "and over an older capture");
	}

	void ChangedFieldsAreReported()
	{
		auto scene = World();
		CaptureSkinned(scene, 2, Skinned(kA, kOldPartition, { 1 }), 1);
		Check(scene.mirror.TakeChanges().empty(), "a new record is no change");
		WriteFlags(scene, 3, 1);
		CaptureSkinned(scene, 4, Skinned(kA, kOldPartition, { 1 }), 1);
		Check(scene.mirror.TakeChanges().empty(), "nor is a write of the value it had");
		WriteFlags(scene, 5, 2);
		auto changes = scene.mirror.TakeChanges();
		Check(changes.size() == 1 && Changed(changes, kProperty, RecordType::Property) == PropertyRecord::kFlags, "an update's change");
		CaptureSkinned(scene, 6, Skinned(kA, kOldPartition, { 0 }), 3);
		changes = scene.mirror.TakeChanges();
		Check(Changed(changes, kProperty, RecordType::Property) == PropertyRecord::kFlags && Changed(changes, kA, RecordType::Geometry) == GeometryRecord::kDismember, "a capture's changes");
		const auto [type, key] = SceneMirror::TypeOfKey(SceneMirror::Key(kA, RecordType::Geometry));
		Check(type == RecordType::Geometry && key == kA, "a change's key names its record");
	}

	void ASkinsShownPartitions()
	{
		auto scene = World();
		CaptureSkinned(scene, 2, Skinned(kA, kOldPartition, { 1, 1 }));
		CaptureSkinned(scene, 3, Skinned(kB, kOldPartition, { 1, 1 }));
		CaptureSkinned(scene, 4, Skinned(kC, kOldPartition, {}, true));
		ShowPartitions(scene, 7, { 1, 0 });
		Check(scene.mirror.Geometry(kA)->shown == Shown{ 1, 0 } && scene.mirror.Geometry(kB)->shown == Shown{ 1, 0 }, "every geometry on the skin takes its flags");
		Check(scene.mirror.Geometry(kC)->shown.empty(), "but one that draws its own buffers");
		ShowPartitions(scene, 6, { 0, 0 });
		Check(scene.mirror.Geometry(kA)->shown == Shown{ 1, 0 } && scene.mirror.Geometry(kB)->shown == Shown{ 1, 0 }, "an older write of them pushed later");

		// The geometry's capture read the flags before the write, and is applied after it.
		scene = World();
		ShowPartitions(scene, 6, { 1, 0 });
		CaptureSkinned(scene, 5, Skinned(kA, kOldPartition, { 1, 1 }));
		Check(scene.mirror.Geometry(kA)->shown == Shown{ 1, 0 }, "flags written before any capture of the skin's geometries is applied");
		CaptureSkinned(scene, 8, Skinned(kB, kOldPartition, { 0, 1 }));
		Check(scene.mirror.Geometry(kB)->shown == Shown{ 0, 1 }, "a newer capture already has them");
	}

	void ASkinsNewPartition()
	{
		auto scene = World();
		CaptureSkinned(scene, 2, Skinned(kA, kOldPartition, { 1 }));
		CaptureSkinned(scene, 3, Skinned(kB, kOldPartition, { 1 }));
		CaptureSkinned(scene, 4, Skinned(kC, kOldPartition, {}, true));
		scene.mirror.TakeChanges();
		WriteSkin(scene, 6, Skinned(kA, kNewPartition, { 1 }));
		const auto drawn = [&](const void* a_key) { return static_cast<const void*>(scene.mirror.Geometry(a_key)->mesh.get()); };
		Check(drawn(kA) == kNewPartition && drawn(kB) == kNewPartition, "a partition captured through one geometry is the skin's");
		Check(!drawn(kC), "a geometry with its own buffers keeps them");
		auto changes = scene.mirror.TakeChanges();
		Check((Changed(changes, kB, RecordType::Geometry) & GeometryRecord::kSkin) != 0, "the other geometry's change is reported");
		CaptureSkinned(scene, 5, Skinned(Object(13), kOldPartition, { 1 }));
		Check(drawn(Object(13)) == kNewPartition, "an older capture on the skin takes the newest partition");
	}

	/** @brief A plugin's release of a mesh names the geometries whose records have it, whatever wrote the records. */
	void AReleasedMesh()
	{
		const void* const oldMesh = Object(40);
		const void* const newMesh = Object(41);
		const auto drawing = [](const void* a_key, const void* a_mesh) {
			GeometryRecord record;
			record.key = a_key;
			record.rendererData = a_mesh;
			record.property = kProperty;
			return record;
		};
		auto scene = World();
		CaptureSkinned(scene, 2, drawing(kA, oldMesh));
		CaptureSkinned(scene, 3, drawing(kB, oldMesh));
		scene.mirror.MeshReleased(oldMesh, 5);
		Check(scene.mirror.TakeMeshHolders() == std::vector<const void*>{ kA, kB }, "both geometries on the released mesh");

		SceneCapture::Update update{ GeometryRecord::kRenderer, drawing(kA, newMesh) };
		update.sequence = 6;
		scene.mirror.UpdateTaking(update);
		CaptureSkinned(scene, 7, drawing(kB, newMesh));
		scene.mirror.MeshReleased(oldMesh, 8);
		Check(scene.mirror.TakeMeshHolders().empty(), "an update and a capture both move a geometry off the old mesh");
		scene.mirror.MeshReleased(newMesh, 9);
		Check(scene.mirror.TakeMeshHolders() == std::vector<const void*>{ kA, kB }, "and onto the new one");
	}

	void WriteHidden(Scene& a_scene, std::uint64_t a_number, bool a_hidden)
	{
		NodeRecord record;
		record.key = kA;
		record.flags = a_hidden ? 1u : 0u;
		SceneCapture::Update update{ NodeRecord::kHidden, record };
		update.sequence = a_number;
		a_scene.mirror.Update(update);
	}

	/** @brief A bit that the hidden sweep read counts only against what was written and captured before it. */
	void AReadHiddenBit()
	{
		using HiddenSweep::Verdict;
		Scene scene;
		const auto judge = [&](bool a_hidden, std::uint64_t a_number) { return HiddenSweep::Judge(scene.mirror.Node(kA), a_hidden, a_number); };
		Check(judge(true, 5) == Verdict::Unknown, "an object with no record");
		scene.Batch(1);
		scene.Capture(10, { Node(kA, kCell) });
		Check(judge(false, 20) == Verdict::Same, "the captured bit");
		Check(judge(true, 9) == Verdict::Outranked, "a read before the capture");
		Check(judge(true, 11) == Verdict::Differs, "a store that no hook saw");
		WriteHidden(scene, 30, true);
		Check(judge(false, 29) == Verdict::Outranked, "a read before a hook's store");
		Check(judge(false, 31) == Verdict::Differs, "a store that no hook saw, after a hook's");
		WriteHidden(scene, 31, false);
		Check(judge(true, 30) == Verdict::Outranked, "a read before the sweep's own event");
		// A capture that began before the store but is pushed after it: the store stays, and its number with it.
		scene.Capture(25, { Node(kA, kCell) });
		Check(judge(true, 28) == Verdict::Outranked, "a read between an older capture and the store");
		Check(judge(true, 40) == Verdict::Differs, "a read after both");
	}

	/** @brief a_full differs from an empty record in every field. Each one that is copied over no longer does. */
	// A material written in place, against the attach, the swap and the updates of a property that names it.
	void AMaterialWrittenInPlace()
	{
		const void* const kProperty = Object(20);
		const void* const kSkinMaterial = Object(21);
		const void* const kOverlayMaterial = Object(22);
		// The records count references on the view, so it has the three functions of an IUnknown.
		using Count = unsigned long(__stdcall*)(void*);
		const Count count = [](void*) -> unsigned long { return 1; };
		const Count functions[3]{ count, count, count };
		const Count* object = functions;
		auto* const kView = reinterpret_cast<ID3D11ShaderResourceView*>(&object);
		constexpr std::uint32_t kAllFields = (1u << PropertyRecord::kFieldCount) - 1;
		auto property = [&](const void* a_material, float a_alpha, bool a_empty) {
			PropertyRecord record;
			record.key = kProperty;
			record.lighting = true;
			record.material = a_material;
			record.materialAlpha = a_alpha;
			record.emptyOverlay = a_empty;
			return record;
		};
		auto attach = [&](Scene& a_scene, std::uint64_t a_number, const PropertyRecord& a_property) {
			SceneCapture::Records records;
			records.nodes = { Node(kA, kWorld) };
			records.nodes.front().kind = SceneCapture::kKindGeometry;
			GeometryRecord geometry;
			geometry.key = kA;
			geometry.property = kProperty;
			records.geometries = { geometry };
			records.properties = { a_property };
			records.sequence = a_number;
			a_scene.mirror.Apply(records);
		};
		auto update = [&](Scene& a_scene, std::uint64_t a_number, const PropertyRecord& a_property) {
			SceneCapture::Update change{ kAllFields, a_property };
			change.sequence = a_number;
			a_scene.mirror.UpdateTaking(change);
		};
		auto shows = [&](const Scene& a_scene, float a_alpha, bool a_empty) {
			const auto* record = a_scene.mirror.Property(kProperty);
			return record && record->materialAlpha == a_alpha && record->emptyOverlay == a_empty;
		};
		auto written = [](std::uint64_t a_number, float a_alpha, bool a_empty) { return SceneMirror::MaterialValues{ .surface = { a_alpha, a_empty, a_number } }; };
		{
			// The attach is recorded with the empty texture, and the plugin fills the overlay before the batch.
			Scene scene;
			scene.mirror.WriteMaterial(kOverlayMaterial, written(6, 0.5f, false));
			scene.Batch(10);
			attach(scene, 5, property(kOverlayMaterial, 1.0f, true));
			Check(shows(scene, 0.5f, false), "an attach older than its material's values takes them");
			const auto changes = scene.mirror.TakeChanges();
			const auto change = changes.find(SceneMirror::Key(kProperty, RecordType::Property));
			Check(change != changes.end() && change->second == (PropertyRecord::kMaterialAlpha | PropertyRecord::kMaterialOther), "and they are reported");
			attach(scene, 8, property(kOverlayMaterial, 0.25f, true));
			Check(shows(scene, 0.25f, true), "a capture newer than the values read the material itself");
		}
		{
			// The attach is applied a batch later.
			Scene scene;
			scene.mirror.WriteMaterial(kOverlayMaterial, written(6, 0.5f, false));
			scene.Batch(4);
			scene.Batch(10);
			attach(scene, 5, property(kOverlayMaterial, 1.0f, true));
			Check(shows(scene, 0.5f, false), "the values wait for an attach that is still to come");
		}
		{
			// Held properties take the values at once, and a property's own newer update stays, whatever the order they are applied in.
			Scene scene;
			scene.Batch(20);
			attach(scene, 5, property(kOverlayMaterial, 1.0f, true));
			scene.mirror.WriteMaterial(kOverlayMaterial, written(6, 0.5f, false));
			Check(shows(scene, 0.5f, false), "a held property takes its material's values");
			update(scene, 9, property(kOverlayMaterial, 0.75f, false));
			scene.mirror.WriteMaterial(kOverlayMaterial, written(8, 0.25f, true));
			Check(shows(scene, 0.75f, false), "an update newer than the values stays");
			scene.mirror.WriteMaterial(kOverlayMaterial, written(7, 0.1f, true));
			Check(shows(scene, 0.75f, false), "values older than the held ones change nothing");
			attach(scene, 5, property(kOverlayMaterial, 1.0f, true));
			Check(shows(scene, 0.75f, false), "and neither does the attach applied again");
		}
		{
			// The property is given another material, which had been written after the swap was recorded.
			Scene scene;
			scene.Batch(20);
			attach(scene, 5, property(kSkinMaterial, 1.0f, false));
			scene.mirror.WriteMaterial(kSkinMaterial, written(9, 0.1f, true));
			scene.mirror.WriteMaterial(kOverlayMaterial, written(8, 0.5f, false));
			update(scene, 7, property(kOverlayMaterial, 1.0f, true));
			Check(shows(scene, 0.5f, false), "a swap takes the new material's values, not the old one's");
			scene.mirror.WriteMaterial(kSkinMaterial, written(12, 0.2f, true));
			Check(shows(scene, 0.5f, false), "a material the property left no longer writes it");
		}
		{
			// The texture's view comes by its load, numbered apart from the alpha.
			Scene scene;
			scene.Batch(20);
			SceneMirror::MaterialValues loaded;
			loaded.diffuse.view.copy_from(kView);
			loaded.diffuse.sequence = 9;
			scene.mirror.WriteMaterial(kOverlayMaterial, loaded);
			attach(scene, 7, property(kOverlayMaterial, 0.5f, false));
			const auto* record = scene.mirror.Property(kProperty);
			Check(record->diffuseView == kView && record->diffuseHeld.get() == kView, "a texture loaded after the capture gives its view");
			scene.mirror.WriteMaterial(kOverlayMaterial, written(6, 0.1f, true));
			Check(shows(scene, 0.5f, false) && record->diffuseView == kView, "and older values of the rest do not come with it");
			update(scene, 8, property(kOverlayMaterial, 0.75f, false));
			record = scene.mirror.Property(kProperty);
			Check(shows(scene, 0.75f, false) && record->diffuseView == kView, "an update recorded before the load keeps the view");
		}
	}

	template <class Record>
	void EveryFieldIsCopied(const Record& a_full, std::uint32_t a_uncompared = 0)
	{
		Record record;
		Check(a_full.Differ(record) == (((1u << Record::kFieldCount) - 1) & ~a_uncompared), "a field's change isn't seen");
		for (std::uint32_t n = 0; n < Record::kFieldCount; ++n) {
			record.Assign(a_full, 1u << n);
			Check(!(a_full.Differ(record) & (1u << n)), "a field isn't copied");
		}
		Check(!a_full.Differ(record), "the copied fields undo each other");
	}

	void RecordsCopyEveryField()
	{
		NodeRecord node;
		node.parent = node.rtti = node.userData = node.switchChild = node.treeLodSwitch = kA;
		node.kind = SceneCapture::kKindGeometry;
		node.gate = 1;
		node.flags = 1u | NodeRecord::RecordFlags(node.kind);
		node.formType = 1;
		node.formID = 1;
		node.actor = node.controllers = node.body = node.switchCurrent = node.emittance = true;
		node.children = { kB };
		node.captured = { kC };
		node.switchIndex = 1;
		node.switchFlags = 1;
		node.bsx = 1;
		node.facts = 1;
		node.currentFade = node.fadeAmount = 0.5f;
		node.fadeLevel = node.fadeDoor = node.fade109 = node.fadeType = 1;
		node.fadeNear = node.fadeFar = 1.0f;
		EveryFieldIsCopied(node, NodeRecord::kName);

		GeometryRecord geometry;
		geometry.type = 1;
		geometry.ownBuffers = true;
		geometry.rendererData = geometry.skin = geometry.skinRtti = geometry.skinPartition = geometry.skinData = kA;
		geometry.property = geometry.alpha = geometry.layerProperty = geometry.altIndexList = kB;
		const auto buffer = static_cast<ID3D11Buffer*>(const_cast<void*>(kC));
		geometry.vertexBuffer = geometry.indexBuffer = geometry.altIndexBuffer = buffer;
		geometry.vertexDesc = geometry.shapeVertexDesc = 1;
		geometry.vertexCount = geometry.triangleCount = geometry.boneCount = geometry.altPrimCount = 1;
		geometry.levelEnds[1][1] = 1;
		geometry.particles.capacity = 1;
		geometry.mesh = { std::shared_ptr<const void>(), static_cast<const SkinMesh*>(kA) };
		geometry.shown = { 1 };
		geometry.extraValues[1] = 1;
		geometry.multiParams.back() = 1.0f;
		geometry.ranges.resize(1);
		EveryFieldIsCopied(geometry);

		PropertyRecord property;
		property.rtti = property.material = property.diffuseView = property.fadeNode = property.emissive = kA;
		property.flags = 1;
		property.materialAlpha = property.alpha = 0.5f;
		property.feature = 1;
		property.contributorBits = 1;
		property.emptyOverlay = property.controllers = property.shadowPasses = property.effectData = property.blockOut = true;
		property.projected.back() = property.landBlend.back() = 1.0f;
		EveryFieldIsCopied(property);

		AlphaRecord alpha;
		alpha.flags = 1;
		alpha.threshold = 1;
		alpha.rtti = kA;
		alpha.controllers = true;
		EveryFieldIsCopied(alpha);
	}
}

int main()
{
	RecordsCopyEveryField();
	AReadHiddenBit();
	AnAttachTakesItsSlot();
	AParentCapturedLater();
	AParentCapturedBatchesLater();
	ADisplacedChild();
	TwoAttachesPushedInTheOtherOrder();
	AMovedChild();
	ACaptureOlderThanADetach();
	AWholeListStillApplies();
	TwoWritesPushedInTheOtherOrder();
	ChangedFieldsAreReported();
	ASkinsShownPartitions();
	ASkinsNewPartition();
	AReleasedMesh();
	AMaterialWrittenInPlace();
	std::puts("scene mirror tests passed");
	return 0;
}
