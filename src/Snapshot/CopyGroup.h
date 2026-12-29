#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

/**
 * @brief The copy group: where CS's workers run one game update's jobs on its game state.
 *
 * A group collects members from the game half's start (Open) to the update's game-side end (Seal). It starts at the render-safe barrier
 * (Scheduling::EngineJobs), or at once in an update without frame jobs. The members read the simulation publication and CS's mirrors, not the engine's
 * scene, so neither the engine's later writers (stages 5-9, started at the seal) nor the update's end wait for them.
 *
 * A group outside Main::Update (a loading screen's or a cell change's frame) starts at once and is sealed by the next update's Open.
 */
namespace Snapshot::CopyGroup
{
	struct Group;

	/** @brief A member's place in its group, which completes once every place is released. Any thread. */
	class Member
	{
	public:
		Member() = default;
		Member(Member&& a_other) noexcept = default;
		Member& operator=(Member&& a_other) noexcept;
		Member(const Member&) = delete;
		Member& operator=(const Member&) = delete;
		~Member() { Release(); }
		/** @brief The last member to end runs the group's completion here. */
		void Release();
		explicit operator bool() const { return group != nullptr; }
		/** @brief The snapshot its group was opened for (0 outside an update or after the release). */
		std::uint64_t Snapshot() const;

	private:
		friend Member Take(const std::shared_ptr<Group>&);
		std::shared_ptr<Group> group;
	};

	Member Take(const std::shared_ptr<Group>& a_group);

	/** @brief Runs at the group's start. It must only dispatch, never wait. */
	using StartFn = std::function<void(Member)>;

	/** @brief Main thread, at plugin load, with the snapshot's hooks. */
	void Install();

	/** @brief Main thread, or the serving thread's loading screen. */
	void Open();

	/**
	 * @brief Any thread. Joins the collecting group, or the next one when none collects (false). a_onStart runs on the thread that starts the group, or at
	 * once when it has started.
	 */
	bool Join(StartFn a_onStart);

	/** @brief Any thread. Runs a_job as a member: a Preparation job from the group's start. */
	void Submit(const char* a_name, std::function<void()> a_job);

	/** @brief Main thread, the update's game-side end, after a_renders renders on this thread (0 for a dropped update). The engine's stages 5-9 start. */
	void Seal(std::uint32_t a_renders);

	/** @brief Main thread, after the frame-job wait. The next update may open a group. */
	void EndUpdate();

	/**
	 * @brief Any thread. Sets event a_stage of the main thread's stage set (BSThreadStagesManager +8, set 1). The engine's SetJobTaskEvent would set the
	 * calling thread's own set.
	 */
	void SignalMainStage(std::uint32_t a_stage);

	bool Active();

	inline thread_local std::uint32_t t_memberDepth = 0;

	class MemberScope
	{
	public:
		MemberScope() { ++t_memberDepth; }
		~MemberScope() { --t_memberDepth; }
		MemberScope(const MemberScope&) = delete;
		MemberScope& operator=(const MemberScope&) = delete;
	};

	inline bool InMember() { return t_memberDepth != 0; }

	/** @brief Set on threads running DCLF's scene work, whose engine reads must come from members. */
	inline thread_local bool sceneWork = false;

	void NoteOutsideMember(const char* a_site);

	/** @brief a_site is a string literal, compared by address. */
	void NoteMemberRead(const char* a_site);

	/** @brief An access to engine memory: a defect on a scene work thread that runs no member, and counted by site inside a member. */
	inline void Touch(const char* a_site)
	{
		if (InMember())
			NoteMemberRead(a_site);
		else if (sceneWork)
			NoteOutsideMember(a_site);
	}

	std::string TakeStatsLine();
}
