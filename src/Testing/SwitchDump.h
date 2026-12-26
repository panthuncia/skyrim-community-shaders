#pragma once

namespace Testing
{
	/**
	 * @brief kPostPostLoad, after the features: with CS_TEST_LIST_SWITCHES=1, writes every switch the game knows to
	 * CommunityShaders-Switches.json in the log folder, which is cs-test's schema (tools/cs-test/switches.json), and ends the process
	 * (outcome passed in a test run).
	 */
	void DumpSwitchesIfAsked();
}
