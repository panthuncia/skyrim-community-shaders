// Coordinator::UpdateMaterialBindings and its helpers. Scene lane.

#include "Internal.h"
#include "Utils/Zones.h"

namespace SceneRenderer::Scene
{
	namespace
	{
		// A character-light pass's t11 comes from the frame, so its record holds the modes but no view.
		constexpr std::uint32_t kCharacterLightTexture = 11;
		constexpr std::uint32_t kFeatureSourceTag = DCLF::GpuTextures::Tag(DCLF::GpuTextures::Source::Feature);
		constexpr std::size_t kMaterialLogEntries = std::size_t(1) << 15;
	}

	void Coordinator::UpdateMaterialBindings()
	{
		DCLF_ZONE("CS.DCLF.Scene.MaterialBindings");
		auto& mb = materialBindings;
		if (lookups.materials.size() < tables.materials.size())
			lookups.materials.resize(tables.materials.size());
		if (mb.held.size() < tables.materials.size())
			mb.held.resize(tables.materials.size(), 0);
		const auto relocated = TakeRelocated(mb.relocationCursor);
		// A rejection is written too. An owner's last release runs on the cleanup queue, never on this thread.
		std::vector<std::uint32_t> waiting;
		mb.replies.Drain([&](DCLF::GpuTextures::Reply&& a_reply) {
			if (a_reply.cookie != mb.cookie) {
				++mb.stats.stale;
				return;
			}
			++mb.stats.answered;
			if (const auto it = mb.inFlight.find(a_reply.view); it != mb.inFlight.end()) {
				for (const std::uint32_t slot : it->second)
					mb.waiting.erase(std::pair{ a_reply.view, slot });
				waiting.insert(waiting.end(), it->second.begin(), it->second.end());
				mb.inFlight.erase(it);
			}
			// The import was superseded by a move meanwhile, so the waiting slots ask again.
			if (a_reply.view && DCLF::GpuTextures::Superseded(a_reply.binding.owner.get())) {
				++mb.stats.superseded;
				return;
			}
			if (a_reply.binding.owner) {
				auto& cached = mb.cache[a_reply.view];
				cached.owner = a_reply.binding.owner;
				cached.index = a_reply.binding.index;
				// Amortized cleanup of entries whose import nobody holds.
				for (std::uint32_t i = 0; i < 2 && !mb.cache.empty(); ++i) {
					mb.cacheSweep = (mb.cacheSweep + 1) % mb.cache.size();
					if (const auto swept = mb.cache.begin() + static_cast<std::ptrdiff_t>(mb.cacheSweep); swept->second.owner.expired())
						mb.cache.erase(swept);
				}
			} else {
				++mb.stats.rejected;
			}
			mb.arrived[a_reply.view] = std::move(a_reply.binding);
		});
		// The null bindings are published with the import context that any answer needs, so after the drain every answer taken finds them.
		// Bind needs them to tell a cube slot from a flat one.
		TakeFixedBindings();
		for (const std::uint32_t slot : waiting)
			ResolveMaterialBinding(slot);
		mb.arrived.clear();
		FollowRelocatedTextures(relocated);
		UpdateHeightBounds();
		// A cursor behind the log resolves every used slot.
		const auto& log = tables.materialLog;
		if (!mb.cursor.Continues(log, 0)) {
			Tables::ForEachBit(tables.usedMaterialBits, [&](std::uint32_t a_slot) { ResolveMaterialBinding(a_slot); });
			mb.cursor.Restart(0);
		} else {
			for (const std::uint32_t slot : mb.cursor.Unread(log))
				ResolveMaterialBinding(slot);
		}
		mb.cursor.Advance(log);
		const auto& used = tables.usedMaterialBits;
		mb.usedSeen.resize(used.size(), 0);
		for (std::size_t word = 0; word < used.size(); ++word) {
			for (std::uint64_t added = used[word] & ~mb.usedSeen[word]; added; added &= added - 1)
				ResolveMaterialBinding(static_cast<std::uint32_t>(word * 64 + std::countr_zero(added)));
			mb.usedSeen[word] = used[word];
		}
	}

