#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace org
{
	class GloballyIndexedResource;
	struct IResourceVersions;
	class VersionedBuffer;
	class VersionedTexture;
}

namespace org::services
{
	class VariableSnapshot;
}

/**
* @brief The frame revision coordinator. A revision changes, in one frame, everything that CS stage recordings bind: new versions of
* declared textures and buffers, published contents, frame variables, staged builds and recorded fragments. It covers every epoch
* whose graph declares a changed slot. All of it is prepared off the render thread, and one Begin adopts it whole once it is ready.
* One revision is prepared at a time; newer inputs wait, and the latest wins. A revision that only changes variables is adopted
* in the Begin that starts it, unless one of them has an input producer.
*/
namespace RenderGraph::Frame::Revision
{
	/** @brief Also binds the settings' raise hook. */
	void Install();

	enum class InputState
	{
		Pending,
		Ready,
		Failed,
	};

	/** @brief Work outside the frame that must be done before a revision with a variable's change is adopted. */
	struct InputWait
	{
		std::string what;  // for the logs, as "the swap chain replacement (request 3)"
		// Render thread, at each Begin until it is not Pending. Failed is fatal.
		std::function<InputState(std::string& a_why)> poll;
		// Render thread, inside the revision's adoption point. May be empty.
		std::function<void()> adopt;
		// Nonzero for a change that reaches every graph (a shader reload, PipelineVersions.h). Every fragment source is then a member of
		// the revision, and a drawing source's fragment must be recorded on builds of this generation or newer.
		std::uint64_t pipelineGeneration = 0;
	};

	/** @brief Render thread. Starts the work a change of the variable needs. An answer without a poll means that it needs none. */
	using InputProducer = std::function<InputWait(const org::services::VariableSnapshot& a_values, std::uint64_t a_revision)>;

	/**
	* @brief Any thread, before the variable's first change. One producer per variable, for work outside the frame only; for a plain
	* callback use Vars::OnAdopted. A superseded revision's inputs are asked for again, so reuse work already started for a value.
	*/
	void RegisterInputProducer(std::string_view a_variable, InputProducer a_producer);

	/** @brief The render owner, first in Frame::Driver::OnBegin. Moves the revision in preparation on, and adopts it when ready. Never waits. */
	void AdoptLatest();

	/**
	* @brief Render owner, before Engine::PostSetup. a_observe runs once, before the declarations are evaluated at setup's build point,
	* for a port whose client key reads state the frames would observe (an import).
	*/
	void OnSetupBuildPoint(std::function<void()> a_observe);

	/**
	* @brief Render owner, at setup's build point (Engine::PostSetup). Waits for the declared programs and evaluates every declaration,
	* so that the setup build holds these clients and they run from the first frame.
	*/
	void EvaluateAtSetup(std::string_view a_point);

	/**
	* @brief Any thread, before the first frame. a_listener runs inside every revision's adoption point, after its versions are adopted and
	* before its builds attach, for holders of D3D11 handles over declared textures.
	*/
	void OnVersionsAdopted(std::function<void()> a_listener);

	/**
	* @brief Any thread. a_bytes become a_buffer's next version, uploaded from the revision lane. a_payload is what it was made for
	* (AdoptedPayload). The latest wins, and a cancelled upload is fatal.
	*/
	void PublishBuffer(const std::shared_ptr<org::VersionedBuffer>& a_buffer, std::uint32_t a_elements, std::vector<std::byte> a_bytes,
		std::shared_ptr<const void> a_payload);

	/**
	* @brief Any thread. a_image, kept alive with a_owner, becomes a_texture's next version. The latest wins. Format, mips and slices must
	* match, or it is fatal. The caller's passes write its contents after adoption.
	*/
	void PublishTexture(const std::shared_ptr<org::VersionedTexture>& a_texture, std::shared_ptr<org::GloballyIndexedResource> a_image,
		std::shared_ptr<const void> a_owner);

	/** @brief Any thread. The payload of a_buffer's adopted version, or null. */
	std::shared_ptr<const void> AdoptedPayload(const org::VersionedBuffer& a_buffer);

	/** @brief A fragment's frameVersions when it has no recordings, so any revision can run it. */
	inline constexpr std::uint64_t kAnyFrameVersions = UINT64_MAX;

	/**
	* @brief The versions a source's next recordings name: the pending ones while a revision with its epochs is in preparation, else the
	* adopted ones (versions is null). serial is that revision's, 0 before the first.
	*/
	struct FragmentVersions
	{
		std::uint64_t serial = 0;
		std::shared_ptr<const org::IResourceVersions> versions;
		// That revision's variables, null before the first adoption. Sizes the recordings derive, such as a viewport, must come from these.
		std::shared_ptr<const org::services::VariableSnapshot> variables;
	};

	/**
	* @brief Recordings of a source's epochs, made off the render thread. It is adopted with the revision it was recorded against, or
	* alone when that was the adopted versions. Otherwise it is dropped, and the source makes a new one.
	*/
	struct Fragment
	{
		std::shared_ptr<const void> value;                // the source owns it: a drop hands it back
		std::uint64_t serial = 0;                         // for the logs
		std::uint64_t frameVersions = kAnyFrameVersions;  // the FragmentVersions serial its recordings named
		// (epoch, build generation) of each recording. Each must be attached or staged at the adoption.
		std::vector<std::pair<std::uint32_t, std::uint64_t>> builds;
		std::uint64_t stamp = 0;  // the source's, read before the fragment was made (FragmentSource::current)
	};

