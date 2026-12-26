// The presentation blend's kernels against the scalar reference, bit for bit, on every instruction set the CPU has. The matrices a kernel
// leaves to the caller (a turn that may need the slerp, a hidden bound) are the only ones that may differ.

#include "SceneRenderer/Gpu/Blend/Reference.h"
#include "SceneRenderer/Gpu/Blend/Tracks.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace SceneRenderer::Blend;

namespace
{
#define CHECK(a_condition)                                                \
	do {                                                                  \
		if (!(a_condition)) {                                             \
			std::printf("%s:%d: %s\n", __FILE__, __LINE__, #a_condition); \
			std::exit(1);                                                 \
		}                                                                 \
	} while (false)

	// The kernels one value at a time: what every instruction set has to match. It leaves only hidden rows to redo.

	/** @brief Matrix a_lane of a_group: its 3x3 part and its translation. */
	void MatrixOf(const MatrixGroup& a_group, std::uint32_t a_lane, float (&a_out)[12])
	{
		for (int row = 0; row < 3; ++row) {
			for (int k = 0; k < 3; ++k)
				a_out[row * 4 + k] = a_group.rotation[row * 3 + k][a_lane];
			a_out[row * 4 + 3] = a_group.translation[row][a_lane];
		}
	}

	/** @brief Copies a_count floats and returns whether any bit changed. */
	bool Put(const float* a_from, float* a_to, std::size_t a_count)
	{
		const bool changed = std::memcmp(a_to, a_from, a_count * sizeof(float)) != 0;
		std::memcpy(a_to, a_from, a_count * sizeof(float));
		return changed;
	}

	void ScalarPrepare(const float* a_rows, std::uint32_t a_matrices, const float* a_pivots, const Camera* a_camera, MatrixGroup* a_out)
	{
		for (std::uint32_t at = 0; at < GroupsOf(a_matrices) * kGroup; ++at) {
			auto& group = a_out[at / kGroup];
			const std::uint32_t lane = at % kGroup, matrix = (std::min)(at, a_matrices - 1);
			float m[12];
			if (a_camera)
				ToCamera(*a_camera, a_rows + matrix * 12, m);
			else
				std::memcpy(m, a_rows + matrix * 12, sizeof(m));
			static constexpr float kNone[3]{};
			const float* pivot = a_pivots ? a_pivots + matrix * 3 : kNone;
			for (int row = 0; row < 3; ++row) {
				const float* r = m + row * 4;
				for (int k = 0; k < 3; ++k)
					group.rotation[row * 3 + k][lane] = r[k];
				group.image[row][lane] = a_pivots ? r[0] * pivot[0] + r[1] * pivot[1] + r[2] * pivot[2] + r[3] : r[3];
				group.length[row][lane] = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
				group.pivot[row][lane] = pivot[row];
				group.translation[row][lane] = r[3];
			}
		}
	}

	bool ScalarJumps(const MatrixGroup* a_a, const MatrixGroup* a_b, std::uint32_t a_matrices, float a_limit)
	{
		for (std::uint32_t at = 0; at < a_matrices; ++at) {
			float square = 0.0f;
			for (int k = 0; k < 3; ++k) {
				const float d = a_b[at / kGroup].translation[k][at % kGroup] - a_a[at / kGroup].translation[k][at % kGroup];
				square = k ? square + d * d : d * d;
			}
			if (square > a_limit * a_limit)
				return true;
		}
		return false;
	}

	bool ScalarBlock(const BlockBlend& a_blend)
	{
		std::fill_n(a_blend.redo, (a_blend.matrices + 63) / 64, std::uint64_t(0));
		bool changed = false;
		for (std::uint32_t at = 0; at < a_blend.matrices; ++at) {
			const auto& gb = a_blend.b[at / kGroup];
			const std::uint32_t lane = at % kGroup;
			float b[12], m[12];
			MatrixOf(gb, lane, b);
			if (a_blend.a) {
				float a[12];
				MatrixOf(a_blend.a[at / kGroup], lane, a);
				const float pivot[3]{ gb.pivot[0][lane], gb.pivot[1][lane], gb.pivot[2][lane] };
				LerpMatrix(a, b, a_blend.alpha, m, a_blend.pivots ? pivot : nullptr);
			} else
				std::memcpy(m, b, sizeof(m));
			if (a_blend.place) {
				float placed[12];
				FromCamera(*a_blend.place, m, placed);
				std::memcpy(m, placed, sizeof(m));
			}
			if (a_blend.turn)
				TurnMatrix(*a_blend.turn, m);
			float* current = a_blend.current + std::size_t(at) * 12;
			changed |= Put(current, a_blend.previous + std::size_t(at) * 12, 12);
			changed |= Put(m, current, 12);
		}
		return changed;
	}

	RowResult ScalarRows(const RowBatch& a_batch)
	{
		RowResult result;
		for (std::uint32_t i = 0; i < a_batch.count; ++i) {
			float value[kRowBlendWidth];
			BlendRow(a_batch.a[i], a_batch.b[i], a_batch.alpha[i], value);
			result.changed |= std::uint32_t(PutRow(value, a_batch.out[i])) << i;
			result.redo |= std::uint32_t(a_batch.a[i][kRowBound + 3] == kHiddenRadius || a_batch.b[i][kRowBound + 3] == kHiddenRadius) << i;
		}
		return result;
	}

	std::uint32_t ScalarTransforms(const TransformBlend& a_blend)
	{
		std::fill_n(a_blend.changed, (a_blend.entries + 63) / 64, std::uint64_t(0));
		std::uint32_t jumped = 0;
		for (std::uint32_t i = 0; i < a_blend.entries; ++i) {
			const float* a = a_blend.a + std::size_t(i) * 4;
			const float* b = a_blend.b + std::size_t(i) * 4;
			float step[4], value[4];
			bool jump = false;
			for (std::size_t c = 0; c < 4; ++c) {
				step[c] = b[c] - a[c];
				if (a_blend.wraps[std::size_t(i) * 4 + c])
					step[c] -= std::round(step[c]);
				jump = jump || std::abs(step[c]) > a_blend.jump;
			}
			for (std::size_t c = 0; c < 4; ++c)
				value[c] = jump ? b[c] : a[c] + step[c] * a_blend.alpha;
			jumped += jump;
			a_blend.changed[i / 64] |= std::uint64_t(Put(value, a_blend.values + std::size_t(i) * 4, 4)) << (i % 64);
		}
		return jumped;
	}

	const Kernels kScalar{ &ScalarPrepare, &ScalarJumps, &ScalarBlock, &ScalarRows, &ScalarTransforms };

	std::mt19937 rng(20261221);
	float Real(float a_from, float a_to) { return std::uniform_real_distribution<float>(a_from, a_to)(rng); }
	std::uint32_t Pick(std::uint32_t a_count) { return std::uniform_int_distribution<std::uint32_t>(0, a_count - 1)(rng); }

	/** @brief A rotation about a random axis by a_angle, times a scale, at a_at. */
	void Matrix(float a_angle, float a_scale, const float (&a_at)[3], const float (&a_axis)[3], float* a_out)
	{
		const float c = std::cos(a_angle), s = std::sin(a_angle), t = 1.0f - c;
		const float x = a_axis[0], y = a_axis[1], z = a_axis[2];
		const float r[9]{ t * x * x + c, t * x * y - s * z, t * x * z + s * y, t * x * y + s * z, t * y * y + c, t * y * z - s * x, t * x * z - s * y, t * y * z + s * x, t * z * z + c };
		for (int row = 0; row < 3; ++row) {
			for (int k = 0; k < 3; ++k)
				a_out[row * 4 + k] = r[row * 3 + k] * a_scale;
			a_out[row * 4 + 3] = a_at[row];
		}
	}

	/** @brief Two samples of one matrix: mostly small steps, some large turns, zero or mirrored scales and equal samples. */
	void Pair(float* a_a, float* a_b, float a_world = 80000.0f)
	{
		float axis[3]{ Real(-1, 1), Real(-1, 1), Real(-1, 1) };
		const float l = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]) + 1e-9f;
		for (auto& v : axis)
			v /= l;
		const float at[3]{ Real(-a_world, a_world), Real(-a_world, a_world), Real(-5000, 5000) };
		const float to[3]{ at[0] + Real(-30, 30), at[1] + Real(-30, 30), at[2] + Real(-30, 30) };
		const float angle = Real(-3, 3), scale = Pick(4) ? 1.0f : Real(0.2f, 3.0f);
		const std::uint32_t kind = Pick(24);
		Matrix(angle, scale, at, axis, a_a);
		Matrix(angle + (kind == 0 ? Real(1.0f, 3.14159f) : kind < 4 ? Real(0.9f, 1.7f) :
																	  Real(-0.4f, 0.4f)),
			kind == 4 ? scale * 1e-4f : scale, to, axis, a_b);
		if (kind == 5)
			std::memcpy(a_b, a_a, 12 * sizeof(float));
		if (kind == 6)  // hidden: scaled to nothing
			for (int k : { 0, 1, 2, 4, 5, 6, 8, 9, 10 })
				a_b[k] = 0.0f;
		if (kind == 7)
			for (int k : { 0, 1, 2 })  // mirrored
				a_a[k] = -a_a[k], a_b[k] = -a_b[k];
		if (kind == 8)
			for (int k : { 0, 1, 2 })  // one row of zeros
				a_a[k] = 0.0f;
		if (kind == 9)
			for (int k = 0; k < 12; ++k)  // zeros of either sign
				a_b[k] = Pick(2) ? 0.0f : -0.0f;
	}

	std::vector<float> Matrices(std::uint32_t a_count, std::vector<float>& a_second)
	{
		std::vector<float> first(std::size_t(a_count) * 12);
		a_second.resize(first.size());
		for (std::uint32_t m = 0; m < a_count; ++m)
			Pair(first.data() + m * 12, a_second.data() + m * 12);
		return first;
	}

	Camera RandomCamera()
	{
		float m[12];
		const float at[3]{ Real(-80000, 80000), Real(-80000, 80000), Real(-3000, 3000) };
		float axis[3]{ 0.6f, 0.0f, 0.8f };
		Matrix(Real(-3, 3), 1.0f, at, axis, m);
		Camera camera;
		for (int row = 0; row < 3; ++row) {
			for (int k = 0; k < 3; ++k)
				camera.r[row * 3 + k] = m[row * 4 + k];
			camera.e[row] = m[row * 4 + 3];
		}
		return camera;
	}

	struct Groups
	{
		std::vector<MatrixGroup> groups;
		Groups(const Kernels& a_kernels, const std::vector<float>& a_rows, std::uint32_t a_count, const float* a_pivots, const Camera* a_camera) :
			groups(GroupsOf(a_count))
		{
			std::memset(groups.data(), 0x5A, groups.size() * sizeof(MatrixGroup));
			a_kernels.prepare(a_rows.data(), a_count, a_pivots, a_camera, groups.data());
		}
	};

	float Alpha()
	{
		const std::uint32_t kind = Pick(8);
		return kind == 0 ? 0.0f : kind == 1 ? 1.0f :
		                                      Real(0.0f, 1.0f);
	}

	std::uint64_t matricesChecked = 0, matricesRedone = 0, slerps = 0;

	/** @brief One block with every option at random. The values past its end must stay untouched. */
	void CheckBlock(const Kernels& a_kernels, std::uint32_t a_count)
	{
		std::vector<float> b;
		const auto a = Matrices(a_count, b);
		std::vector<float> pivots(std::size_t(a_count) * 3);
		for (auto& p : pivots)
			p = Real(-120, 120);
		const Camera sampleA = RandomCamera(), sampleB = RandomCamera(), place = RandomCamera();
		const Heading turn = HeadingOf(Real(-3, 3), Real(-80000, 80000), Real(-80000, 80000));
		const bool hasPivots = Pick(2), placed = Pick(3) == 0, turned = Pick(3) == 0, newest = Pick(6) == 0;
		const float* p = hasPivots ? pivots.data() : nullptr;
		const Groups refA(kScalar, a, a_count, p, placed ? &sampleA : nullptr), refB(kScalar, b, a_count, p, placed ? &sampleB : nullptr);
		const Groups gotA(a_kernels, a, a_count, p, placed ? &sampleA : nullptr), gotB(a_kernels, b, a_count, p, placed ? &sampleB : nullptr);
		CHECK(std::memcmp(refA.groups.data(), gotA.groups.data(), refA.groups.size() * sizeof(MatrixGroup)) == 0);
		CHECK(std::memcmp(refB.groups.data(), gotB.groups.data(), refB.groups.size() * sizeof(MatrixGroup)) == 0);

		constexpr std::size_t kGuard = 48;
		std::vector<float> current(std::size_t(a_count) * 12 + kGuard, 7.0f), previous(current.size(), 9.0f);
		// Sometimes the block already holds the values, so that the kernel has to say nothing changed.
		BlockBlend blend;
		blend.a = newest ? nullptr : refA.groups.data();
		blend.b = refB.groups.data();
		blend.alpha = Alpha();
		blend.matrices = a_count;
		blend.pivots = hasPivots;
		blend.place = placed ? &place : nullptr;
		blend.turn = turned ? &turn : nullptr;
		std::vector<std::uint64_t> redo((a_count + 63) / 64 + 1, 0), none(redo.size(), 0);
		blend.current = current.data();
		blend.previous = previous.data();
		blend.redo = none.data();
		const std::uint32_t runs = 1 + Pick(3);
		auto got = current, gotPrevious = previous;
		for (std::uint32_t run = 0; run < runs; ++run) {
			const bool changed = kScalar.block(blend);
			auto mine = blend;
			mine.current = got.data();
			mine.previous = gotPrevious.data();
			mine.redo = redo.data();
			redo.back() = 0xABCD;
			const bool gotChanged = a_kernels.block(mine);
			CHECK(redo.back() == 0xABCD);
			bool any = false;
			for (std::uint32_t m = 0; m < a_count; ++m) {
				const bool again = redo[m / 64] >> (m % 64) & 1;
				any |= again;
				++matricesChecked;
				matricesRedone += again;
				if (again)
					std::memcpy(got.data() + m * 12, current.data() + m * 12, 12 * sizeof(float));
			}
			CHECK(!newest || !any);
			CHECK(std::memcmp(got.data(), current.data(), current.size() * sizeof(float)) == 0);
			CHECK(std::memcmp(gotPrevious.data(), previous.data(), previous.size() * sizeof(float)) == 0);
			CHECK(any || gotChanged == changed);
			CHECK(run < 2 || !changed);
		}
	}

	void CheckJumps(const Kernels& a_kernels, std::uint32_t a_count)
	{
		std::vector<float> b;
		const auto a = Matrices(a_count, b);
		for (int round = 0; round < 3; ++round) {
			if (round)  // about the limit, in any lane
				b[std::size_t(Pick(a_count)) * 12 + 3 + 4 * Pick(3)] += Real(1000.0f, 1050.0f) * (Pick(2) ? 1.0f : -1.0f);
			const Groups ga(kScalar, a, a_count, nullptr, nullptr), gb(kScalar, b, a_count, nullptr, nullptr);
			bool jump = false;
			for (std::uint32_t m = 0; m < a_count; ++m)
				jump |= Discontinuous(a.data() + m * 12, b.data() + m * 12);
			CHECK(kScalar.jumps(ga.groups.data(), gb.groups.data(), a_count, kJump) == jump);
			CHECK(a_kernels.jumps(ga.groups.data(), gb.groups.data(), a_count, kJump) == jump);
		}
	}

	constexpr std::uint32_t kRowFloats = 40;  // BindlessPlacement

	void CheckRows(const Kernels& a_kernels, std::uint32_t a_count)
	{
		std::vector<float> a(kGroup * kRowFloats), b(a.size()), ref(a.size()), got;
		for (auto* rows : { &a, &b, &ref })
			for (auto& v : *rows)
				v = Real(-5000, 5000);
		RowBatch batch;
		batch.count = a_count;
		for (std::uint32_t i = 0; i < a_count; ++i) {
			float* ra = a.data() + i * kRowFloats;
			float* rb = b.data() + i * kRowFloats;
			Pair(ra, rb);
			ra[27] = Real(0, 100), rb[27] = Pick(2) ? ra[27] : Real(0, 100);
			ra[31] = Real(0, 100), rb[31] = Real(0, 100);
			if (Pick(12) == 0)
				ra[27] = kHiddenRadius;
			if (Pick(12) == 0)
				rb[27] = kHiddenRadius;
			batch.a[i] = ra;
			batch.b[i] = rb;
			batch.alpha[i] = Alpha();
		}
		got = ref;
		for (std::uint32_t run = 0; run < 3; ++run) {
			auto mine = batch;
			for (std::uint32_t i = 0; i < a_count; ++i) {
				batch.out[i] = ref.data() + i * kRowFloats;
				mine.out[i] = got.data() + i * kRowFloats;
			}
			const auto expected = kScalar.rows(batch);
			const auto result = a_kernels.rows(mine);
			CHECK((expected.redo & ~result.redo) == 0);
			CHECK((result.redo >> a_count) == 0 || a_count == 32);
			for (std::uint32_t i = 0; i < a_count; ++i) {
				if (result.redo >> i & 1)
					for (std::uint32_t f = 0; f < kRowFloats; ++f)
						if (f < kRowPreviousWorld || f >= kRowBound)
							got[i * kRowFloats + f] = ref[i * kRowFloats + f];
				if (!(result.redo >> i & 1))
					CHECK((result.changed >> i & 1) == (expected.changed >> i & 1));
			}
			CHECK(std::memcmp(got.data(), ref.data(), ref.size() * sizeof(float)) == 0);
		}
	}

	void CheckTransforms(const Kernels& a_kernels, std::uint32_t a_entries)
	{
		const std::size_t floats = std::size_t(a_entries) * 4;
		std::vector<float> a(floats), b(floats), ref(floats + 16, 3.0f), got;
		std::vector<std::uint32_t> wraps(floats);
		for (std::uint32_t i = 0; i < a_entries; ++i) {
			const bool texcoord = Pick(3) != 0;
			const std::uint32_t kind = Pick(8);
			for (std::size_t c = 0; c < 4; ++c) {
				const std::size_t f = std::size_t(i) * 4 + c;
				a[f] = Real(-4, 4);
				b[f] = a[f] + (kind == 0 ? Real(-3, 3) : kind == 1 ? float(int(Pick(7)) - 3) + Real(-0.3f, 0.3f) :
													 kind == 2     ? 0.0f :
													 kind == 3     ? 0.25f * float(int(Pick(9)) - 4) :
																	 Real(-0.2f, 0.2f));
				if (kind == 4 && c == 1)
					a[f] = 0.0f, b[f] = -0.0f;
				if (kind == 5 && c == 0)
					a[f] = 0.0f, b[f] = Pick(2) ? 0.5f : -0.5f;
				if (kind == 6 && c == 0)
					a[f] = 0.0f, b[f] = Real(-3e9f, 3e9f);
				wraps[f] = texcoord && c < 2 ? ~0u : 0u;
			}
		}
		got = ref;
		std::vector<std::uint64_t> changed((a_entries + 63) / 64 + 1, 0), gotChanged(changed);
		for (int run = 0; run < 2; ++run) {
			TransformBlend blend{ a.data(), b.data(), wraps.data(), Alpha(), 0.25f, a_entries, ref.data(), changed.data() };
			const auto jumped = kScalar.transforms(blend);
			blend.values = got.data();
			blend.changed = gotChanged.data();
			CHECK(a_kernels.transforms(blend) == jumped);
			CHECK(std::memcmp(ref.data(), got.data(), ref.size() * sizeof(float)) == 0);
			CHECK(changed == gotChanged);
		}
	}

	// A sample that comes again at its own time takes the newest one's place, and breaks from the one before it if it is far from that.
	void CheckReplacedSamples()
	{
		struct Sample
		{
			float at = 0.0f;
			void Take() {}
			void Drop() {}
		};
		using Track = SceneRenderer::Blend::Track<Sample>;
		const auto jumps = [](const Sample& a_last, const Sample& a_next) { return std::abs(a_next.at - a_last.at) > 10.0f; };
		Track track;
		CHECK(track.Push({ 0.0f }, 1.0, 1.0, nullptr, jumps) == Track::Pushed::Added);
		CHECK(track.Push({ 1.0f }, 2.0, 1.0, nullptr, jumps) == Track::Pushed::Added);
		CHECK(track.Push({ 2.0f }, 2.0, 1.0, nullptr, jumps) == Track::Pushed::Replaced);
		CHECK(track.count == 2 && track.Newest().at == 2.0f && track.At(1.5, true, false).pair);
		CHECK(track.Push({ 100.0f }, 2.0, 1.0, nullptr, jumps) == Track::Pushed::Broke);
		CHECK(track.count == 1 && track.Newest().at == 100.0f && !track.At(1.5, true, false).pair);

		struct Traits : Snapshot::LerpTraits<float>
		{
			static bool Discontinuous(float a_a, float a_b) { return std::abs(a_b - a_a) > 10.0f; }
		};
		Snapshot::Presented<float, Traits> presented;
		presented.Push(1.0, 0.0f);
		presented.Push(2.0, 1.0f);
		presented.Push(2.0, 100.0f);
		float drawn = 0.0f;
		CHECK(presented.Evaluate(1.5, true, drawn) && drawn == 100.0f);
	}

	/** @brief How many of the reference's large turns there are, so that the test is known to reach the slerp. */
	void CountSlerps()
	{
		std::vector<float> b;
		const auto a = Matrices(4096, b);
		for (std::uint32_t m = 0; m < 4096; ++m) {
			float out[12], plain[12];
			LerpMatrix(a.data() + m * 12, b.data() + m * 12, 0.5f, out);
			for (int k = 0; k < 12; ++k)
				plain[k] = a[m * 12 + k] + (b[m * 12 + k] - a[m * 12 + k]) * 0.5f;
			const float l = std::sqrt(plain[0] * plain[0] + plain[1] * plain[1] + plain[2] * plain[2]);
			const float lo = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
			slerps += l > 1e-3f && lo > 1e-3f && std::abs(out[0] / lo - plain[0] / l) > 1e-3f;
		}
	}

	/** @brief Nanoseconds a matrix, over blocks of 40 matrices as a skin has, in a working set that a frame's blocks take. */
	void Time(const Kernels& a_kernels, const char* a_name)
	{
		constexpr std::uint32_t kMatrices = 40, kBlocks = 128;
		std::vector<float> b;
		const auto a = Matrices(kMatrices * kBlocks, b);
		std::vector<float> pivots(kMatrices * 3, 12.0f), current(a.size()), previous(a.size());
		const auto stride = GroupsOf(kMatrices);
		std::vector<MatrixGroup> ga(stride * kBlocks), gb(ga.size());
		std::uint64_t redo[1];
		const auto best = [&](auto&& a_call) {
			double least = 1e30;
			for (int round = 0; round < 400; ++round) {
				const auto begin = std::chrono::steady_clock::now();
				a_call();
				least = std::min(least, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - begin).count());
			}
			return least;
		};
		const double prepare = best([&] {
			for (std::uint32_t k = 0; k < kBlocks; ++k)
				a_kernels.prepare(a.data() + k * kMatrices * 12, kMatrices, pivots.data(), nullptr, ga.data() + k * stride);
		});
		for (std::uint32_t k = 0; k < kBlocks; ++k)
			a_kernels.prepare(b.data() + k * kMatrices * 12, kMatrices, pivots.data(), nullptr, gb.data() + k * stride);
		float alpha = 0.0f;
		const double block = best([&] {
			alpha = alpha > 0.9f ? 0.1f : alpha + 0.01f;
			for (std::uint32_t k = 0; k < kBlocks; ++k)
				a_kernels.block({ ga.data() + k * stride, gb.data() + k * stride, alpha, kMatrices, true, nullptr, nullptr, current.data() + k * kMatrices * 12,
					previous.data() + k * kMatrices * 12, redo });
		});
		constexpr std::uint32_t kRows = 1024;
		std::vector<float> ra(kRows * kRowFloats, 1.0f), rb(ra), out(ra);
		for (std::uint32_t i = 0; i < kRows; ++i)
			Pair(ra.data() + i * kRowFloats, rb.data() + i * kRowFloats);
		const double rows = best([&] {
			for (std::uint32_t at = 0; at < kRows; at += kGroup) {
				RowBatch batch;
				batch.count = kGroup;
				for (std::uint32_t i = 0; i < kGroup; ++i) {
					batch.a[i] = ra.data() + (at + i) * kRowFloats;
					batch.b[i] = rb.data() + (at + i) * kRowFloats;
					batch.out[i] = out.data() + (at + i) * kRowFloats;
					batch.alpha[i] = alpha;
				}
				a_kernels.rows(batch);
			}
		});
		constexpr std::uint32_t kEntries = 2048;
		std::vector<float> ta(kEntries * 4, 0.1f), tb(kEntries * 4, 0.2f), tv(kEntries * 4);
		std::vector<std::uint32_t> wraps(kEntries * 4, ~0u);
		std::vector<std::uint64_t> changed(kEntries / 64);
		const double transforms = best([&] {
			alpha = alpha > 0.9f ? 0.1f : alpha + 0.01f;
			a_kernels.transforms({ ta.data(), tb.data(), wraps.data(), alpha, 0.25f, kEntries, tv.data(), changed.data() });
		});
		// Baseline SSE code right after a kernel: the cost of a missing vzeroupper would show here.
		volatile float sink = 0.0f;
		const double after = best([&] {
			a_kernels.jumps(ga.data(), gb.data(), 16, kJump);
			float sum = 0.0f;
			for (int k = 0; k < 4096; ++k)
				sum = sum * 0.5f + a[std::size_t(k)];
			sink = sum;
		});
		std::printf("%-8s ns each: prepare a matrix %.2f, blend a matrix %.2f, blend a row %.2f, blend a transform %.2f; 4096 SSE steps after a kernel %.0f\n", a_name,
			prepare / (kMatrices * kBlocks), block / (kMatrices * kBlocks), rows / kRows, transforms / kEntries, after);
	}
}