	struct Coordinator::MaterialTextureBinder
	{
		/** @brief One texture or feature slot whose binding changes. */
		struct Change
		{
			std::uint32_t* index = nullptr;
			ID3D11ShaderResourceView** seen = nullptr;
			ID3D11ShaderResourceView* view = nullptr;
			DCLF::GpuTextures::Binding binding;
			bool feature = false, clear = false;
			std::uint32_t at = 0;
		};

		Coordinator& self;
		std::uint32_t slot;
		bool wasResolved;
		const Lookups::MaterialOwners* owners;  // the owners held now (the entry's block, immutable)
		// Gathered first and applied together, so a material never draws a mix of its previous and new textures.
		std::array<Change, kPixelTextureSlots + Extensions::kFeatureTextureSlots> changes{};
		std::uint32_t count = 0;
		bool pending = false;
		bool holdable = true;  // every pending slot has a previous binding to keep drawing

		const void* OwnerOf(bool a_feature, std::uint32_t a_at) const
		{
			return owners ? (a_feature ? owners->features[a_at] : owners->textures[a_at]).get() : nullptr;
		}

		void Bind(ID3D11ShaderResourceView* a_view, std::uint32_t a_sourceTag, std::uint32_t& a_index, bool a_feature, std::uint32_t a_at,
			ID3D11ShaderResourceView*& a_seen, bool a_cube = false)
		{
			const void* owner = OwnerOf(a_feature, a_at);
			// Asked anew if a move superseded its import, holding the old one meanwhile.
			if (a_seen == a_view && owner && a_index != Lookups::kNone && !(a_view && DCLF::GpuTextures::Superseded(owner)))
				return;
			// A null view asked for is a Texture2D's, which a cube slot must not read.
			const auto& fixed = self.sharedBindings.fixed;
			auto binding = !a_view && a_cube && fixed ? fixed->nullCube : self.MaterialViewBinding(a_view, a_sourceTag, slot);
			if (binding.pending) {
				pending = true;
				holdable = holdable && owner && a_index != Lookups::kNone;
			} else if (a_view && !a_feature && fixed && binding.owner) {
				// Some meshes name a file of another kind than the slot's: the Ebony Mail has a flat picture as its environment map. The shader's
				// read of such a descriptor is undefined, so the slot reads zero, as it does in D3D11. The slot remembers no view then, since
				// the owner of a null binding is not a view's import.
				using enum DCLF::GpuTextures::ViewKind;
				if (DCLF::GpuTextures::KindOf(binding.owner.get()) != (a_cube ? Cube : Texture2D)) {
					binding = a_cube ? fixed->nullCube : fixed->null;
					a_view = nullptr;
				}
			}
			changes[count++] = { &a_index, &a_seen, a_view, std::move(binding), a_feature, false, a_at };
		}

		void Clear(std::uint32_t& a_index, bool a_feature, std::uint32_t a_at, ID3D11ShaderResourceView*& a_seen)
		{
			if (a_index == Lookups::kNone && !OwnerOf(a_feature, a_at) && !a_seen)
				return;
			changes[count++] = { &a_index, &a_seen, nullptr, {}, a_feature, true, a_at };
		}

		/** @brief Whether the entry keeps its whole previous binding: a resolved material waiting on a view each of whose slots had one. */
		bool Hold() const { return pending && holdable && wasResolved; }

