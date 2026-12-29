#include "Features/Upscaling/PresentationRevision.h"

#include "Features/Upscaling/NativePresenter.h"
#include "RenderGraph/Frame/Revision.h"
#include "RenderGraph/Frame/Variables.h"

#include "RenderGraph/Frame/VariablesLane.h"

#include <format>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace FrameGen::PresentationRevision
{
	namespace
	{
		namespace Vars = RenderGraph::Frame::Vars;
		namespace Revision = RenderGraph::Frame::Revision;

		/** @brief The variable's writers and the presenter requests made for it. */
		struct PresentationRequests
		{
			std::once_flag registered;
			// Writers change one field each, so a write is a read, a change and a write under this lock.
			std::mutex writeMutex;
			std::uint32_t requests = 0;
			std::string reasons;  // the requests' reasons since the presenter was last asked
			// Render thread. What the presenter was last asked for, as the variable has it, and the presenter's serial for it.
			PresentationConfig asked{};
			std::uint64_t askedSerial = 0;
		};

		PresentationRequests& Requests()
		{
			static PresentationRequests requests;
			return requests;
		}

		std::string TakeReasons()
		{
			auto& requests = Requests();
			const std::lock_guard lock(requests.writeMutex);
			auto reasons = std::exchange(requests.reasons, {});
			return reasons.empty() ? std::string("presentation change") : reasons;
		}

		/**
		 * @brief The revision's input for a change of PresentationConfig: the swap chain made for it, or a change the presenter makes
		 * inside the adoption point. Render thread.
		 */
		Revision::InputWait ProducePresentation(const org::services::VariableSnapshot& a_values, std::uint64_t a_revision)
		{
			const auto wanted = Vars::Lane::ValueIn(a_values, Vars::PresentationConfig());
			auto& requests = Requests();
			PresentationChange change;
			// A superseded revision's replacement serves the revision that replaces it. Serial 0 there is the swap chain made at startup.
			if (wanted == requests.asked) {
				change.serial = requests.askedSerial;
			} else {
				change = NativePresenter::Get().Prepare(wanted, requests.asked, TakeReasons().c_str());
			}
			Revision::InputWait wait;
			if (change.atAdoption) {
				// No work before the adoption, so the change lands after the old revision's presents and before the new one's. The variable's
				// listener ran before this step and set the colour space the frames compose for.
				wait.what = std::format("the presentation switch to {}", wanted);
				wait.adopt = [wanted, change] {
					auto& presenter = NativePresenter::Get();
					presenter.Adopt(wanted, change);
					auto& state = Requests();
					state.asked = wanted;
					state.askedSerial = presenter.RequestedSerial();
				};
				logger::info("[FrameGen] frame revision {} makes {} at its adoption", a_revision, wait.what);
				return wait;
			}
			requests.asked = wanted;
			requests.askedSerial = change.serial;
			wait.what = std::format("the swap chain for {} (presenter request {})", wanted, change.serial);
			wait.poll = [serial = change.serial](std::string&) {
				return NativePresenter::Get().AdoptedSerial() >= serial ? Revision::InputState::Ready : Revision::InputState::Pending;
			};
			// The frame presents into the swap chain made for the revision it runs.
			wait.adopt = [wanted, change] { NativePresenter::Get().Adopt(wanted, change); };
			logger::info("[FrameGen] frame revision {} waits for {}", a_revision, wait.what);
			return wait;
		}

		void EnsureRegistered()
		{
			auto& requests = Requests();
			std::call_once(requests.registered, [&] {
				Revision::RegisterInputProducer("PresentationConfig", &ProducePresentation);
				// The colour space the frames compose for from here.
				Vars::OnAdopted(Vars::PresentationConfig(),
					std::function<void(const PresentationConfig&, const PresentationConfig&)>([](const PresentationConfig&, const PresentationConfig& a_now) {
						// HDR Display writes HdrEnabled and this colour space together, so one revision carries both.
						NativePresenter::Get().SetFramesComposeHdr10(a_now.hdr);
					}));
			});
		}
	}

	std::uint32_t Request(const PresentationConfig& a_config, std::string_view a_reason)
	{
		EnsureRegistered();
		auto& requests = Requests();
		PresentationConfig next;
		{
			const std::lock_guard lock(requests.writeMutex);
			next = a_config;
			next.hdr = Vars::Written(Vars::PresentationConfig()).hdr;
			next.request = ++requests.requests;
			requests.reasons += std::format("{}{}", requests.reasons.empty() ? "" : ", ", a_reason);
			Vars::Set(Vars::PresentationConfig(), next, a_reason);
		}
		logger::info("[FrameGen] presentation request {} ({}): {}", next.request, a_reason, std::format("{}", next));
		return next.request;
	}

	void SetHdr(bool a_hdr, std::string_view a_writer)
	{
		EnsureRegistered();
		auto& requests = Requests();
		const std::lock_guard lock(requests.writeMutex);
		auto next = Vars::Written(Vars::PresentationConfig());
		if (next.hdr == a_hdr)
			return;
		next.hdr = a_hdr;
		Vars::Set(Vars::PresentationConfig(), next, a_writer);
	}

	bool Has(std::uint32_t a_request)
	{
		return Vars::Adopted(Vars::PresentationConfig()).request >= a_request;
	}

	bool Pending()
	{
		std::uint32_t written = 0;
		{
			auto& requests = Requests();
			const std::lock_guard lock(requests.writeMutex);
			written = requests.requests;
		}
		return !Has(written);
	}
}
