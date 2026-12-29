#pragma once

#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Gpu/SceneTreeLane.h"
#include "SceneRenderer/Gpu/SceneWrites.h"
#include "SceneRenderer/Shading/LightingConstants.h"

#include <ORGModuleServices/Async/ThreadLogs.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

namespace SceneRenderer::ScenePublish
{
	// ---- What is kept, and what the hooks write of it ----

	/** @brief A watched node's world bound and, for a BSFadeNode, its fade values. */
	struct NodeValues
	{
		float bound[4]{ 0.0f, 0.0f, 0.0f, -1.0f };  // centre and radius
		float currentFade = 1.0f;                   // BSFadeNode +0x130
		std::uint8_t lodType = 0;                   // BSFadeNode +0x153
		bool ignoreFade = false;                    // kIgnoreFade
		std::uint16_t unused = 0;
	};
	static_assert(sizeof(NodeValues) == 24);

	struct PropertyFlags
	{
		std::uint64_t flags = 0;
		const void* fadeNode = nullptr;  // a key
		std::uint64_t lighting = 0;
	};
	struct MaterialAlpha
	{
		float alpha = 1.0f;  // a Lighting property's
	};
	struct PropertyValues
	{
		PropertyFlags flags;
		MaterialAlpha material;
		LightingShadingInputs shading;
	};
	struct AlphaValues
	{
		std::uint16_t flags = 0;
	};

	/** @brief A geometry's shader, alpha and layer property. */
	struct GeometryValues
	{
		const void* property = nullptr;
		const void* alpha = nullptr;
		const void* layer = nullptr;
		bool operator==(const GeometryValues&) const = default;
		template <class Visit>
		void Shared(Visit&& a_visit) const;
	};
	static_assert(std::has_unique_object_representations_v<PropertyFlags> && std::has_unique_object_representations_v<AlphaValues> &&
					  std::has_unique_object_representations_v<GeometryValues> && sizeof(MaterialAlpha) == sizeof(float),
		"ValueTypes hashes and compares their bytes, so they have no padding");

	/** @brief A placement's transform half. The rows of its turn and then of its palette come with it as bytes. */
	struct PlacementWrite
	{
		float transform[28]{};
		std::uint16_t turnRows = 0;  // of the bytes' rows
		bool moving = false;
		bool drawnIsWorld = false;
		bool worldUpdated = false;
		std::uint8_t unused[3]{};  // no padding, because the bytes up to here are hashed
		std::uint64_t hash = 0;    // with the rows'
	};
	static_assert(offsetof(PlacementWrite, unused) == 117 && sizeof(PlacementWrite) == 128);
	/** @brief Which placement the lane has. Only its readers' copies hold the placement itself. */
	struct PlacementSeen
	{
		std::uint64_t hash = 0;
	};
	struct PlacementEntry
	{
		PlacementEntry() = default;
		/** @brief a_number is the write's, and unique. */
		PlacementEntry(const PlacementWrite& a_write, std::span<const std::byte> a_rows, std::uint64_t a_number) :
			worldUpdated(a_write.worldUpdated)
		{
			std::memcpy(values.transform, a_write.transform, sizeof(values.transform));
			values.moving = a_write.moving;
			values.drawnIsWorld = a_write.drawnIsWorld;
			values.write = a_number;
			const auto* rows = reinterpret_cast<const std::array<float, 4>*>(a_rows.data());
			const std::size_t count = a_rows.size() / sizeof(*rows);
			if (a_write.turnRows)
				values.turn = std::make_shared<const PlacementRows::TurnRows>(rows, rows + a_write.turnRows);
			if (count > a_write.turnRows)
				values.palette = std::make_shared<const std::vector<std::array<float, 4>>>(rows + a_write.turnRows, rows + count);
		}

		Placement values;
		// False when an attach read the place before the engine's world update wrote it: Pending until a write hook reads it again.
		bool worldUpdated = false;
	};

	/** @brief LatestValues' Types (SceneWrites.h). */
	struct ValueTypes
	{
		enum Kind : std::size_t
		{
			kNode,
			kProperty,
			kAlpha,
			kPointers,
			kPlace
		};
		using Values = std::tuple<NodeValues, PropertyValues, AlphaValues, GeometryValues, PlacementSeen>;
		using Writes = std::tuple<NodeValues, PropertyFlags, MaterialAlpha, LightingShadingInputs, AlphaValues, GeometryValues, PlacementWrite>;
		using Bytes = std::span<const std::byte>;