		/** @brief Writes every change into the entry. The owners that change go to a_next, marked in the moved masks. */
		void Apply(bool& a_changed, bool& a_ownersChanged, Lookups::MaterialOwners& a_next, std::uint32_t& a_texturesMoved, std::uint32_t& a_featuresMoved)
		{
			for (std::uint32_t i = 0; i < count; ++i) {
				auto& c = changes[i];
				const void* owner = OwnerOf(c.feature, c.at);
				auto& moved = c.feature ? a_featuresMoved : a_texturesMoved;
				auto& nextOwner = c.feature ? a_next.features[c.at] : a_next.textures[c.at];
				const std::uint32_t index = c.clear ? Lookups::kNone : c.binding.index;
				const bool ownerChanged = owner != c.binding.owner.get();
				a_changed |= ownerChanged || *c.index != index;
				if (ownerChanged) {
					a_ownersChanged = true;
					moved |= 1u << c.at;
					nextOwner = std::move(c.binding.owner);
				}
				*c.index = index;
				*c.seen = c.view;
			}
		}
	};

	Coordinator::RelocatedTextures Coordinator::TakeRelocated(std::uint64_t& a_cursor)
	{
		RelocatedTextures relocated;
		relocated.complete = DCLF::GpuTextures::Get().RelocatedViews(a_cursor, relocated.views);
		return relocated;
	}

	void Coordinator::FollowRelocatedTextures(const RelocatedTextures& a_relocated)
	{
		auto& mb = materialBindings;
		const auto& [moved, complete] = a_relocated;
		if (complete && moved.empty())
			return;
		// The log overran, so every slot checks its bindings.
		const ankerl::unordered_dense::set<ID3D11ShaderResourceView*> views(moved.begin(), moved.end());
		for (std::uint32_t slot = 0; slot < lookups.materials.size(); ++slot) {
			const auto& entry = lookups.materials[slot];
			if (!entry.key.first)
				continue;
			bool names = false;
			for (auto* view : entry.views)
				names = names || (view && views.contains(view));
			for (auto* view : entry.featureViews)
				names = names || (view && views.contains(view));
			// A null view's owner is the null descriptor, not an import. A view with no owner was rejected, and may be importable now.
			if (!complete) {
				const Lookups::MaterialOwners none;
				const auto& block = entry.bindingBlock ? *entry.bindingBlock : none;
				auto moves = [](const auto* a_view, const auto& a_owner) { return a_view && (!a_owner || DCLF::GpuTextures::Superseded(a_owner.get())); };
				for (std::size_t t = 0; t < std::min(block.textures.size(), entry.views.size()); ++t)
					names = names || moves(entry.views[t], block.textures[t]);
				for (std::size_t f = 0; f < std::min(block.features.size(), entry.featureViews.size()); ++f)
					names = names || moves(entry.featureViews[f], block.features[f]);
			}
			if (!names)
				continue;
			++mb.stats.followed;
			// An unused slot draws nothing, so it lets its bindings and the old storage go until used again.
			if (slot < tables.materials.size() && tables.materialSlots.Alive(slot) && tables.MaterialUsed(slot))
				ResolveMaterialBinding(slot, true);
			else
				RetireMaterialBinding(slot);
		}
	}

