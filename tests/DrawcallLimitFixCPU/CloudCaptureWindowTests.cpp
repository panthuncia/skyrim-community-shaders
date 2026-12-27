// When the readers of the cloud occlusion may use it (CloudCaptureWindow.h).

#include "Features/CloudCaptureWindow.h"

#include <cstdio>
#include <cstdlib>

namespace
{
	constexpr std::uint32_t kFramesPerCube = 3;

	void Check(bool a_ok, const char* a_what)
	{
		if (a_ok)
			return;
		std::printf("FAILED: %s\n", a_what);
		std::exit(1);
	}

	/** @brief A frame that draws the reflection: the copy comes before the faces, as in CloudShadows::ReflectionsPrepass. */
	void DrawReflection(CloudCaptureWindow& a_window, std::uint32_t a_frame)
	{
		if (a_window.IsCurrent(a_frame))
			a_window.Copied();
		a_window.Record(a_frame);
	}
}

int main()
{
	CloudCaptureWindow window{ .framesPerCube = kFramesPerCube };
	Check(!window.IsCopyCurrent(0), "nothing was captured");

	std::uint32_t frame = 10;
	for (std::uint32_t i = 0; i < kFramesPerCube; ++i, ++frame) {
		DrawReflection(window, frame);
		Check(!window.IsCopyCurrent(frame), "the first cube is not complete");
	}
	for (std::uint32_t i = 0; i < 20; ++i, ++frame) {
		DrawReflection(window, frame);
		Check(window.IsCopyCurrent(frame), "a reflection drawn every frame keeps the occlusion current");
	}

	// The reflection is no longer drawn.
	const std::uint32_t last = frame - 1;
	Check(window.IsCopyCurrent(last + kFramesPerCube), "a gap of one cube is allowed");
	for (frame = last + kFramesPerCube + 1; frame < last + 500; ++frame)
		Check(!window.IsCopyCurrent(frame), "the occlusion is out of date without a reflection");

	// Drawn again for exactly one cube, so no frame copied it: the readers' cubemap still holds the old clouds.
	for (std::uint32_t i = 0; i < kFramesPerCube; ++i, ++frame)
		DrawReflection(window, frame);
	Check(window.IsCurrent(frame), "the faces are one whole cube");
	Check(!window.IsCopyCurrent(frame), "the readers' copy is still the old one");
	DrawReflection(window, frame);
	Check(window.IsCopyCurrent(frame), "the copy of the new cube is current");

	std::printf("CloudCaptureWindow: ok\n");
	return 0;
}
