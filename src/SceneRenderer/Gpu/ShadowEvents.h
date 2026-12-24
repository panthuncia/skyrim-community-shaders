#pragma once

// Which local shadow lights' maps may differ from the ones drawn before, told by what changed instead of by the lights' casters.
// Off unless CS_DCLF_SHADOW_EVENTS is set. It counts how often a map could be kept and logs why not. Every map is still drawn.
//
// - The snapshot builder names the objects whose shadow draws changed (Render/Snapshot/ShadowCasters.h).
// - The game half gives the lights' volumes, right after it chose the lights.
// - The frame values' sampling job tests the objects it sampled against those volumes, by their old and their new bound. A volume
//   that is new or changed marks its light, so an object tested against the volume before it is not missed.
// - The upload job's fade stage does the same with the roots whose fade changed, or could change before the next render.
// - The render thread compares a few numbers per light. It visits no objects.
//
// A light's last change is named by the sampling job that saw it, not counted: the sampling can be ahead of the ticket a render draws,
// and a count taken then would say that the map holds a change it does not. Both jobs run in turn on the frame values' chain, so
// the state between them has one owner at a time.

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace SceneRenderer
{
	struct BindlessPlacement;
	struct FadeRootBound;
}

namespace SceneRenderer::ShadowEvents
{
	/** @brief CS_DCLF_SHADOW_EVENTS is 1 or 2. */
	bool On();
	/** @brief It is 2: the CPU pipeline's shadow site also compares the culled casters with the events (Direct/ShadowEventCheck.h). */
	bool Checked();

	/** @brief Why a map is drawn. A light's first reason in this order is the one counted. */
	enum class Reason : std::uint8_t
	{
		// The render thread's.
		NotReady,  // the sampling job or the fade stage it needs was not done
		New,       // no map of the light was drawn, or its last epoch was not submitted
		Load,      // a load or a teleport
		Slice,     // another slice, or another light drew there since
		Camera,
		Radius,
		Gates,  // a portal-strict light, and doors or occluders changed
		// The events'.
		Light,     // its volume
		Player,    // the player's body turns with the camera at every render
		Skin,      // a caster's bones
		Moved,     // a caster's place
		Turned,    // a caster under a billboard
		Wind,      // a caster that a shader moves
		Face,      // a caster with a stream of positions
		Fade,      // a root that fades, or could before the next render
		Set,       // a caster attached, detached, shown, hidden or drawn another way
		Material,  // an alpha-tested caster's texture or texcoords
		Kept,
		kCount
	};
	const char* NameOf(Reason a_reason);

	// ---- Snapshot builder ----

	enum CasterFlags : std::uint8_t
	{
		kCasts = 1u << 0,  // into a spot or point light's map
		kLodSkin = 1u << 1,
		kWind = 1u << 2,
		kFace = 1u << 3,
	};
	/** @brief The scene's local shadow casters. Immutable. */
	struct CasterTable
	{
		std::vector<std::uint8_t> objects;    // CasterFlags by object slot
		std::vector<std::uint8_t> roots;      // by fade root slot, all its members' flags
		std::vector<std::uint32_t> standing;  // casters with kWind or kFace
	};
	/** @brief What a caster set changed from the one before. */
	struct CasterNews
	{
		std::uint64_t serial = 0;  // the set's
		std::shared_ptr<const CasterTable> table;
		std::vector<std::pair<std::uint32_t, Reason>> changed;  // object slots
		bool all = false;
	};
	/** @brief Before the snapshot that carries the set is posted. */
	void PostCasters(std::unique_ptr<CasterNews> a_news);

	// ---- Game half ----

	/** @brief Where a light's casters are: a sphere, and for a spot light the planes that keep them (n.p - d > -r). */
	struct Volume
	{
		const void* light = nullptr;  // a key
		std::array<float, 4> sphere{};
		std::array<std::array<float, 4>, 6> planes{};
		std::uint32_t planeMask = 0;

		bool operator==(const Volume&) const = default;
	};
	/** @brief The lights the game half chose. A point light's sphere has its real radius: the held one is taken here. */
	void PostVolumes(std::vector<Volume> a_volumes);

	// ---- The frame values' jobs, in their chain's turn ----

	/** @brief An object the sampling job sampled. */
	struct Sampled
	{
		std::uint32_t slot = 0;
		std::uint8_t clocks = 0;  // bit c: its rows blend on presentation clock c
		bool posed = false;       // its bones changed
		bool player = false;
	};
	/** @brief Sampling job, once its rows are written. a_turned: the slots under billboards. a_start: when its work for the events began. */
	void OnSampled(std::uint64_t a_sample, const std::array<double, 2>& a_times, std::span<const BindlessPlacement> a_rows, std::span<const Sampled> a_sampled,
		std::span<const std::uint32_t> a_turned, std::chrono::steady_clock::time_point a_start);
	/** @brief How far a camera or a root may go between two renders for a fade or a level to be told in time. */
	inline constexpr float kFadeReach = 64.0f;
	/** @brief The members' flags by root slot, for the fade stage. */
	std::span<const std::uint8_t> CasterRoots();
	/**
	 * @brief Upload job, once the fade stage stepped the roots.
	 * @param a_words The verdict word the culls read, by root. 0: not listed.
	 * @param a_open By root: its fade or level could change before the next render's stage.
	 */
	void OnRoots(std::uint64_t a_upload, std::span<const std::uint32_t> a_words, std::span<const std::uint8_t> a_open, std::span<const FadeRootBound> a_bounds);

	// ---- Render thread ----

	/** @brief What the render draws: its ticket's sampling job, its upload job, and its installed caster set (0: none). */
	void BeginRender(std::uint64_t a_sample, std::uint64_t a_upload, std::uint64_t a_set);

	/** @brief A light this render draws, as far as its map depends on it. */
	struct LightNow
	{
		const void* light = nullptr;
		std::uint32_t target = 0, slice = 0;
		std::uint64_t camera = 0;   // hash of its views' place, direction and ports
		std::uint64_t range = 0;    // hash of what follows its radius
		std::uint64_t gates = 0;    // 0 without portal-strict casters
		std::array<float, 3> at{};  // for the log
		float radius = 0.0f;
		bool point = false;
	};
	/**
	 * @brief Decides for each light whether its map could be kept, and counts it.
	 * @param a_drawnLast The lights whose views the last render's epoch drew.
	 * @param a_jumped A load or a teleport came.
	 */
	void Judge(std::span<const LightNow> a_lights, std::span<const void* const> a_drawnLast, bool a_jumped);

	/** @brief Whether a light's map could be kept this render: with its own radius, and with the held one. */
	struct Verdict
	{
		Reason real = Reason::New, held = Reason::New;
	};
	/** @brief Judge's answer for a light of this render, null for any other. */
	const Verdict* VerdictOf(const void* a_light);
}
