#pragma once

#include <cmath>

/**
* @brief The heading and elevation of a Skyrim camera rotation (RE::NiMatrix3::entry), whose columns are the camera's forward, up and
* right axes. Radians: heading from north, positive to the right; elevation positive up.
*/
namespace Util::CameraAngles
{
	/**
	* @brief The heading, also when the camera looks straight up or down. Near the vertical a tenth of a degree of wobble turns the forward
	* axis's heading by tens of degrees, while the right axis stays horizontal. Away from it a camera roll turns the right axis's heading.
	* So the right axis's weight grows with the eighth power of the elevation's sine: forward decides below about 45 degrees, the right
	* axis beyond about 70.
	*/
	inline float Heading(const float (&a_rotation)[3][3])
	{
		const float sin2 = a_rotation[2][0] * a_rotation[2][0];
		const float sin4 = sin2 * sin2;
		const float rightWeight = 0.01f + 2.0f * sin4 * sin4;
		const float x = a_rotation[0][0] - rightWeight * a_rotation[1][2];
		const float y = a_rotation[1][0] + rightWeight * a_rotation[0][2];
		return std::atan2(x, y);
	}

	/** @brief The elevation. Exact near the vertical too, where an arcsine of the forward axis steps by hundredths of a degree. */
	inline float Elevation(const float (&a_rotation)[3][3])
	{
		return std::atan2(a_rotation[2][0], std::hypot(a_rotation[0][0], a_rotation[1][0]));
	}
}
