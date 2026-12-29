#include "SceneRenderer/Extensions/RootStates.h"
#include "SceneRenderer/Scene/Model/Tables.h"

#include <algorithm>
#include <iterator>
#include <limits>

namespace SceneRenderer::Extensions
{
	namespace
	{
		// Written only by the early hooks.
		bool rootStatesInstalled = false;
	}

	void NoteRootStatesInstalled() { rootStatesInstalled = true; }
	bool RootStatesInstalled() { return rootStatesInstalled; }

	Api::RootListView RootListOf(const TableFamilies& a_families)
	{
		Api::RootListView view;
		const auto* states = RootStates();
		if (!states)
			return view;
		const auto* family = a_families.Find(states->family);
		if (!family || !family->columns)
			return view;
		states->view(family->columns.get(), view);
		view.objectRoot = family->objectRow;
		view.contentEpoch = family->ContentEpoch();
		return view;
	}

	Api::RootListView RootListOf(const SceneTables& a_tables)
	{
		return RootListOf(a_tables.families);
	}

	void RootStatesTest(const SceneCapture::NodeRecord& a_node, const FrameGlobals& a_globals, Api::RootTestOutput& a_out)
	{
		a_out = {};
		if (const auto* states = RootStates())
			states->test({ &a_node, a_globals }, a_out);
	}

	void RootStatesGlobalsKey(const FrameGlobals& a_globals, std::uint32_t& a_witness)
	{
		if (const auto* states = RootStates(); states && states->globalsKey)
			states->globalsKey({ nullptr, a_globals }, a_witness);
	}

	Api::TableFamilyId RootStatesFamily()
	{
		const auto* states = RootStates();
		return states ? states->family : Api::TableFamilyId{};
	}

	void RootStatesKick()
	{
		if (const auto* states = RootStates(); states && states->kick)
			states->kick();
	}

	void RootStatesLatchGlobals(float (&a_eye)[4], float (&a_treeHeight)[2])
	{
		if (const auto* states = RootStates(); states && states->latchGlobals) {
			states->latchGlobals(a_eye, a_treeHeight);
			return;
		}
		// No camera seen, and the height test off.
		std::fill(std::begin(a_eye), std::end(a_eye), 0.0f);
		a_treeHeight[0] = 0.0f;
		a_treeHeight[1] = std::numeric_limits<float>::infinity();
	}
}
