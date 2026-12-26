#pragma once

// CS's side of the programs' builds: the defines its D3D11 builds get. The rest is OMS's
// (ORGModuleServices/Programs/ProgramBuild.h), with CS's environment (RenderGraph::Programs::InstallEnvironment).

#if defined(ORG_MODULE_SERVICES_HAS_DXC)

#	include <ORGModuleServices/Programs/ProgramBuild.h>

namespace RenderGraph::ProgramBuild
{
	using Defines = org::services::ProgramDefines;

	using org::services::program_build::ReadSource;

	/**
	 * @brief Any thread. a_own, marked to take the defines every program shares (State::GetCommonDefines) and the stage's. They join at each
	 * build (RefreshDefines), because they can change while the program lives. The environment's commonDefines.
	 */
	Defines WithCommonDefines(const Defines& a_own, const wchar_t* a_target);

	/**
	 * @brief Any thread. A build's defines: a_defines, marked by WithCommonDefines, with the common ones as they are now. A list without
	 * the mark is unchanged. The environment's refreshDefines.
	 */
	Defines RefreshDefines(const Defines& a_defines);
}

#endif