		static constexpr ValueTarget Of(std::type_identity<NodeValues>) { return { kNode }; }
		static constexpr ValueTarget Of(std::type_identity<PropertyFlags>) { return { kProperty, 0 }; }
		static constexpr ValueTarget Of(std::type_identity<MaterialAlpha>) { return { kProperty, 1 }; }
		static constexpr ValueTarget Of(std::type_identity<LightingShadingInputs>) { return { kProperty, 2 }; }
		static constexpr ValueTarget Of(std::type_identity<AlphaValues>) { return { kAlpha }; }
		static constexpr ValueTarget Of(std::type_identity<GeometryValues>) { return { kPointers }; }
		static constexpr ValueTarget Of(std::type_identity<PlacementWrite>) { return { kPlace }; }

		/** @brief The write's place in Writes, by which ReadOrders tells them apart. */
		template <class W>
		static constexpr std::size_t kSlot = []<std::size_t... At>(std::index_sequence<At...>) {
			return ((std::is_same_v<W, std::tuple_element_t<At, Writes>> ? At : 0) + ...);
		}(std::make_index_sequence<std::tuple_size_v<Writes>>{});

		static std::uint64_t HashOf(const void* a_from, std::size_t a_size) { return ankerl::unordered_dense::hash<std::string_view>{}({ static_cast<const char*>(a_from), a_size }); }
		template <class W>
		static std::uint64_t Hash(const W& a_write, Bytes a_bytes)
		{
			const auto hash = HashOf(&a_write, sizeof(a_write));
			return a_bytes.empty() ? hash : hash ^ std::rotl(HashOf(a_bytes.data(), a_bytes.size()), 1);
		}
		static std::uint64_t Hash(const PlacementWrite& a_write, Bytes) { return a_write.hash; }
		static std::uint64_t Hash(const LightingShadingInputs& a_write, Bytes)
		{
			const struct
			{
				std::uint64_t flags;
				const void* emissiveKey;
				float values[13];
				std::uint32_t bits;
			} packed{ a_write.flags, a_write.emissiveKey,
				{ a_write.envmapLODFade, a_write.specularLODFade, a_write.alpha, a_write.materialAlpha, a_write.refractionPower, a_write.emissiveMult, a_write.emissive[0], a_write.emissive[1], a_write.emissive[2],
					a_write.portColour[0], a_write.portColour[1], a_write.portColour[2], a_write.portColour[3] },
				(a_write.hasMaterial ? 1u : 0u) | (a_write.hasEmissive ? 2u : 0u) | (a_write.read ? 4u : 0u) };
			static_assert(sizeof(packed) == 72);
			static_assert(sizeof(LightingShadingInputs) == 80 && offsetof(LightingShadingInputs, read) == 74, "a new field also goes into this hash");
			return HashOf(&packed, sizeof(packed));
		}

		template <class W>
		static bool Equal(const W& a_one, const W& a_two)
		{
			return std::memcmp(&a_one, &a_two, sizeof(W)) == 0;
		}
		static bool Same(const NodeValues& a_value, const NodeValues& a_write, Bytes) { return Equal(a_value, a_write); }
		static bool Same(const PropertyValues& a_value, const PropertyFlags& a_write, Bytes) { return Equal(a_value.flags, a_write); }
		static bool Same(const PropertyValues& a_value, const MaterialAlpha& a_write, Bytes) { return Equal(a_value.material, a_write); }
		static bool Same(const PropertyValues& a_value, const LightingShadingInputs& a_write, Bytes) { return a_value.shading == a_write; }
		static bool Same(const AlphaValues& a_value, const AlphaValues& a_write, Bytes) { return a_value.flags == a_write.flags; }
		static bool Same(const GeometryValues& a_value, const GeometryValues& a_write, Bytes) { return a_value == a_write; }
		static bool Same(const PlacementSeen& a_value, const PlacementWrite& a_write, Bytes) { return a_value.hash == a_write.hash; }
		static void Put(NodeValues& a_value, const NodeValues& a_write, Bytes) { a_value = a_write; }
		static void Put(PropertyValues& a_value, const PropertyFlags& a_write, Bytes) { a_value.flags = a_write; }
		static void Put(PropertyValues& a_value, const MaterialAlpha& a_write, Bytes) { a_value.material = a_write; }
		static void Put(PropertyValues& a_value, const LightingShadingInputs& a_write, Bytes) { a_value.shading = a_write; }
		static void Put(AlphaValues& a_value, const AlphaValues& a_write, Bytes) { a_value = a_write; }
		static void Put(GeometryValues& a_value, const GeometryValues& a_write, Bytes) { a_value = a_write; }
		static void Put(PlacementSeen& a_value, const PlacementWrite& a_write, Bytes) { a_value.hash = a_write.hash; }
	};

