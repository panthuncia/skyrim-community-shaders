#pragma once

#include "Utils/CameraAngles.h"

#include <algorithm>
#include <cmath>
#include <numbers>

/**
* @brief Late look's angles, apart from the engine. Radians: yaw is the heading from north, positive to the right; elevation is positive up.
*
* The drawn camera is the look target's angles, plus the input read since, plus what the game added to the camera on top of the look: a
* camera shake, first person's animated camera node, third person's animation camera. The snapshot camera is what the game
* built it from (the base) plus the same addition, so turning it by target - base + input keeps the addition and removes the lag alone.
*/
namespace CameraLatency::LookMath
{
	struct Angles
	{
		float yaw = 0.0f, elevation = 0.0f;
	};

	/** @brief An angle within half a turn. */
	inline float Wrap(float a_angle)
	{
		return std::remainder(a_angle, 2.0f * std::numbers::pi_v<float>);
	}

	/** @brief The angles of a camera state's rotation (RE::NiQuaternion): its axes are right, forward and up. */
	inline Angles OfQuaternion(float a_w, float a_x, float a_y, float a_z)
	{
		// The rotation's columns in the order of a camera's: forward, up, right.
		const float columns[3][3]{
			{ 2.0f * (a_x * a_y - a_w * a_z), 2.0f * (a_x * a_z + a_w * a_y), 1.0f - 2.0f * (a_y * a_y + a_z * a_z) },
			{ 1.0f - 2.0f * (a_x * a_x + a_z * a_z), 2.0f * (a_y * a_z - a_w * a_x), 2.0f * (a_x * a_y + a_w * a_z) },
			{ 2.0f * (a_y * a_z + a_w * a_x), 1.0f - 2.0f * (a_x * a_x + a_y * a_y), 2.0f * (a_x * a_z - a_w * a_y) },
		};
		return { Util::CameraAngles::Heading(columns), Util::CameraAngles::Elevation(columns) };
	}

	/** @brief What the game added to a_camera on top of the look angles it built it from. */
	inline Angles Added(const Angles& a_camera, const Angles& a_base)
	{
		return { Wrap(a_camera.yaw - a_base.yaw), a_camera.elevation - a_base.elevation };
	}

	/** @brief A render's turn of the camera. */
	struct Turn
	{
		Angles lag;    // the look target's angles less the base
		Angles total;  // the lag and the input, held at the pitch limit
		bool atLimit = false;
	};

	/**
	* @brief The turn that takes the camera from a_base to a_target and on by a_input. a_placed is the elevation the presentation
	* blend already turned the camera by. Input doesn't raise or lower the look past a_maxElevation, nor further out than it stands. The
	* limit is on the look alone: a shake at the limit still shows.
	*/
	inline Turn TurnOf(const Angles& a_target, const Angles& a_base, const Angles& a_input, float a_placed, float a_maxElevation)
	{
		Turn turn;
		turn.lag = { Wrap(a_target.yaw - a_base.yaw), a_target.elevation - a_base.elevation };
		const float stands = a_target.elevation + a_placed;
		const float low = std::min(-a_maxElevation, stands), high = std::max(a_maxElevation, stands);
		const float input = std::clamp(stands + a_input.elevation, low, high) - stands;
		turn.atLimit = std::abs(input) < std::abs(a_input.elevation) - 1e-6f;
		turn.total = { turn.lag.yaw + a_input.yaw, turn.lag.elevation + input };
		return turn;
	}

	/**
	* @brief a_out: the world-space turn by a_elevation about the right axis (third column) of a_rotation, a camera's, then by a_yaw about
	* world up. Identity without a right axis.
	*/
	inline void TurnMatrix(const float (&a_rotation)[3][3], float a_yaw, float a_elevation, float (&a_out)[3][3])
	{
		float x = a_rotation[0][2], y = a_rotation[1][2], z = a_rotation[2][2];
		const float length = std::sqrt(x * x + y * y + z * z);
		if (length < 1e-6f) {
			for (int row = 0; row < 3; ++row)
				for (int column = 0; column < 3; ++column)
					a_out[row][column] = row == column ? 1.0f : 0.0f;
			return;
		}
		x /= length;
		y /= length;
		z /= length;
		// The elevation (Rodrigues).
		const float c = std::cos(a_elevation), s = std::sin(a_elevation), t = 1.0f - c;
		const float raise[3][3]{
			{ c + t * x * x, t * x * y - s * z, t * x * z + s * y },
			{ t * x * y + s * z, c + t * y * y, t * y * z - s * x },
			{ t * x * z - s * y, t * y * z + s * x, c + t * z * z },
		};
		const float cy = std::cos(a_yaw), sy = std::sin(a_yaw);
		for (int column = 0; column < 3; ++column) {
			a_out[0][column] = cy * raise[0][column] + sy * raise[1][column];
			a_out[1][column] = -sy * raise[0][column] + cy * raise[1][column];
			a_out[2][column] = raise[2][column];
		}
	}
}
