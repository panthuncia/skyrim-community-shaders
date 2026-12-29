#pragma once

#include "SceneRenderer/Api/TableFamilies.h"

#include <cstdint>
#include <string_view>

namespace SceneRenderer::Api
{
	class RootListView;
	class RootTestInput;

	struct RootTestOutput
	{
		float distance = 0.0f;          // fade-out distance from the root's centre, 0 for none
		std::uint32_t objectFlags = 0;  // within RootStatesContribution::objectFlags
	};

	/**
	 * @brief The producer of the fade roots' OnVisible state, which decides whether and how faded the objects under them draw. It lists the
	 * roots in a table family and steps their states on the GPU. One contribution only: without it DCLF owns no scene entry.
	 *
	 * - view: any thread holding the tables. Never per object.
	 * - test: per join, never per frame.
	 * - globalsKey: mixes what test reads of the globals into a 32-bit FNV-1a witness. A change rebinds every object.
	 * - kick: render thread, once per frame. Starts the write-back task, which is never joined per frame.
	 * - latchGlobals: without it Core writes a zero eye and a tree height of {0, +infinity}.
	 */
	struct RootStatesContribution
	{
		std::string_view name;
		TableFamilyId family;
		void (*view)(const void* a_columns, RootListView& a_out) = nullptr;
		std::uint32_t objectFlags = 0;
		void (*test)(const RootTestInput& a_input, RootTestOutput& a_out) = nullptr;
		void (*globalsKey)(const RootTestInput& a_input, std::uint32_t& a_witness) = nullptr;
		void (*kick)() = nullptr;
		void (*latchGlobals)(float (&a_eye)[4], float (&a_treeHeight)[2]) = nullptr;
	};
}