	template <class Visit>
	void GeometryValues::Shared(Visit&& a_visit) const
	{
		for (const void* key : { property, layer })
			if (key)
				a_visit(std::integral_constant<std::size_t, ValueTypes::kProperty>{}, key);
		if (alpha)
			a_visit(std::integral_constant<std::size_t, ValueTypes::kAlpha>{}, alpha);
	}

	/**
	 * @brief The values an attach's hook read of its objects, for the lane with its message. In one piece of memory, since there are some twenty
	 * thousand attaches in half a minute's flight, most of one or two geometries.
	 */
	class AttachValues
	{
	public:
		/** @brief For geometries without skins, each with a property of its own. */
		void Expect(std::size_t a_geometries)
		{
			memory.reserve(a_geometries * (SizeOf<PlacementWrite> + SizeOf<GeometryValues> + SizeOf<PropertyFlags> + SizeOf<MaterialAlpha> + SizeOf<LightingShadingInputs> + SizeOf<AlphaValues>));
		}
		template <class W>
		void Add(const ObjectWrite<W>& a_write, std::span<const std::byte> a_bytes)
		{
			static_assert(std::is_trivially_copyable_v<ObjectWrite<W>> && alignof(ObjectWrite<W>) <= kAlign);
			const Head head{ static_cast<std::uint32_t>(ValueTypes::kSlot<W>), static_cast<std::uint32_t>(a_bytes.size()) };
			const auto at = memory.size();
			memory.resize(at + SizeOf<W> + Rounded(a_bytes.size()));
			std::memcpy(&memory[at], &head, sizeof(head));
			std::memcpy(&memory[at + sizeof(head)], &a_write, sizeof(a_write));
			if (!a_bytes.empty())
				std::memcpy(&memory[at + SizeOf<W>], a_bytes.data(), a_bytes.size());
		}
		/** @brief a_visit(const ObjectWrite<W>&, bytes), in their order. */
		template <class Visit>
		void ForEach(Visit&& a_visit) const
		{
			for (std::size_t at = 0; at < memory.size();) {
				Head head;
				std::memcpy(&head, &memory[at], sizeof(head));
				[&]<std::size_t... Slot>(std::index_sequence<Slot...>) {
					(void)((head.slot == Slot && (at += Visited<std::tuple_element_t<Slot, ValueTypes::Writes>>(at, head.bytes, a_visit), true)) || ...);
				}(std::make_index_sequence<std::tuple_size_v<ValueTypes::Writes>>{});
			}
		}

	private:
		struct Head
		{
			std::uint32_t slot = 0, bytes = 0;
		};
		static constexpr std::size_t kAlign = sizeof(Head);
		static constexpr std::size_t Rounded(std::size_t a_size) { return (a_size + kAlign - 1) & ~(kAlign - 1); }
		template <class W>
		static constexpr std::size_t SizeOf = sizeof(Head) + ((sizeof(ObjectWrite<W>) + kAlign - 1) & ~(kAlign - 1));
		template <class W, class Visit>
		std::size_t Visited(std::size_t a_at, std::uint32_t a_bytes, Visit& a_visit) const
		{
			ObjectWrite<W> write;
			std::memcpy(&write, &memory[a_at + sizeof(Head)], sizeof(write));
			a_visit(std::as_const(write), std::span(memory).subspan(a_at + SizeOf<W>, a_bytes));
			return SizeOf<W> + Rounded(a_bytes);
		}
		std::vector<std::byte> memory;
	};