	void Coordinator::ResolveMaterialBinding(std::uint32_t a_slot, bool a_force)
	{
		auto& mb = materialBindings;
		// Only a used slot, since the used set certifies the views a record holds. A freed slot keeps its entry until its retirement comes back.
		if (a_slot >= tables.materials.size() || a_slot >= tables.materialSlotKey.size() || a_slot >= tables.materialVersion.size() ||
			!tables.materialSlots.Alive(a_slot) || !tables.MaterialUsed(a_slot))
			return;
		const auto& key = tables.materialSlotKey[a_slot];
		if (!key.first)
			return;
		if (lookups.materials.size() < tables.materials.size())
			lookups.materials.resize(tables.materials.size());
		if (mb.held.size() < tables.materials.size())
			mb.held.resize(tables.materials.size(), 0);
		const auto& material = tables.materials[a_slot];
		// Read before the entry is written, since a write copies its chunk when a publication shares it.
		if (const auto& current = lookups.materials[a_slot]; !a_force && current.key == key && current.resolved && !mb.held[a_slot] &&
															 current.recordVersion == tables.materialVersion[a_slot] && current.written == material.textureWritten)
			return;
		auto& entry = lookups.materials.Mutable(a_slot);
		bool changed = false;
		if (entry.key != key) {
			entry = {};  // a predecessor incarnation contributes no binding
			entry.key = key;
			entry.textureIndex.fill(Lookups::kNone);
			entry.featureIndex.fill(Lookups::kNone);
			mb.held[a_slot] = 0;
			changed = true;
		}
		// A member joined because its material resolved. It keeps its previous views until the new ones are answered, since nothing else draws it.
		const bool wasResolved = entry.resolved;
		MaterialTextureBinder binder{ *this, a_slot, wasResolved, entry.bindingBlock.get() };
		const std::uint32_t textureWritten = material.textureWritten & ~(MaterialSources::FrameCharacterLight(key.second) ? 1u << kCharacterLightTexture : 0u);
		const std::uint32_t cubes = MaterialSources::CubeSlots(material.kind, key.second);
		for (std::uint32_t t = 0; t < kPixelTextureSlots; ++t) {
			if ((textureWritten >> t) & 1)
				binder.Bind(material.textures[t], t, entry.textureIndex[t], false, t, entry.views[t], ((cubes >> t) & 1) != 0);  // a null view: the null descriptor
			else
				binder.Clear(entry.textureIndex[t], false, t, entry.views[t]);
		}
		for (std::uint32_t f = 0; f < Extensions::kFeatureTextureSlots; ++f) {
			if (material.featureTextures[f])
				binder.Bind(material.featureTextures[f], kFeatureSourceTag + f, entry.featureIndex[f], true, f, entry.featureViews[f]);
			else
				binder.Clear(entry.featureIndex[f], true, f, entry.featureViews[f]);
		}
		// The material draws its previous binding whole until every view it now names is answered, then switches all its slots at once.
		// The answers so far are kept, or the cache would let them go while the rest are asked.
		if (binder.Hold()) {
			auto& kept = mb.heldAnswers[a_slot];
			kept.clear();
			for (std::uint32_t i = 0; i < binder.count; ++i)
				if (binder.changes[i].binding.owner)
					kept.push_back(binder.changes[i].binding.owner);
			mb.held[a_slot] = 1;
			return;
		}
		mb.heldAnswers.erase(a_slot);
		bool ownersChanged = false;
		Lookups::MaterialOwners next;  // the owners that change, sealed into a new block after
		std::uint32_t texturesMoved = 0, featuresMoved = 0;
		binder.Apply(changed, ownersChanged, next, texturesMoved, featuresMoved);
		// It is not drawn until the answer resolves it.
		const bool pending = binder.pending;
		if (entry.resolved == pending) {
			changed = true;
			if (!pending)
				++mb.stats.resolved;
		}
		entry.resolved = !pending;
		entry.written = material.textureWritten;  // the record's, so a character-light pass's is not resolved again every pass
		entry.recordVersion = tables.materialVersion[a_slot];
		mb.held[a_slot] = 0;
		next.height = MaterialHeightBounds(a_slot, material, entry, binder.owners, next, texturesMoved);
		if (next.height != (binder.owners ? binder.owners->height : nullptr))
			changed = ownersChanged = true;
		entry.heightBounds = next.height ? next.height->Ref() : RenderGraph::BufferRef{};
		if (ownersChanged)
			entry.bindingBlock = SealMaterialOwners(key.first, binder.owners, next, texturesMoved, featuresMoved);
		if (changed)
			mb.MarkChanged(a_slot);
	}

