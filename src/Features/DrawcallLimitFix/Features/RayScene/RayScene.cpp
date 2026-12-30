#include "Features/DrawcallLimitFix/Features/RayScene/RayScene.h"

#include "Features/DrawcallLimitFix/Features/RayScene/RayStructures.h"
#include "Features/DrawcallLimitFix/Features/RayScene/RayVerify.h"
#include "Utils/Switches.h"

#include <rhi.h>
#include <rhi_feature_info.h>

#include <optional>
#include <string>

namespace DCLF::Features::RayScene
{
	namespace
	{
		/** @brief Empty when it can have one. */
		std::string WhyUnavailable(rhi::Device a_device)
		{
			::RayTracingFeatureInfo info{};
			if (!rhi::IsOk(a_device.QueryFeatureInfo(&info.header)))
				return "the device reports no ray tracing support";
			std::string missing;
			const auto need = [&](bool a_has, std::string_view a_name) {
				if (!a_has)
					missing += fmt::format("{}{}", missing.empty() ? "" : ", ", a_name);
			};
			need(info.accelerationStructure, "acceleration structures");
			need(info.rayQuery, "ray queries");
			need(info.accelerationStructureCompaction, "acceleration structure compaction");
			need(info.accelerationStructureViews, "acceleration structures in the descriptor heap");
			return missing.empty() ? std::string() : fmt::format("the device has no {}", missing);
		}

		void Install(Api::InstallContext& a_context)
		{
			if (Wanted()) {
				a_context.RegisterFeatureObjectBit({ .bit = kFeatureFading, .applies = &FadesOnly });
				a_context.RegisterFeatureObjectBit({ .bit = kFeatureObjectLod, .applies = &IsObjectLodShape });
			}
			RegisterSmoke(a_context);
			RegisterGrass(a_context);
			RegisterTreeLod(a_context);
			RegisterStructures(a_context);
			RegisterPasses(a_context);
			RegisterAgreement(a_context);
			if (!Verifying())
				return;
			RegisterCensus(a_context);
		}
	}

	bool Wanted()
	{
		static const bool wanted = ::Switches::On("CS_DCLF_RAY_SCENE");
		return wanted;
	}

	bool Verifying()
	{
		static const bool verifying = Wanted() && ::Switches::On("CS_DCLF_RAY_SCENE_VERIFY");
		return verifying;
	}

	std::uint64_t BudgetBytes()
	{
		static const std::uint64_t bytes = ::Switches::Number("CS_DCLF_RAY_SCENE_BUDGET_MB", 2048) << 20;
		return bytes;
	}

	std::uint32_t MostPosedTriangles()
	{
		static const auto most = static_cast<std::uint32_t>(std::min<std::uint64_t>(::Switches::Number("CS_DCLF_RAY_SCENE_POSED_TRIANGLES", kBodyTriangles), kBodyTriangles));
		return most;
	}

	bool Available(rhi::Device a_device)
	{
		static std::optional<bool> s_available;  // render thread
		if (!s_available) {
			const auto why = WhyUnavailable(a_device);
			s_available = why.empty();
			if (why.empty())
				logger::info("[RayScene] available, with a budget of {} MB", BudgetBytes() >> 20);
			else
				logger::warn("[RayScene] unavailable: {}", why);
		}
		return *s_available;
	}

	Api::Feature Feature()
	{
		return { "ray-scene", &Install };
	}
}
