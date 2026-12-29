#pragma once

#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Model/SceneMirror.h"

#include <array>
#include <cstdint>
#include <string>

namespace DCLF::Diagnostics
{
#if defined(CS_NO_DCLF_DIAGNOSTICS)
	inline void InstallMirrorParity() {}
	inline std::string TakeMirrorParityLines() { return {}; }
#else
	void InstallMirrorParity();
	/** @brief Since the last call, newline-terminated, or empty. */
	std::string TakeMirrorParityLines();
#endif

	/** @brief The names of a_fields in a record of a_type. */
	inline std::string MirrorFieldNames(std::size_t a_type, std::uint32_t a_fields)
	{
		return a_type == 0 ? SceneMirror::Fields<SceneCapture::NodeRecord>(a_fields) :
		       a_type == 1 ? SceneMirror::Fields<SceneCapture::GeometryRecord>(a_fields) :
		       a_type == 2 ? SceneMirror::Fields<SceneCapture::PropertyRecord>(a_fields) :
		                     SceneMirror::Fields<SceneCapture::AlphaRecord>(a_fields);
	}

	using MirrorCounts = std::array<std::array<std::uint64_t, SceneMirror::kMaxFields>, SceneMirror::kTypes>;

	/** @brief a_label and the counts by record type and field that are not zero. */
	inline std::string MirrorFieldCounts(const char* a_label, const MirrorCounts& a_counts)
	{
		std::string out;
		for (std::size_t type = 0; type < SceneMirror::kTypes; ++type)
			for (std::uint32_t f = 0; f < SceneMirror::kMaxFields; ++f)
				if (a_counts[type][f]) {
					const auto name = MirrorFieldNames(type, 1u << f);
					out += fmt::format("{}{} {} {}", out.empty() ? "" : ", ", SceneMirror::kTypeNames[type], name.empty() ? "?" : name, a_counts[type][f]);
				}
		return fmt::format("{} {}", a_label, out.empty() ? "0" : out);
	}
}
