#pragma once

// The one frame whose passes' contents, submissions, picture and scene tables a capture holds together. Each layer takes its part as a
// Client. Sections/FrameContents.cpp drives it.

#include "Diagnostics/Capture/Section.h"

#include <OpenRenderGraph/Capture.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Diagnostics::Anchor
{
	/** @brief The deferred composite, whose inputs are taken. */
	inline constexpr std::string_view kComposite = "cs.deferred.composite";

	/** @brief The mesh check's target: per pixel the draw, the triangle and the depth. */
	inline constexpr const char* kObjectPicture = "cs.dclf.object-picture";

	/** @brief Any thread may read it: nothing changes it once the section is done. */
	struct Result
	{
		std::shared_ptr<const org::capture::FrameRecord> played;       // the frame before the capture disturbed anything (frame/)
		std::shared_ptr<const org::capture::FrameRecord> frame;        // the anchor frame's submissions (frame/b/)
		std::shared_ptr<const org::capture::ContentsRecord> contents;  // and what its passes wrote (frame/contents.*)
		std::string noFrame, noContents;                               // why there is none
		std::uint64_t anchorFrame = 0;                                 // its State::frameCount. 0: no frame was taken
		std::uint32_t presents = 0;                                    // until the last file was ready
		double milliseconds = 0.0;
	};

	/** @brief Render thread, except Choose and WantsInputs. */
	class Client
	{
	public:
		virtual ~Client() = default;
		virtual void Begin() {}
		/** @brief Every Present until it returns true and the frame is armed. a_late: the last question. */
		virtual bool Ready([[maybe_unused]] bool a_late) { return true; }
		/** @brief The next frame is the anchor. */
		virtual void Armed(Capture::Context&) {}
		/** @brief The Present that ended it. */
		virtual void Taken() {}
		virtual void Cancel() {}
		/** @brief The render graph's host thread: what to take of a write or a read, or nothing to leave it to the others. */
		virtual std::optional<org::capture::CopyChoice> Choose(const org::capture::WriteInfo&) const { return std::nullopt; }
		/** @brief The render graph's host thread: whether Choose is asked for this pass's reads. */
		virtual bool WantsInputs(std::string_view) const { return false; }
	};

	/** @brief Install only. The client lives as long as the process. */
	void Add(std::unique_ptr<Client> a_client);

	/** @brief The running capture's, or null. Render thread. */
	std::shared_ptr<const Result> Last();
}
