// The test command "physics.bodies=<label>": every non-fixed Havok body near the player, sorted, with a hash.
#include "Testing/Providers/Providers.h"

#if !defined(CS_RELEASE_PROFILE)

#	include "Testing/Testing.h"
#	include "Utils/Hash.h"

#	include <algorithm>
#	include <bit>
#	include <string>
#	include <vector>

namespace Testing::Providers
{
	namespace
	{
		/** @brief A hkpRigidBody's translation (hkpEntity +0x150 motion, +0x20 motion state, +0x30 translation). */
		std::uintptr_t BodyTranslation(RE::bhkRigidBody* a_body)
		{
			auto* hk = a_body ? a_body->referencedObject.get() : nullptr;
			return hk ? reinterpret_cast<std::uintptr_t>(hk) + 0x1A0 : 0;
		}

		void CollectBodies(RE::NiAVObject* a_object, std::vector<RE::bhkRigidBody*>& a_out, std::size_t a_limit, int a_depth = 0)
		{
			if (!a_object || a_out.size() >= a_limit || a_depth > 32)
				return;
			if (auto* collision = a_object->GetCollisionObject()) {
				if (auto* body = collision->body.get() ? skyrim_cast<RE::bhkRigidBody*>(collision->body.get()) : nullptr)
					a_out.push_back(body);
			}
			if (auto* node = a_object->AsNode()) {
				for (auto& child : node->GetChildren())
					CollectBodies(child.get(), a_out, a_limit, a_depth + 1);
			}
		}

		/** @brief Every non-fixed body of the references within 4000 units. It reads the world under its lock and hooks nothing. */
		bool LogBodies(const std::string& a_label, std::string& a_error)
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			auto* tes = RE::TES::GetSingleton();
			auto* cell = player ? player->GetParentCell() : nullptr;
			auto* world = cell ? cell->GetbhkWorld() : nullptr;
			if (!player || !tes || !world) {
				a_error = "no player, cell or Havok world";
				return false;
			}
			struct Body
			{
				std::uint32_t form;
				std::uint32_t index;
				std::uint32_t type;
				float x, y, z;
			};
			std::vector<Body> bodies;
			auto* lock = reinterpret_cast<RE::BSReadWriteLock*>(reinterpret_cast<std::uintptr_t>(world) + 0xC598);
			lock->LockForRead();
			tes->ForEachReferenceInRange(player, 4000.0f, [&](RE::TESObjectREFR* a_ref) {
				std::vector<RE::bhkRigidBody*> found;
				CollectBodies(a_ref ? a_ref->Get3D() : nullptr, found, 64);
				for (std::uint32_t i = 0; i < found.size(); ++i) {
					const auto at = BodyTranslation(found[i]);
					if (!at)
						continue;
					const auto type = *reinterpret_cast<const std::uint8_t*>(reinterpret_cast<std::uintptr_t>(found[i]->referencedObject.get()) + 0x150 + 0x10);
					if (type == 5)  // fixed
						continue;
					const auto* p = reinterpret_cast<const float*>(at);
					bodies.push_back({ a_ref->GetFormID(), i, type, p[0], p[1], p[2] });
				}
				return RE::BSContainer::ForEachResult::kContinue;
			});
			lock->UnlockForRead();
			std::ranges::sort(bodies, [](const Body& a, const Body& b) { return a.form != b.form ? a.form < b.form : a.index < b.index; });
			Util::Fnv1a hash;
			std::string lines;
			for (const auto& body : bodies) {
				for (const float v : { body.x, body.y, body.z })
					hash.Mix(std::bit_cast<std::uint32_t>(v));
				lines += fmt::format("\n  {:08X}#{} type {} {:.5f} {:.5f} {:.5f}", body.form, body.index, body.type, body.x, body.y, body.z);
			}
			logger::info("[Physics] bodies '{}': {} bodies, hash {:016x}{}", a_label, bodies.size(), hash.Value(), lines);
			return true;
		}
	}

	void RegisterPhysics()
	{
		RegisterFeatureCommand("physics", "bodies", &LogBodies);
	}
}

#endif
