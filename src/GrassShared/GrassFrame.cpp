#include "GrassFrame.h"

#include "Utils/Zones.h"
#include <ORGModuleServices/Async/PublishedValue.h>

namespace GrassShared
{
	namespace
	{
		// Written by the settings UI and the render thread, read by DCLF: each publish swaps in a whole snapshot.
		org::async::PublishedValue<const CullSettings> settings;
		org::async::PublishedValue<const CollisionConstants> collision;

		std::atomic<WindSource> windSource{ nullptr };
	}

	void PublishSettings(const CullSettings& published)
	{
		auto snapshot = std::make_shared<CullSettings>(published);
		snapshot->valid = true;
		settings.Publish(std::move(snapshot));
	}

	CullSettings Settings()
	{
		if (auto snapshot = settings.Load())
			return *snapshot;
		return {};
	}

	void SetWindSource(WindSource a_source)
	{
		windSource.store(a_source, std::memory_order_release);
	}

	bool StepWind(const float (&a_eye)[3], float a_waveStep, WindFrame& a_out)
	{
		DCLF_ZONE("CS.Grass.StepWind");
		const auto source = windSource.load(std::memory_order_acquire);
		return source && source(a_eye, a_waveStep, a_out);
	}

	void PublishCollision(const CollisionConstants& published)
	{
		collision.Publish(std::make_shared<const CollisionConstants>(published));
	}

	bool LatestCollision(CollisionConstants& out)
	{
		auto snapshot = collision.Load();
		if (!snapshot)
			return false;
		out = *snapshot;
		return true;
	}
}