	/** @brief The write hooks' reads of the engine, on their way to the composer's lane. */
	namespace ValueLane
	{
		/** @brief Before any hook publishes. a_wake asks for a pass of the lane. */
		void Install(void (*a_wake)());
		void SetSampler(PlacementSampler a_sample);

		// ---- Write hooks, any thread, after the engine's write. What they are given is alive ----

		/** @brief What answers to a_key (SceneTree::Version::Answering), or with a_under everything below the object. */
		void PublishKey(const void* a_key, bool a_under);
		void PublishNode(const RE::NiAVObject& a_node);
		/** @brief Only a_object's own values. It may have gone by now. */
		void PublishObject(const void* a_object);
		/** @brief PublishNode for an object that may be no fade node or still under construction. It isn't followed until the tree knows it. */
		void PublishIfFade(const void* a_object);
		void PublishFlags(const RE::BSShaderProperty& a_property);
		void PublishMaterialAlpha(const RE::BSShaderProperty& a_property);
		void PublishShading(const RE::BSShaderProperty& a_property);
		void PublishAlpha(const RE::NiAlphaProperty& a_alpha);
		/** @brief With the values of the properties, which the lane may not have yet. */
		void PublishPointers(const RE::BSGeometry& a_geometry);
		/** @brief In the hook of attach a_number, with its SequenceHold open. From now on this thread's publishes know the objects too. */
		std::shared_ptr<const AttachValues> ReadAttached(const RE::NiAVObject& a_root, std::uint64_t a_number, const std::shared_ptr<const SceneCapture::Records>& a_records);

		NodeValues ReadNode(const RE::NiAVObject& a_node);

		// ---- The main thread ----

		/** @brief Reads what a hook's publish may have missed. */
		void PublishOwed();
		/** @brief At the capture, with HDT-SMP: reads the skins no actor owns. Its solver stores bones' worlds without calling an engine writer. */
		void PublishPhysicsSkins();
		/** @brief CS_DCLF_VALUE_CHECK: reads everything in the world, for the lane to compare. */
		void ReadToCheck();

		// ---- The lane ----

		struct LogTag;
		template <class>
		struct LogsOf;
		template <class... W>
		struct LogsOf<std::tuple<W...>>
		{
			using Type = org::async::ThreadLogs<LogTag, KeyWrite, ObjectWrite<W>...>;
		};
		using Logs = typename LogsOf<ValueTypes::Writes>::Type;
		using Latest = LatestValues<ValueTypes>;

		template <class Out>
		void Seed(Latest& a_latest, const AttachValues& a_values, Out& a_out)
		{
			a_values.ForEach([&](const auto& a_write, std::span<const std::byte> a_bytes) { a_latest.Seed(a_write, a_bytes, a_out); });
		}
		/**
		 * @brief Takes what was logged before the last Logs::Mark. a_tree has every message sent before that, published, and Gone was called for
		 * what it took apart. a_floor: every attach numbered below it is one of those messages.
		 */
		template <class Out>
		void Take(Latest& a_latest, const TreeLane::Tree& a_tree, std::uint64_t a_floor, Out& a_out)
		{
			const auto& version = a_tree.Last();
			const bool noEnds = !a_tree.Ending();
			(void)Logs::TakeMarked([&]<class W>(const W& a_write, std::span<const std::byte> a_bytes) {
				if constexpr (std::is_same_v<W, KeyWrite>)
					a_latest.Log(a_write);
				else
					a_latest.Log(a_write, a_bytes, version, noEnds, a_out);
			});
			a_latest.Settle(version, a_floor, a_tree.LastEntered(), [&](const void* a_key) { return a_tree.EnteredWith(a_key); }, a_out);
		}
		/** @brief To the main thread. */
		void SendOwed(std::vector<Latest::OwedRead>&& a_owed);
		/** @brief Compares ReadToCheck's reads with a_latest, which has had every log since, and with its placements. */
		void Check(const Latest& a_latest, const TreeLane::Tree& a_tree, const std::function<const PlacementEntry*(const void*)>& a_placement);

		/** @brief The lane, for Stats on any thread. */
		void NoteCounts(const Latest& a_latest);
		std::string Stats();
	}
}
