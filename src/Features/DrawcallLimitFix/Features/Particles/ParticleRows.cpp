// The particle systems' palette rows class: five rows per particle of the capacity bucket, plus placement rows. Each
// render expands them with the camera it draws with (Expand below), from the copies the sampling job holds.

#include "Features/DrawcallLimitFix/Features/Particles/Particles.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Extensions/PaletteRows.h"
#include "SceneRenderer/Extensions/QuadPattern.h"

#include <cstring>

namespace DCLF::Features::Particles
{
	namespace
	{
		// A particle's vertices are pulled from the system's palette block, by the quads the engine's own index list names (FUN_140e4d280).
		bool GeometrySource(Api::PaletteGeometrySource& a_source)
		{
			return Extensions::QuadPatternSource(a_source.units, a_source);
		}

		// Follow is the producer's alone.
		void BeginRun(const Api::PaletteRowsRun& a_run)
		{
			auto& snapshots = ParticleSnapshots::Get();
			for (auto& item : a_run.items)
				item.state = snapshots.Follow(item.geometry);
		}

		// Particle data is never read here. The quads are left to the renders: the write holds the snapshot and places the row.
		// Without a snapshot the block's rows stay zero: no quads.
		void SampleChunk(const Api::PaletteRowsChunk& a_chunk)
		{
			auto& snapshots = ParticleSnapshots::Get();
			for (auto& write : a_chunk.writes) {
				ParticleSnapshots::Expanded expanded;
				auto& record = *static_cast<ParticleSnapshots::Record*>(write.state);
				const std::uint32_t quads = write.rows / ParticleSnapshots::kRowsPerParticle;
				write.held = snapshots.Hold(record, quads, write.firstPerson, expanded);
				if (!expanded.snapshot)
					continue;
				std::memcpy(write.world, expanded.world, sizeof(write.world));
				std::memcpy(write.bound, expanded.bound, sizeof(write.bound));
				write.placed = true;
				// The quads are relative to the bound's centre, which is no part of the system's motion.
				write.blends = !expanded.worldSpace;
			}
		}

		void EndRun(const Api::PaletteRowsRun&)
		{
			ParticleSnapshots::Get().EndRun();
		}

		ParticleSnapshots::Camera CameraOf(const Api::PaletteRowsCamera& a_camera)
		{
			ParticleSnapshots::Camera camera;
			if (!a_camera.valid)
				return camera;
			// The world rotation's columns: forward first, up second, right third (SetCameraData's view data).
			const auto& r = a_camera.rotation;
			for (int i = 0; i < 3; ++i) {
				camera.forward[i] = r[i * 3 + 0];
				camera.up[i] = r[i * 3 + 1];
				camera.right[i] = r[i * 3 + 2];
			}
			std::memcpy(camera.eye, a_camera.eye, sizeof(camera.eye));
			camera.valid = true;
			return camera;
		}

		// A render's expansion of the held snapshots, each faced to its block's camera.
		void Expand(const Api::PaletteRowsExpand& a_expand)
		{
			auto& snapshots = ParticleSnapshots::Get();
			constexpr auto kRows = ParticleSnapshots::kRowsPerParticle;
			for (auto& write : a_expand.writes)
				write.liveRows = kRows * snapshots.ExpandHeld(write.held, CameraOf(*write.camera), write.rows / kRows, write.liveRows / kRows, write.palette);
		}
	}

	void RegisterRows(Api::InstallContext& a_context)
	{
		a_context.RegisterPaletteRows({ .name = "particles",
			.itemClass = Api::FrameValueItemClass::ParticleSystem,
			.rule = ParticleSnapshots::kBlockRule,
			.geometrySource = &GeometrySource,
			.beginRun = &BeginRun,
			.sampleChunk = &SampleChunk,
			.endRun = &EndRun,
			.expand = &Expand });
	}
}
