#pragma once

/**
 * @brief The frame-rate caps that run on the thread calling Renderer::End, folded into CS's limiter.
 *
 * Renderer::End busy-waits to 1/61 s while bLockFramerate:Display is on, and SSE Display Tweaks replaces its Present call with
 * one that busy-waits to its FramerateLimit first. Both wait after the frame is recorded, on top of Reflex's sleep before it.
 * - bLockFramerate: CS turns it off and holds its rate, through Reflex where that is supported, else at the Present hook's entry,
 *   where the engine's wait ended (WaitAtPresent). The engine measures from the moment the last Present returned, so CS's work
 *   inside the Present hook would add to every frame. CS measures from one Present call to the next.
 * - Display Tweaks: its wait stays the limiter while the render thread runs.
 * The render thread measures the waits inside End, WaitAtPresent's included, and moves them to before the next frame, with or
 * without Reflex (EndWaitMover).
 */
namespace ExternalLimits
{
	/**
	* @brief The rendered frame rate the engine's lock or SSE Display Tweaks would hold, 0 for none. The first call reads Display
	* Tweaks' INI files (its own, then its _custom override) and turns bLockFramerate off: Reflex holds its limit where it is
	* supported, WaitAtPresent elsewhere.
	*/
	double RenderedFrameRateLimit();

	/**
	* @brief The engine lock's wait, while CS holds it in place of bLockFramerate (Reflex cannot pace): returns once 1/61 s has
	* passed since the previous call returned, so the interval covers the whole frame, CS's present work included. A frame already
	* late returns at once and starts the interval again rather than catching up. Returns the time waited. The presenting thread, at
	* the Present hook's entry.
	*/
	std::chrono::steady_clock::duration WaitAtPresent();

	/** @brief The tighter of two rendered frame-rate limits, where 0 means none. */
	double Tighter(double a_limit, double a_other);
}
