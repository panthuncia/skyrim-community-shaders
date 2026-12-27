// The game half's kept texcoord values, against a read of every entry: with writers in either buffer, controllers that stop, readers a
// flip behind, materials that come and go, and lists that change.

#include "Features/DrawcallLimitFix/Features/TextureTransforms/TexcoordFollow.h"
#include "SceneRenderer/Gpu/TexcoordRecords.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <thread>

using DCLF::Features::TextureTransforms::EntryIndex;
using DCLF::Features::TextureTransforms::TexcoordFollower;
using SceneRenderer::TexcoordRecords;

namespace
{
	void Require(bool a_holds, const char* a_what)
	{
		if (a_holds)
			return;
		std::fprintf(stderr, "TexcoordFollowTests: %s\n", a_what);
		std::abort();
	}

	struct alignas(64) Material
	{
		std::array<TexcoordRecords::Value, 2> buffers{};
	};

	struct List
	{
		struct Entry
		{
			const Material* material = nullptr;
			const void* components = nullptr;
		};
		std::vector<Entry> entries;
		EntryIndex<Material> index;
	};
	using Values = std::vector<TexcoordRecords::Value>;

	struct Engine
	{
		TexcoordRecords records;
		std::uint64_t flips = 1;

		auto Read(const Material& a_material) const
		{
			return [this, &a_material] { return TexcoordRecords::Record{ flips, a_material.buffers }; };
		}
		std::uint32_t Buffer() const { return static_cast<std::uint32_t>(flips & 1); }
		/** @brief A controller's write: the buffer readers do not read until the next flip. */
		void Control(Material& a_material, std::size_t a_component, float a_value)
		{
			a_material.buffers[Buffer() ^ 1][a_component] = a_value;
			records.Publish(&a_material, Read(a_material));
		}
	};

	struct Reader
	{
		TexcoordFollower<List, Material> follower;
		std::shared_ptr<const List> last;
		Values kept;

		/** @brief One frame start: returns how many materials it read, after a compare with the read of every entry. */
		std::size_t Step(Engine& a_engine, const std::shared_ptr<const List>& a_list, std::uint32_t a_buffer, std::uint64_t a_flips)
		{
			Values out(3);  // a reused vector holds old values
			const auto read = follower.Read(*a_list, last.get(), kept, out, a_engine.records, a_buffer, a_flips);
			Require(read != follower.kMissing, "a listed material without a record");
			Require(out.size() == a_list->entries.size(), "the values are not the list's");
			for (std::size_t i = 0; i < out.size(); ++i) {
				const auto& entry = a_list->entries[i];
				if (entry.components)
					continue;
				TexcoordRecords::Value whole{};
				Require(a_engine.records.At(entry.material, a_buffer, a_flips, whole), "no record");
				Require(whole == out[i], "a kept value differs from the full read");
				TexcoordRecords::Value checked{};
				Require(!a_engine.records.AtForCheck(entry.material, a_buffer, a_flips, checked) || checked == out[i], "the check reports a right value");
			}
			last = a_list;
			kept = std::move(out);
			return read;
		}
	};

	std::shared_ptr<const List> ListOf(const std::vector<const Material*>& a_materials)
	{
		auto list = std::make_shared<List>();
		static const int variable = 0;
		for (std::size_t i = 0; i < a_materials.size(); ++i) {
			list->entries.push_back({ a_materials[i], nullptr });
			if (i % 3 == 0)
				list->entries.push_back({ a_materials[i], &variable });
		}
		list->index.Build(list->entries);
		return list;
	}

	void FewWritten()
	{
		Engine engine;
		std::vector<Material> materials(6000);
		std::vector<const Material*> all;
		for (std::size_t m = 0; m < materials.size(); ++m) {
			materials[m].buffers = { { { float(m), 0, 1, 1 }, { float(m), 0, 1, 1 } } };
			engine.records.Hold(&materials[m], engine.Read(materials[m]));
			all.push_back(&materials[m]);
		}
		const auto list = ListOf(all);
		Reader reader;
		Require(reader.Step(engine, list, engine.Buffer(), engine.flips) == materials.size(), "the first read is not of every material");
		Require(reader.Step(engine, list, engine.Buffer(), engine.flips) == 0, "materials at rest are read again");
		for (int step = 0; step < 50; ++step) {
			++engine.flips;
			for (std::size_t m = 0; m < 10; ++m)
				engine.Control(materials[m * 600], 0, 0.01f * float(step + 1));
			Require(reader.Step(engine, list, engine.Buffer(), engine.flips) == 10, "more than the written materials are read");
		}
		// The controllers stop. Their last step left another value in each buffer, so the flips still name one or the other.
		for (int step = 0; step < 4; ++step) {
			++engine.flips;
			Require(reader.Step(engine, list, engine.Buffer(), engine.flips) == 10, "a material with two values is not followed");
		}
		// One more write of the same value brings each to rest.
		for (int write = 0; write < 2; ++write, ++engine.flips)
			for (std::size_t m = 0; m < 10; ++m)
				engine.Control(materials[m * 600], 0, 7.0f);
		Require(reader.Step(engine, list, engine.Buffer(), engine.flips) == 10, "the last writes are not read");
		Require(reader.Step(engine, list, engine.Buffer(), ++engine.flips) == 0, "materials that came to rest are read again");
	}