	enum class FragmentDrop
	{
		Stale,          // recorded against other frame versions
		BuildReplaced,  // the build it was recorded on is gone or outdated
		Refused,        // ORG refused its staged builds
		Superseded,     // a newer fragment, or its revision was superseded
	};

	enum class FragmentTake : std::uint8_t
	{
		Newest,
		Given,  // the one the source hands over
		Skip,   // nothing; the source's steps wait for a later Begin
	};

	/**
	* @brief A client whose epochs are recorded off the render thread. Callbacks run on the render owner unless they say otherwise, and all
	* but adopt and drop may be empty.
	*/
	struct FragmentSource
	{
		std::string name;  // for the logs
		// RenderGraphRuntime::Segment values: lane-only build epochs.
		std::vector<std::uint32_t> segments;
		// Each segment's label and inputs label, in the same order, for GPU traces and the census ("CS DCLF: Z-prepass", "CS DCLF: Z-prepass inputs").
		std::vector<std::pair<std::string, std::string>> labels;
		// The frame took a fragment from the post, adopted or not.
		std::function<void(const std::shared_ptr<const void>& a_value)> taken;
		// Inside the adoption point, after its staged builds attached.
		std::function<void(const std::shared_ptr<const void>& a_value)> adopt;
		// Not adopted. The source releases it off the render thread and makes a new one. a_epochs: those refused, or those whose
		// replacing builds are still to come (BuildReplaced); new fragments are dropped until these are staged.
		std::function<void(const std::shared_ptr<const void>& a_value, FragmentDrop a_why, std::string_view a_text, std::span<const std::uint32_t> a_epochs)> drop;
		// Once per Begin. a_given is a fragment that TakePostedFragment took earlier, or empty. A loading screen's thread skips. Without
		// this callback: always Newest.
		std::function<FragmentTake(std::optional<Fragment>& a_given)> take;
		// Any thread: whether a fragment stamped a_stamp is still the source's to draw. One that is not goes to stale instead of being adopted.
		std::function<bool(std::uint64_t a_stamp)> current;
		std::function<void(Fragment&& a_fragment)> stale;
		// Whether the source draws and its epochs ran in the last frame. Only then does a revision wait for its fragment. Empty: always.
		std::function<bool()> drawing;
		// Inside the adoption point: revision a_revision was adopted without the source's fragment, since it was not drawing. Its adopted
		// fragment binds the old versions now, so it stops drawing until the next one.
		std::function<void(std::uint64_t a_revision)> left;
		// At each Begin, after the adoption point's revision work.
		std::function<void()> afterAdoption;
		// At a world frame's Begin, before the schedule is chosen. It may only stage builds.
		std::function<void(std::uint64_t a_frame)> frameStart;
		// For the frame that Begin describes (Description::sceneDraws).
		std::function<bool()> drawsWorld;
	};

	/** @brief Main thread, before the render graph initializes. There is one source, the scene renderer's; a second is fatal. */
	void RegisterFragmentSource(FragmentSource a_source);

	/** @brief Any thread, after registration. */
	std::vector<std::uint32_t> FragmentSegments();

	/** @brief Any thread, after registration. Null when the source has no such label. Valid for the session. */
	const char* FragmentSegmentLabel(std::uint32_t a_segment, bool a_inputs);

	/** @brief Render owner. FragmentSource::frameStart. */
	void FragmentFrameStart(std::uint64_t a_frame);

	/** @brief Render owner. FragmentSource::drawsWorld. */
	bool FragmentsDrawWorld();

	/** @brief Render thread. */
	FragmentVersions NextFragmentVersions();

	/** @brief Any thread. Replaces a fragment posted and not yet taken. A post and a take pass a stale one to FragmentSource::stale. */
	void PublishFragment(Fragment a_fragment);

	/** @brief Takes the newest posted fragment, for a source whose take callback hands it to a later Begin. One game-side taker. */
	std::optional<Fragment> TakePostedFragment();

	/** @brief Any thread. For the holder table's count. */
	bool FragmentPosted();

	/** @brief Any thread. Puts back a fragment that no Begin was handed. False when a newer one was posted meanwhile; it is then released. */
	bool ReturnPostedFragment(Fragment a_fragment);

	/** @brief Where adoption stands, for the test runner. */
	struct AdoptionMark
	{
		bool running = false;                // the coordinator is installed
		std::uint64_t revision = 0;          // the last adopted revision's serial, 0 before the first
		std::uint64_t adoptedVariables = 0;  // the change serial of its variables
		std::uint64_t takenVariables = 0;    // the change serial of the newest variables a Begin took
	};

	/** @brief Any thread. A write a Begin took is adopted once adoptedVariables reaches the takenVariables read after that Begin. */
	AdoptionMark Mark();

	/** @brief Logs the "[ORG] frame revision:" line for the window and resets it. */
	void LogStats();

	/** @brief A version an adoption replaced that something still holds. */
	struct HeldVersion
	{
		std::string name;
		std::uint64_t bytes = 0;       // an estimate, 0 when the format has no texel size
		std::uint64_t framesHeld = 0;  // frames since it was replaced
		long references = 0;           // the count tells one missed holder from several
	};

	/** @brief The replaced versions still held, updated about twice a second. They normally go within a few frames. Any thread. */
	std::vector<HeldVersion> HeldReplacedVersions();
}