	std::shared_ptr<const DCLF::HeightBounds::Pyramid> Coordinator::MaterialHeightBounds(std::uint32_t a_slot, const MaterialRecord& a_material,
		const Lookups::Material& a_entry, const Lookups::MaterialOwners* a_held, const Lookups::MaterialOwners& a_next, std::uint32_t a_texturesMoved)
	{
		if (!a_material.heightSlot)
			return nullptr;
		const std::uint32_t t = a_material.heightSlot - 1u;
		auto* view = a_entry.views[t];
		// A null view's owner is the null descriptor, not an import.
		if (!view || a_entry.textureIndex[t] == Lookups::kNone)
			return nullptr;
		static const std::shared_ptr<const void> kNoOwner;
		const auto& owner = ((a_texturesMoved >> t) & 1) ? a_next.textures[t] : (a_held ? a_held->textures[t] : kNoOwner);
		auto& mb = materialBindings;
		auto pyramid = DCLF::HeightBounds::Get().Request(view, owner, a_entry.textureIndex[t], a_material.heightChannel, mb.heightReplies);
		if (!pyramid || pyramid->Built())
			return pyramid;
		auto& waiter = mb.heightWaiters[pyramid.get()];
		waiter.pyramid = std::move(pyramid);
		waiter.slots.insert(a_slot);
		// The texture has another window than the bounds were built from. They are close enough to draw with until the new ones are.
		if (a_held && a_held->height && a_held->height->Of(view, a_material.heightChannel))
			return a_held->height;
		return nullptr;
	}

	void Coordinator::UpdateHeightBounds()
	{
		auto& mb = materialBindings;
		std::vector<std::uint32_t> slots;
		mb.heightReplies.Drain([&](const DCLF::HeightBounds::Pyramid* a_pyramid) {
			// The answer of a waiter dropped by a reset names nothing.
			if (const auto it = mb.heightWaiters.find(a_pyramid); it != mb.heightWaiters.end()) {
				slots.insert(slots.end(), it->second.slots.begin(), it->second.slots.end());
				mb.heightWaiters.erase(it);
			}
		});
		const auto resolve = [&](std::uint32_t a_slot) {
			if (a_slot < tables.materials.size() && tables.materialSlots.Alive(a_slot) && tables.MaterialUsed(a_slot))
				ResolveMaterialBinding(a_slot, true);
			else if (a_slot < lookups.materials.size() && lookups.materials[a_slot].key.first)
				lookups.materials.Mutable(a_slot).recordVersion = ~0ull;  // no record's, so it is resolved once it is used again
		};
		for (const std::uint32_t slot : slots)
			resolve(slot);
		if (const auto serial = DCLF::HeightBounds::Get().WantedSerial(); serial != mb.heightSerial) {
			mb.heightSerial = serial;
			for (std::uint32_t slot = 0; slot < lookups.materials.size(); ++slot)
				resolve(slot);
		}
	}

	std::shared_ptr<const Lookups::MaterialOwners> Coordinator::SealMaterialOwners(const RE::BSShaderMaterial* a_material, const Lookups::MaterialOwners* a_held,
		Lookups::MaterialOwners& a_next, std::uint32_t a_texturesMoved, std::uint32_t a_featuresMoved)
	{
		auto& mb = materialBindings;
		bool any = false;
		for (std::uint32_t t = 0; t < a_next.textures.size(); ++t) {
			if (!((a_texturesMoved >> t) & 1) && a_held)
				a_next.textures[t] = a_held->textures[t];
			any |= static_cast<bool>(a_next.textures[t]);
		}
		for (std::uint32_t f = 0; f < a_next.features.size(); ++f) {
			if (!((a_featuresMoved >> f) & 1) && a_held)
				a_next.features[f] = a_held->features[f];
			any |= static_cast<bool>(a_next.features[f]);
		}
		if (!any)
			return nullptr;
		// A material's passes often name the same textures, so its slots share one block.
		auto& shared = mb.sealed[a_material];
		if (auto block = shared.lock(); block && block->textures == a_next.textures && block->features == a_next.features && block->height == a_next.height) {
			++mb.work.sealShared;
			return block;
		}
		std::vector<std::shared_ptr<const void>> list;
		list.reserve(a_next.textures.size() + a_next.features.size() + 1);
		list.insert(list.end(), a_next.textures.begin(), a_next.textures.end());
		list.insert(list.end(), a_next.features.begin(), a_next.features.end());
		if (a_next.height)
			list.push_back(a_next.height);
		a_next.lease = DCLF::GpuTextures::Get().Seal(std::move(list));
		auto block = std::make_shared<const Lookups::MaterialOwners>(std::move(a_next));
		shared = block;
		++mb.work.sealed;
		// Amortized cleanup of blocks nobody holds.
		for (std::uint32_t i = 0; i < 2 && !mb.sealed.empty(); ++i) {
			mb.sealedSweep = (mb.sealedSweep + 1) % mb.sealed.size();
			if (const auto swept = mb.sealed.begin() + static_cast<std::ptrdiff_t>(mb.sealedSweep); swept->second.expired())
				mb.sealed.erase(swept);
		}
		return block;
	}