	/** @brief Writes with no flip between them, as in a paused game: each must ask for a read, also of a material that is read again anyway. */
	void Paused()
	{
		Engine engine;
		std::vector<Material> materials(3);
		for (auto& material : materials)
			engine.records.Hold(&material, engine.Read(material));
		const auto list = ListOf({ &materials[0], &materials[1], &materials[2] });
		Reader reader;
		Require(reader.follower.Written(engine.records), "the first read is not asked for");
		// A controller's last write leaves the second material with two values.
		engine.Control(materials[1], 0, 5.0f);
		reader.Step(engine, list, engine.Buffer(), engine.flips);
		Require(!reader.follower.Written(engine.records), "a read is asked for with nothing written");
		for (int write = 1; write <= 3; ++write)
			for (std::size_t m = 0; m < 2; ++m) {
				materials[m].buffers.fill({ float(write), 0, 1, 1 });
				engine.records.Publish(&materials[m], engine.Read(materials[m]));
				Require(reader.follower.Written(engine.records), "a write at the same flip asks for no read");
				reader.Step(engine, list, engine.Buffer(), engine.flips);
				Require(reader.kept[reader.last->index.first.at(&materials[m])][0] == float(write), "a write at the same flip is not shown");
				Require(!reader.follower.Written(engine.records), "a read write asks for another read");
			}
		// Writing what is there asks for nothing.
		engine.records.Publish(&materials[0], engine.Read(materials[0]));
		Require(!reader.follower.Written(engine.records), "a write of the same value asks for a read");
	}

	void Random(std::uint32_t a_seed)
	{
		std::mt19937 random(a_seed);
		const auto below = [&](std::uint32_t a_end) { return std::uniform_int_distribution<std::uint32_t>(0, a_end - 1)(random); };
		Engine engine;
		std::vector<Material> materials(80);
		std::vector<std::uint32_t> references(materials.size(), 0);
		const auto hold = [&](std::size_t a_at) {
			// A material that nobody held may be a new one at the same address.
			if (!references[a_at]++)
				materials[a_at].buffers.fill({ float(below(4)), 0, 1, 1 });
			engine.records.Hold(&materials[a_at], engine.Read(materials[a_at]));
		};
		std::vector<std::size_t> listed;
		std::shared_ptr<const List> list = ListOf({});
		Reader reader;
		for (int step = 0; step < 2000; ++step) {
			for (std::uint32_t w = below(12); w; --w) {
				auto& material = materials[below(static_cast<std::uint32_t>(materials.size()))];
				if (below(4))
					engine.Control(material, below(4), float(below(3)));
				else {
					// A rewrite in place: both buffers.
					material.buffers.fill({ float(below(3)), float(below(3)), 1, 1 });
					engine.records.Publish(&material, engine.Read(material));
				}
			}
			if (!below(3)) {
				std::vector<std::size_t> next = listed;
				for (std::uint32_t n = below(4); n && !next.empty(); --n)
					next.erase(next.begin() + below(static_cast<std::uint32_t>(next.size())));
				for (std::uint32_t n = below(4); n; --n)
					next.insert(next.begin() + below(static_cast<std::uint32_t>(next.size() + 1)), below(static_cast<std::uint32_t>(materials.size())));
				for (const auto m : next)
					hold(m);
				for (const auto m : listed) {
					engine.records.Release(&materials[m]);
					--references[m];
				}
				listed = std::move(next);
				std::vector<const Material*> named;
				for (const auto m : listed)
					named.push_back(&materials[m]);
				list = ListOf(named);
			}
			const std::uint32_t buffer = engine.Buffer();
			const auto flips = engine.flips;
			// The lane may be a step ahead of the reader's capture.
			if (!below(4)) {
				++engine.flips;
				for (std::uint32_t w = below(6); w; --w)
					engine.Control(materials[below(static_cast<std::uint32_t>(materials.size()))], 0, float(below(3)));
			}
			reader.Step(engine, list, buffer, flips);
			if (below(3))
				++engine.flips;
		}
	}

	/** @brief Writers on other threads: the last values are read once they are done. */
	void Threads()
	{
		Engine engine;
		std::vector<Material> materials(256);
		std::vector<const Material*> all;
		for (auto& material : materials) {
			engine.records.Hold(&material, engine.Read(material));
			all.push_back(&material);
		}
		const auto list = ListOf(all);
		Reader reader;
		reader.Step(engine, list, 0, 1);
		std::atomic<int> left{ 4 };
		std::vector<std::thread> writers;
		for (std::size_t t = 0; t < 4; ++t)
			writers.emplace_back([&, t] {
				for (int n = 1; n <= 3000; ++n) {
					auto& material = materials[t * 64 + std::size_t(n) % 64];
					engine.records.Publish(&material, [&] {
						material.buffers.fill({ float(n), 0, 1, 1 });
						return TexcoordRecords::Record{ 1, material.buffers };
					});
				}
				--left;
			});
		Values out;
		while (left) {
			Values next;
			Require(reader.follower.Read(*list, list.get(), out.empty() ? reader.kept : out, next, engine.records, 0, 1) != reader.follower.kMissing, "a lost record");
			out = std::move(next);
		}
		for (auto& writer : writers)
			writer.join();
		if (!out.empty())
			reader.kept = out;
		reader.Step(engine, list, 0, 1);
	}
}

int main()
{
	FewWritten();
	Paused();
	for (std::uint32_t seed = 1; seed <= 20; ++seed)
		Random(seed);
	Threads();
	return 0;
}
