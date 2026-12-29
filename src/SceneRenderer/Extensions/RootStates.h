#pragma once

#include "SceneRenderer/Api/RootStates.h"
#include "SceneRenderer/Scene/Model/Records.h"

#include <ankerl/unordered_dense.h>

#include <cstdint>
#include <span>
#include <string>

namespace SceneRenderer
{
	struct SceneTables;
	struct FrameGlobals;
	namespace SceneCapture
	{
		struct NodeRecord;
	}
	namespace Extensions
	{
		class TableFamilies;
	}
}

namespace SceneRenderer::Api
{
	// The listed roots of one tables, valid while those tables are held. The producer fills rows, nodes and index, and Core the rest.
	// Empty without a producer or before its family's first write.
	class RootListView
	{
	public:
		std::span<const FadeRootStatic> rows;
		std::span<const void* const> nodes;
		const ankerl::unordered_dense::map<const void*, std::uint32_t>* index = nullptr;
		std::span<const std::uint32_t> objectRoot;
		std::uint64_t contentEpoch = 0;

		std::size_t Size() const { return rows.size(); }
		std::uint32_t Find(const void* a_node) const
		{
			if (!index)
				return kNoFadeRoot;
			const auto it = index->find(a_node);
			return it != index->end() ? it->second : kNoFadeRoot;
		}
		bool Contains(const void* a_node) const { return index && index->contains(a_node); }
		std::uint32_t RootOf(std::uint32_t a_object) const { return a_object < objectRoot.size() ? objectRoot[a_object] : kNoFadeRoot; }
		const void* NodeOf(std::uint32_t a_root) const { return a_root < nodes.size() ? nodes[a_root] : nullptr; }
	};

	// What the root test gets: the fade node's mirror record, never engine memory. Node is null for globalsKey.
	class RootTestInput
	{
	public:
		const SceneCapture::NodeRecord* node = nullptr;
		const FrameGlobals& globals;
	};
}

namespace SceneRenderer::Extensions
{
	struct RootStatesEntry
	{
		std::string name;
		Api::RootStatesContribution contribution;
	};

	void ResolveRootStates(const Api::RootStatesContribution& a_registered);
	// Null without a producer.
	const RootStatesEntry* RootStates();

	// Main thread, from the producer's early hooks, before InstallFeatures. The entry ownership requires them.
	void NoteRootStatesInstalled();
	bool RootStatesInstalled();

	// Any thread holding a_tables, never per object. Empty without a producer.
	Api::RootListView RootListOf(const SceneTables& a_tables);
	Api::RootListView RootListOf(const TableFamilies& a_families);

	// Per join, under the accumulate shard. Zero without a producer.
	void RootStatesTest(const SceneCapture::NodeRecord& a_node, const FrameGlobals& a_globals, Api::RootTestOutput& a_out);
	// Per membership pass. Mixes the producer's globals into the FNV-1a witness.
	void RootStatesGlobalsKey(const FrameGlobals& a_globals, std::uint32_t& a_witness);
	Api::TableFamilyId RootStatesFamily();
	// Render thread, once per frame.
	void RootStatesKick();
	// Render thread, at the depth commit. Without a producer, a zero eye and a {0, +infinity} height.
	void RootStatesLatchGlobals(float (&a_eye)[4], float (&a_treeHeight)[2]);
}