	DCLF::GpuTextures::Binding Coordinator::MaterialViewBinding(ID3D11ShaderResourceView* a_view, std::uint32_t a_sourceTag, std::uint32_t a_slot)
	{
		auto& mb = materialBindings;
		if (const auto it = mb.arrived.find(a_view); it != mb.arrived.end())
			return it->second;
		if (const auto it = mb.cache.find(a_view); it != mb.cache.end()) {
			if (auto owner = it->second.owner.lock(); owner && !(a_view && DCLF::GpuTextures::Superseded(owner.get()))) {
				++mb.stats.cached;
				return { it->second.index, std::move(owner) };
			}
			mb.cache.erase(it);
		}
		// The material does not keep its textures' views alive, so the slot pins each view. The request takes its own reference at once.
		auto [waiters, asked] = mb.inFlight.try_emplace(a_view);
		if (asked) {
			DCLF::GpuTextures::Get().Request(a_view, a_sourceTag, mb.replies, mb.cookie);
			++mb.stats.requested;
		}
		if (mb.waiting.emplace(a_view, a_slot).second)
			waiters->second.push_back(a_slot);
		else
			++mb.work.waitersDeduped;
		return { Lookups::kNone, {}, true };
	}

	void Coordinator::RetireMaterialBinding(std::uint32_t a_slot)
	{
		auto& mb = materialBindings;
		if (a_slot >= lookups.materials.size())
			return;
		// The owners' last release runs on the cleanup queue, whichever publication holder lets go last.
		lookups.materials.Mutable(a_slot) = {};
		if (a_slot < mb.held.size())
			mb.held[a_slot] = 0;
		mb.heldAnswers.erase(a_slot);
		mb.MarkChanged(a_slot);
		++mb.stats.retired;
	}

	void Coordinator::ResetMaterialBindings()
	{
		auto& mb = materialBindings;
		mb.held.clear();
		mb.heldAnswers.clear();
		mb.changed.clear();
		mb.changedMark.clear();
		mb.inFlight.clear();
		mb.waiting.clear();
		mb.heightWaiters.clear();
		mb.sealed.clear();
		mb.sealedSweep = 0;
		mb.cache.clear();
		mb.arrived.clear();
		mb.usedSeen.clear();
		mb.cursor = {};
		++mb.cookie;
	}

	void Coordinator::VersionMaterialBindings()
	{
		DCLF_ZONE("CS.DCLF.Scene.VersionMaterialBindings");
		auto& mb = materialBindings;
		if (lookups.materialVersions.size() < lookups.materials.size())
			lookups.materialVersions.resize(lookups.materials.size(), 0);
		if (mb.changed.empty())
			return;
		for (const std::uint32_t slot : mb.changed) {
			mb.changedMark[slot] = 0;
			if (slot >= lookups.materials.size())
				continue;
			// A retired slot's empty entry has no version, as before it resolved.
			const std::uint32_t version = lookups.materials[slot].key.first ? lookups.NextVersion() : 0u;
			lookups.materials.Mutable(slot).version = version;
			lookups.materialVersions[slot] = version;
			lookups.materialLog.Push(slot);
		}
		mb.stats.versioned += mb.changed.size();
		mb.changed.clear();
		// A reader behind the trim reads every pair again.
		lookups.materialLog.Trim(kMaterialLogEntries);
		// A build against the old entries may have deferred draws they now resolve, or read an index they let go of.
		++lookups.generation;
	}
}
