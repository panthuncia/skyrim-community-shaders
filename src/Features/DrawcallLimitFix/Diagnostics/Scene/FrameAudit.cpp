// The frame audit: what the frame draws with, checked for values no engine transform has, and the object slots by name.
// Diagnostics only, for captures.
#include "FrameAudit.h"

#include "EnginePorts/Textures/GpuTextures.h"
#include "Features/DrawcallLimitFix/Features/Effects/EffectConstants.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Gpu/FrameValues.h"
#include "SceneRenderer/Gpu/ScenePublish.h"
#include "SceneRenderer/Scene/FrameView/FrameView.h"
#include "SceneRenderer/Shading/LightingConstants.h"
#include "TextureStreaming/Streamer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace DCLF::Diagnostics
{
	namespace
	{
		// What a 3x4 row-major transform can be wrong with. Engine transforms are a rotation, a uniform scale and a translation.
		enum class Shape : std::uint8_t
		{
			Fine,
			NotFinite,
			Zero,        // every value 0: never written
			Far,         // a translation past any worldspace
			Collapsed,   // a row of the 3x3 near zero
			HugeScale,   // a scale no object has
			NonUniform,  // rows of different lengths
			Sheared,     // rows not at right angles
			Count
		};
		constexpr std::array<const char*, static_cast<std::size_t>(Shape::Count)> kShapeNames{ "fine", "not finite", "all zero", "far", "collapsed",
			"huge scale", "non-uniform scale", "sheared" };
		// Vanilla land ends near 2^18 units; past 2^20 is no place.
		constexpr float kFarUnits = 1048576.0f;
		constexpr float kMinScale = 1.0e-4f, kMaxScale = 1000.0f, kMaxScaleRatio = 1.1f, kMaxShear = 0.02f;
		// A skin bone's palette translation farther than this from its bound (or 4 radii) is an exploded mesh.
		constexpr float kExplodedUnits = 2000.0f;

		Shape ShapeOf(const float* a_m)
		{
			bool zero = true;
			for (std::uint32_t i = 0; i < 12; ++i) {
				if (!std::isfinite(a_m[i]))
					return Shape::NotFinite;
				zero &= a_m[i] == 0.0f;
			}
			if (zero)
				return Shape::Zero;
			if (std::abs(a_m[3]) > kFarUnits || std::abs(a_m[7]) > kFarUnits || std::abs(a_m[11]) > kFarUnits)
				return Shape::Far;
			float length[3];
			for (std::uint32_t r = 0; r < 3; ++r)
				length[r] = std::sqrt(a_m[r * 4] * a_m[r * 4] + a_m[r * 4 + 1] * a_m[r * 4 + 1] + a_m[r * 4 + 2] * a_m[r * 4 + 2]);
			const float shortest = (std::min)({ length[0], length[1], length[2] }), longest = (std::max)({ length[0], length[1], length[2] });
			if (shortest < kMinScale)
				return Shape::Collapsed;
			if (longest > kMaxScale)
				return Shape::HugeScale;
			if (longest > shortest * kMaxScaleRatio)
				return Shape::NonUniform;
			for (std::uint32_t a = 0; a < 3; ++a)
				for (std::uint32_t b = a + 1; b < 3; ++b) {
					const float dot = a_m[a * 4] * a_m[b * 4] + a_m[a * 4 + 1] * a_m[b * 4 + 1] + a_m[a * 4 + 2] * a_m[b * 4 + 2];
					if (std::abs(dot) > kMaxShear * length[a] * length[b])
						return Shape::Sheared;
				}
			return Shape::Fine;
		}

		/** @brief A slot by its owner, from the mirror's chain facts (CS's copy, no engine read). */
		std::string Who(const Scene::FrameView::Tables& a_tables, std::uint32_t a_slot)
		{
			ScenePublish::ChainFacts facts;
			const auto state = ScenePublish::ChainFactsOf(a_tables.objectGeometry[a_slot], facts);
			// The flags and set phases say whether and where it draws (no set phase and no kObjectMember: not drawn this frame).
			const std::string drawn = fmt::format("flags {:#x}, set {:#x}", a_tables.objects[a_slot].flags,
				a_slot < a_tables.setPhases.size() ? a_tables.setPhases[a_slot] : 0u);
			if (state == ScenePublish::ChainState::Unknown || !facts.ownerID)
				return fmt::format("slot {} (owner not in the mirror; {})", a_slot, drawn);
			return fmt::format("slot {} ({} {:08X}{}; {})", a_slot, RE::FormTypeToString(facts.ownerType), facts.ownerID,
				state == ScenePublish::ChainState::OutOfWorld ? ", out of the world" : "", drawn);
		}

		/** @brief Counts by shape, with the first few named. */
		struct ShapeTally
		{
			std::array<std::uint32_t, static_cast<std::size_t>(Shape::Count)> counts{};
			std::uint32_t checked = 0, named = 0;
			std::string first;
			void Add(Shape a_shape, const std::function<std::string()>& a_name)
			{
				++checked;
				++counts[static_cast<std::size_t>(a_shape)];
				if (a_shape != Shape::Fine && named++ < 6)
					first += fmt::format("\n    {}: {}", kShapeNames[static_cast<std::size_t>(a_shape)], a_name());
			}
			std::string Text() const
			{
				std::string text = fmt::format("{} checked", checked);
				for (std::size_t s = 1; s < counts.size(); ++s)
					text += fmt::format(", {} {}", counts[s], kShapeNames[s]);
				return text + first;
			}
		};

		std::string Matrix(const float* a_m)
		{
			return fmt::format("[{:.4g} {:.4g} {:.4g} {:.6g} | {:.4g} {:.4g} {:.4g} {:.6g} | {:.4g} {:.4g} {:.4g} {:.6g}]", a_m[0], a_m[1], a_m[2], a_m[3], a_m[4], a_m[5],
				a_m[6], a_m[7], a_m[8], a_m[9], a_m[10], a_m[11]);
		}
	}

	std::string AuditDrawnValues()
	{
		const auto& tables = Scene::FrameView::Get().GetTables();
		const auto* rows = FrameValues::Get().RowsIfDone();
		const auto* palettes = FrameValues::Get().PalettesIfDone();
		const std::uint32_t slots = static_cast<std::uint32_t>((std::min)(tables.objects.size(), tables.objectGeometry.size()));
		const auto live = [&](std::uint32_t a_slot) { return tables.objectGeometry[a_slot] && !(tables.objects[a_slot].flags & kObjectFree); };
		const auto inSet = [&](std::uint32_t a_slot) {
			return (tables.objects[a_slot].flags & kObjectMember) || (a_slot < tables.setPhases.size() && tables.setPhases[a_slot]);
		};
		std::string text = fmt::format("DCLF drawn values audit, scene frame {}, {} object slots\n", Scene::FrameView::Get().SceneStep(), slots);

		// Placement rows: the world each object draws at, and its previous world (motion vectors).
		ShapeTally world, previous;
		std::uint32_t hidden = 0, badBound = 0, brokenInSet = 0;
		if (rows) {
			for (std::uint32_t slot = 0; slot < slots && slot < rows->size(); ++slot) {
				if (!live(slot))
					continue;
				const auto& row = (*rows)[slot];
				if (row.bound[3] == kHiddenBoundRadius) {
					++hidden;
					continue;
				}
				badBound += std::isfinite(row.bound[0]) && std::isfinite(row.bound[1]) && std::isfinite(row.bound[2]) && !std::isnan(row.bound[3]) ? 0u : 1u;
				const auto shape = ShapeOf(row.world);
				brokenInSet += shape != Shape::Fine && inSet(slot) ? 1u : 0u;
				world.Add(shape, [&] { return Who(tables, slot) + ' ' + Matrix(row.world); });
				previous.Add(ShapeOf(row.previousWorld), [&] { return Who(tables, slot) + ' ' + Matrix(row.previousWorld); });
			}
			text += fmt::format("\n[placement rows] {} hidden, {} with a bound not finite, {} not fine and in a set (drawn)\n  world: {}\n  previous world: {}\n",
				hidden, badBound, brokenInSet, world.Text(), previous.Text());
		} else
			text += "\n[placement rows] not ready this frame\n";

		// Palettes: each skin's bones (current and previous half), the spread from its bound, and the blocks' layout.
		if (palettes) {
			const auto& materials = tables.materials;
			ShapeTally bones, previousBones;
			std::uint32_t skins = 0, particles = 0, outOfRange = 0, oddRows = 0, shared = 0, exploded = 0, namedExploded = 0, brokenSkinsInSet = 0;
			std::string firstShared, firstExploded;
			std::unordered_map<std::uint32_t, std::uint32_t> blockOwner;
			for (std::uint32_t slot = 0; slot < slots && slot < tables.boneOffset.size() && slot < tables.boneRows.size(); ++slot) {
				const auto& object = tables.objects[slot];
				if (!live(slot) || !(object.flags & kObjectPaletteBlock) || !tables.boneRows[slot])
					continue;
				const std::uint32_t offset = tables.boneOffset[slot], count = tables.boneRows[slot];
				if (const auto [owner, added] = blockOwner.emplace(offset, slot); !added && tables.objectGeometry[owner->second] != tables.objectGeometry[slot] && shared++ == 0)
					firstShared = fmt::format(": first at row {}, {} and {}", offset, Who(tables, owner->second), Who(tables, slot));
				// A particle member's block holds its quads, not bones.
				if (!(object.flags & kObjectNoBindings) && object.materialIndex < materials.size() &&
					materials[object.materialIndex].kind == Features::Effects::kMaterialKindEffect && object.pipelineIndex < tables.pipelines.size() &&
					(tables.pipelines[object.pipelineIndex].passDescriptor & (Features::Effects::EffectFlag::Particles | Features::Effects::EffectFlag::StripParticles))) {
					++particles;
					continue;
				}
				++skins;
				const auto at = PaletteRowsOf(offset, count);
				if (std::size_t(at.previous) + count > palettes->size()) {
					++outOfRange;
					continue;
				}
				if (count % 3) {
					++oddRows;
					continue;
				}
				float m[12];
				const auto load = [&](std::uint32_t a_first, std::uint32_t a_bone) {
					for (std::uint32_t r = 0; r < 3; ++r)
						for (std::uint32_t c = 0; c < 4; ++c)
							m[r * 4 + c] = (*palettes)[a_first + a_bone * 3 + r].v[c];
				};
				const bool haveBound = rows && slot < rows->size() && std::isfinite((*rows)[slot].bound[3]) && (*rows)[slot].bound[3] > 0.0f &&
				                       (*rows)[slot].bound[3] < kFarUnits;
				const float* center = haveBound ? (*rows)[slot].bound : nullptr;
				const float limit = haveBound ? (std::max)(kExplodedUnits, 4.0f * center[3]) : 0.0f;
				float farthest = 0.0f;
				std::uint32_t farBone = 0;
				bool broken = false;
				for (std::uint32_t bone = 0; bone < count / 3; ++bone) {
					load(at.current, bone);
					const auto shape = ShapeOf(m);
					broken |= shape != Shape::Fine;
					bones.Add(shape, [&] { return fmt::format("{} bone {} of {} {}", Who(tables, slot), bone, count / 3, Matrix(m)); });
					if (center) {
						const float x = m[3] - center[0], y = m[7] - center[1], z = m[11] - center[2];
						if (const float d = std::sqrt(x * x + y * y + z * z); std::isfinite(d) && d > farthest) {
							farthest = d;
							farBone = bone;
						}
					}
					load(at.previous, bone);
					previousBones.Add(ShapeOf(m), [&] { return fmt::format("{} bone {} of {} {}", Who(tables, slot), bone, count / 3, Matrix(m)); });
				}
				brokenSkinsInSet += (broken || (center && farthest > limit)) && inSet(slot) ? 1u : 0u;
				if (center && farthest > limit) {
					++exploded;
					if (namedExploded++ < 6)
						firstExploded += fmt::format("\n    {}: bone {} of {} is {:.0f} units from its bound ({:.0f} {:.0f} {:.0f} r {:.0f})", Who(tables, slot), farBone,
							count / 3, farthest, center[0], center[1], center[2], center[3]);
				}
			}
			text += fmt::format(
				"\n[palettes] {} skins, {} particle blocks; {} past the palettes, {} not whole bones, {} sharing a block{}; {} skins with a bone not fine or "
				"exploded and in a set (drawn)\n  bones: {}\n  previous bones: {}\n  exploded (a bone {:.0f}+ units or 4 radii from the bound): {}{}\n",
				skins, particles, outOfRange, oddRows, shared, firstShared, brokenSkinsInSet, bones.Text(), previousBones.Text(), kExplodedUnits, exploded, firstExploded);
		} else
			text += "\n[palettes] not ready this frame\n";

		// Materials: what each drawn object's material binds against its imports. CS's records only: the engine's texture set is not read.
		{
			const auto& lookups = Scene::FrameView::Get().GetLookups();
			std::uint32_t checked = 0, otherKey = 0, textures = 0, unresolved = 0, nothing = 0, nullBound = 0, indexDiffers = 0, superseded = 0, staleWindow = 0, named = 0;
			std::string first;
			std::unordered_set<std::uint32_t> seen;
			for (std::uint32_t slot = 0; slot < slots; ++slot) {
				const auto& object = tables.objects[slot];
				if (!live(slot) || (object.flags & kObjectNoBindings) || object.materialIndex >= lookups.materials.size() || !seen.insert(object.materialIndex).second)
					continue;
				const auto& entry = lookups.materials[object.materialIndex];
				++checked;
				const auto name = [&](std::string_view a_what) {
					if (named++ < 8)
						first += fmt::format("\n    material {} of {}: {}", object.materialIndex, Who(tables, slot), a_what);
				};
				if (object.materialIndex < tables.materialSlotKey.size() && entry.key != tables.materialSlotKey[object.materialIndex]) {
					++otherKey;
					name("its lookup entry was resolved for another material");
				}
				for (std::uint32_t t = 0; t < Lookups::kTextureSlots; ++t) {
					auto* view = entry.views[t];
					if (!view)
						continue;
					++textures;
					std::string path;
					std::uint32_t residentTop = 0, wantedTop = 0;
					const auto file = [&] { return TextureStreaming::Describe(view, path, residentTop, wantedTop) ? fmt::format(" ({}, resident top {}, wanted {})", path, residentTop, wantedTop) : std::string(); };
					const void* owner = entry.bindingBlock ? entry.bindingBlock->textures[t].get() : nullptr;
					if (!entry.resolved || !owner) {
						++unresolved;
						continue;
					}
					if (entry.textureIndex[t] == Lookups::kNone) {
						++nothing;
						name(fmt::format("t{} binds nothing{}", t, file()));
					} else if (entry.textureIndex[t] == lookups.nullTexture) {
						++nullBound;
						name(fmt::format("t{} binds the null texture{}", t, file()));
					} else if (GpuTextures::ImportedIndex(owner) != entry.textureIndex[t]) {
						++indexDiffers;
						name(fmt::format("t{} index {} but its import's {}{}", t, entry.textureIndex[t], GpuTextures::ImportedIndex(owner), file()));
					} else if (GpuTextures::Superseded(owner)) {
						++superseded;
						name(fmt::format("t{} import replaced{}", t, file()));
					} else if (TextureStreaming::IdOf(view)) {
						winrt::com_ptr<ID3D11ShaderResourceView> window;
						window.attach(TextureStreaming::CurrentWindow(view));
						TextureStreaming::GraphWindow graph;
						if (GpuTextures::ImportedWindow(owner) != window.get()) {
							++staleWindow;
							name(fmt::format("t{} imported another window than the current one{}", t, file()));
						} else if (window.get() && TextureStreaming::GraphWindowOf(view, window.get(), graph) && graph.index != entry.textureIndex[t]) {
							++indexDiffers;
							name(fmt::format("t{} index {} but its window's {}{}", t, entry.textureIndex[t], graph.index, file()));
						}
					}
				}
			}
			text += fmt::format(
				"\n[materials] {} drawn materials, {} resolved for another material; textures {}: {} not resolved yet, {} bind nothing, {} bind the null texture, "
				"{} index differs, {} import replaced, {} stale window{}\n",
				checked, otherKey, textures, unresolved, nothing, nullBound, indexDiffers, superseded, staleWindow, first);
		}
		return text;
	}

	std::string SlotTableText(const SceneTables& a_tables)
	{
		std::string text;
		for (std::uint32_t slot = 0; slot < a_tables.objects.size() && slot < a_tables.objectGeometry.size(); ++slot) {
			const auto* geometry = a_tables.objectGeometry[slot];
			if (!geometry)
				continue;
			std::string chain;
			std::uint32_t depth = 0;
			for (const RE::NiAVObject* at = geometry; at && depth < 5; at = at->parent, ++depth)
				chain += fmt::format("{}'{}'", depth ? " < " : "", at->name.c_str() ? at->name.c_str() : "");
			const auto& w = geometry->world;
			text += fmt::format("{}\tflags {:#x}\tgeometry {}\tparent {}\trefs {}\tbound ({:.0f} {:.0f} {:.0f}) r {:.0f}\tworld ({:.0f} {:.0f} {:.0f}) scale {:.3g}\tbones {}+{}\tskin {}\t{}\n",
				slot, a_tables.objects[slot].flags, static_cast<const void*>(geometry), static_cast<const void*>(geometry->parent), geometry->GetRefCount(),
				geometry->worldBound.center.x, geometry->worldBound.center.y, geometry->worldBound.center.z, geometry->worldBound.radius, w.translate.x, w.translate.y,
				w.translate.z, w.scale, slot < a_tables.boneOffset.size() ? a_tables.boneOffset[slot] : 0u, slot < a_tables.boneRows.size() ? a_tables.boneRows[slot] : 0u,
				geometry->GetGeometryRuntimeData().skinInstance ? 1 : 0,
				fmt::format("{} desc {:#x} engine desc {:#x} technique {:#x} type {} stream {}", chain,
					a_tables.objects[slot].geometryIndex < a_tables.geometries.size() ? a_tables.geometries[a_tables.objects[slot].geometryIndex].vertexDesc : 0ull,
					*reinterpret_cast<const std::uint64_t*>(&geometry->GetGeometryRuntimeData().vertexDesc), slot < a_tables.shadowTechnique.size() ? a_tables.shadowTechnique[slot] : 0u,
					static_cast<std::uint32_t>(geometry->GetType().get()), slot < a_tables.streamRow.size() && a_tables.streamRow[slot] != kNoStreamRow && a_tables.streamRow[slot] < a_tables.streamRows.size() ? fmt::format("first {} count {} generation {}", a_tables.streamRows[a_tables.streamRow[slot]].first, a_tables.streamRows[a_tables.streamRow[slot]].count, a_tables.streamRows[a_tables.streamRow[slot]].generation) : std::string("none")));
		}
		return text;
	}
}
