#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "Features/DrawcallLimitFix/Features/Fades/FadeUpdate.h"
#include "Features/DrawcallLimitFix/SceneRendererNames.h"
#include "SceneRenderer/Scene/Model/Records.h"

namespace DCLF
{
	/** @brief The fade update's engine side: its frame values, and a node's row and state. The update itself is FadeUpdate.h's. */
	namespace FadeState
	{
		/**
		 * @brief Render side. The fade update's inputs for this render: the engine's values from the frame ticket
		 * (TicketPart::Fades) with the main camera's eye. The step scales with the game updates the adopted snapshot stands for.
		 */
		FadeFrame SampleFrame();

		/**
		 * @brief Game half (DCLF's frame start, the ticket's parts): the fade update's engine inputs, the main camera's position, LOD
		 * factor and frustum, and the tree height test. Measured from the main camera, so they do not depend on the engine's list
		 * processes running.
		 */
		std::shared_ptr<const void> TakeTicketPart();
		/** @brief Render side. Main camera position and LOD factor (NiCamera +0x184) from the ticket. Zero when no camera was seen. */
		std::array<float, 4> FadeEye();
		/** @brief Render side. Tree height test base and limit from the ticket. The limit is +infinity when off. */
		std::array<float, 2> TreeHeightTest();
		/** @brief Render thread, at the depth commit. */
		void LatchGlobals(float (&a_eye)[4], float (&a_treeHeight)[2]);

		/** @brief Game half, while no cull runs: the engine's fade inputs now, with the main camera's eye and LOD factor. */
		FadeFrame FrameNow();

		/**
		 * @brief Any thread of the game half. The LOD metric the engine's cull would leave on a_node (+0x144), from the main camera at the
		 * last frame start. The one on it now before the first.
		 */
		float MetricNow(const RE::NiAVObject& a_node);

		FadeNodeState ReadNode(const RE::NiAVObject& a_node);
		/**
		 * @brief The plan, chosen by the node's class. The class's vtable can't tell: a plugin may have put its own OnVisible in the slot,
		 * and the root would then draw at whatever fade it was listed with.
		 */
		std::uint32_t PlanOf(const RE::NiAVObject& a_node);
		/** @brief The node's row. Generation and object are left 0. */
		FadeRootStatic StaticOf(const RE::NiAVObject& a_node);
	}
}