int main(int a_count, char** a_args)
{
	const auto supported = org::cpu::Supported();
	std::vector<Level> levels;
	for (const Level level : { Level::Sse, Level::Avx, Level::Avx512 })
		if (level <= supported)
			levels.push_back(level);
		else
			std::printf("%s: NOT TESTED, this CPU has no more than %s\n", org::cpu::NameOf(level), org::cpu::NameOf(supported));
	CheckReplacedSamples();
	CountSlerps();
	CHECK(slerps > 50);
	for (const Level level : levels) {
		const auto& kernels = Of(level);
		matricesChecked = matricesRedone = 0;
		for (std::uint32_t count = 1; count <= 140; ++count)
			for (int round = 0; round < 24; ++round)
				CheckBlock(kernels, count);
		for (std::uint32_t count = 1; count <= 70; ++count)
			for (int round = 0; round < 10; ++round)
				CheckJumps(kernels, count);
		for (std::uint32_t count = 1; count <= kGroup; ++count)
			for (int round = 0; round < 400; ++round)
				CheckRows(kernels, count);
		for (std::uint32_t count = 0; count <= 200; ++count)
			for (int round = 0; round < 10; ++round)
				CheckTransforms(kernels, count);
		std::printf("%s: exact, %llu matrices, %.2f%% left to the slerp\n", org::cpu::NameOf(level), static_cast<unsigned long long>(matricesChecked),
			100.0 * static_cast<double>(matricesRedone) / static_cast<double>(matricesChecked));
	}
	if (a_count > 1 && std::string(a_args[1]) == "time") {
		Time(kScalar, "scalar");
		for (const Level level : levels)
			Time(Of(level), org::cpu::NameOf(level));
	}
	std::puts("ok");
}
