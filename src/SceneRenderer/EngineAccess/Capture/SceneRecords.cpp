// The records' fields: which ones differ and the copy of some. No engine reads, so the scene mirror's test builds this file.

#include "SceneRenderer/EngineAccess/Capture/SceneCapture.h"
#include "SceneRenderer/EngineAccess/SceneClock.h"

#include <bit>
#include <cstring>

namespace SceneRenderer::SceneCapture
{
	std::uint32_t NodeRecord::Differ(const NodeRecord& a_o) const
	{
		std::uint32_t d = 0;
		d |= parent != a_o.parent ? kParent : 0u;
		d |= rtti != a_o.rtti ? kRtti : 0u;
		d |= (kind != a_o.kind || gate != a_o.gate) ? kKind : 0u;
		d |= ((flags ^ a_o.flags) & 1u) ? kHidden : 0u;
		d |= ((flags ^ a_o.flags) & RecordFlags(kind)) ? kFlags : 0u;
		d |= (userData != a_o.userData || formType != a_o.formType || formID != a_o.formID || actor != a_o.actor) ? kUserData : 0u;
		d |= controllers != a_o.controllers ? kControllers : 0u;
		d |= body != a_o.body ? kBody : 0u;
		d |= children != a_o.children ? kChildren : 0u;
		d |= (switchIndex != a_o.switchIndex || switchFlags != a_o.switchFlags || switchCurrent != a_o.switchCurrent || switchChild != a_o.switchChild) ? kSwitch : 0u;
		d |= (bsx != a_o.bsx || emittance != a_o.emittance || facts != a_o.facts) ? kExtra : 0u;
		d |= std::bit_cast<std::uint32_t>(currentFade) != std::bit_cast<std::uint32_t>(a_o.currentFade) ? kFadeCurrent : 0u;
		d |= fadeLevel != a_o.fadeLevel ? kFadeLevel : 0u;
		d |= fadeDoor != a_o.fadeDoor ? kFadeDoor : 0u;
		d |= std::bit_cast<std::uint32_t>(fadeAmount) != std::bit_cast<std::uint32_t>(a_o.fadeAmount) ? kFadeAmount : 0u;
		d |= std::bit_cast<std::uint32_t>(fadeNear) != std::bit_cast<std::uint32_t>(a_o.fadeNear) ? kFadeNear : 0u;
		d |= std::bit_cast<std::uint32_t>(fadeFar) != std::bit_cast<std::uint32_t>(a_o.fadeFar) ? kFadeFar : 0u;
		d |= fade109 != a_o.fade109 ? kFade109 : 0u;
		d |= fadeType != a_o.fadeType ? kFadeType : 0u;
		d |= treeLodSwitch != a_o.treeLodSwitch ? kTreeLodSwitch : 0u;
		d |= captured != a_o.captured ? kCaptured : 0u;
		return d;
	}

	std::uint32_t GeometryRecord::Differ(const GeometryRecord& a_o) const
	{
		std::uint32_t d = 0;
		d |= (type != a_o.type || ownBuffers != a_o.ownBuffers) ? kType : 0u;
		d |= (rendererData != a_o.rendererData || vertexBuffer != a_o.vertexBuffer || indexBuffer != a_o.indexBuffer || vertexDesc != a_o.vertexDesc ||
				 shapeVertexDesc != a_o.shapeVertexDesc ||
				 vertexCount != a_o.vertexCount || triangleCount != a_o.triangleCount || levelEnds != a_o.levelEnds || particles != a_o.particles ||
				 (copyTaken && a_o.copyTaken && !Api::SameCopies(copy, a_o.copy))) ?
		         kRenderer :
		         0u;
		d |= (skin != a_o.skin || skinRtti != a_o.skinRtti || skinPartition != a_o.skinPartition || skinData != a_o.skinData || boneCount != a_o.boneCount ||
				 mesh != a_o.mesh) ?
		         kSkin :
		         0u;
		d |= shown != a_o.shown ? kDismember : 0u;
		d |= property != a_o.property ? kProperty : 0u;
		d |= alpha != a_o.alpha ? kAlpha : 0u;
		d |= (layerProperty != a_o.layerProperty || altIndexList != a_o.altIndexList || altIndexBuffer != a_o.altIndexBuffer || altPrimCount != a_o.altPrimCount) ? kLayer : 0u;
		d |= extraValues != a_o.extraValues ? kExtra : 0u;
		d |= std::memcmp(multiParams.data(), a_o.multiParams.data(), sizeof(multiParams)) != 0 ? kMultiParams : 0u;
		d |= ranges != a_o.ranges ? kRanges : 0u;
		return d;
	}

	std::uint32_t PropertyRecord::Differ(const PropertyRecord& a_o) const
	{
		std::uint32_t d = 0;
		d |= rtti != a_o.rtti ? kRtti : 0u;
		d |= flags != a_o.flags ? kFlags : 0u;
		d |= material != a_o.material ? kMaterial : 0u;
		d |= std::bit_cast<std::uint32_t>(materialAlpha) != std::bit_cast<std::uint32_t>(a_o.materialAlpha) ? kMaterialAlpha : 0u;
		d |= (feature != a_o.feature || contributorBits != a_o.contributorBits || emptyOverlay != a_o.emptyOverlay || diffuseView != a_o.diffuseView ||
				 sourcePath != a_o.sourcePath) ?
		         kMaterialOther :
		         0u;
		d |= fadeNode != a_o.fadeNode ? kFadeNode : 0u;
		d |= emissive != a_o.emissive ? kEmissive : 0u;
		d |= controllers != a_o.controllers ? kControllers : 0u;
		d |= std::bit_cast<std::uint32_t>(alpha) != std::bit_cast<std::uint32_t>(a_o.alpha) ? kAlphaValue : 0u;
		d |= std::memcmp(projected.data(), a_o.projected.data(), sizeof(projected)) != 0 ? kProjected : 0u;
		d |= std::memcmp(landBlend.data(), a_o.landBlend.data(), sizeof(landBlend)) != 0 ? kLandBlend : 0u;
		d |= shadowPasses != a_o.shadowPasses ? kShadowPasses : 0u;
		d |= (effectData != a_o.effectData || blockOut != a_o.blockOut) ? kEffectData : 0u;
		return d;
	}

	std::uint32_t AlphaRecord::Differ(const AlphaRecord& a_o) const
	{
		return (flags != a_o.flags ? kFlags : 0u) | (threshold != a_o.threshold ? kThreshold : 0u) | (rtti != a_o.rtti ? kRtti : 0u) |
		       (controllers != a_o.controllers ? kControllers : 0u);
	}

	void NodeRecord::Assign(const NodeRecord& a_o, std::uint32_t a_f)
	{
		if (a_f & kParent)
			parent = a_o.parent;
		if (a_f & kRtti) {
			rtti = a_o.rtti;
			onVisible = a_o.onVisible;
		}
		if (a_f & kKind) {
			kind = a_o.kind;
			gate = a_o.gate;
		}
		if (a_f & kHidden)
			flags = (flags & ~1u) | (a_o.flags & 1u);
		if (a_f & kFlags)
			flags = (flags & ~RecordFlags(kind)) | (a_o.flags & RecordFlags(kind));
		if (a_f & kUserData) {
			userData = a_o.userData;
			formType = a_o.formType;
			formID = a_o.formID;
			actor = a_o.actor;
		}
		if (a_f & kControllers)
			controllers = a_o.controllers;
		if (a_f & kBody)
			body = a_o.body;
		if (a_f & kChildren)
			children = a_o.children;
		if (a_f & kSwitch) {
			switchIndex = a_o.switchIndex;
			switchFlags = a_o.switchFlags;
			switchCurrent = a_o.switchCurrent;
			switchChild = a_o.switchChild;
		}
		if (a_f & kExtra) {
			bsx = a_o.bsx;
			emittance = a_o.emittance;
			facts = a_o.facts;
		}
		if (a_f & kFadeCurrent) {
			currentFade = a_o.currentFade;
			fadeFlags = a_o.fadeFlags;
		}
		if (a_f & kFadeLevel)
			fadeLevel = a_o.fadeLevel;
		if (a_f & kFadeDoor)
			fadeDoor = a_o.fadeDoor;
		if (a_f & kFadeAmount)
			fadeAmount = a_o.fadeAmount;
		if (a_f & kFadeNear)
			fadeNear = a_o.fadeNear;
		if (a_f & kFadeFar)
			fadeFar = a_o.fadeFar;
		if (a_f & kFade109)
			fade109 = a_o.fade109;
		if (a_f & kFadeType)
			fadeType = a_o.fadeType;
		if (a_f & kTreeLodSwitch)
			treeLodSwitch = a_o.treeLodSwitch;
		if (a_f & kCaptured)
			captured = a_o.captured;
		if (a_f & kName)
			name = a_o.name;
		updatedFrame = SceneClock::Step();
	}

	void GeometryRecord::Assign(const GeometryRecord& a_o, std::uint32_t a_f)
	{
		if (a_f & kType) {
			type = a_o.type;
			ownBuffers = a_o.ownBuffers;
		}
		if (a_f & kRenderer) {
			rendererData = a_o.rendererData;
			vertexBuffer = a_o.vertexBuffer;
			indexBuffer = a_o.indexBuffer;
			buffersHeld = a_o.buffersHeld;
			vertexDesc = a_o.vertexDesc;
			shapeVertexDesc = a_o.shapeVertexDesc;
			vertexCount = a_o.vertexCount;
			triangleCount = a_o.triangleCount;
			levelEnds = a_o.levelEnds;
			particles = a_o.particles;
			copy = a_o.copy;
		}
		if (a_f & kSkin) {
			skin = a_o.skin;
			skinRtti = a_o.skinRtti;
			skinPartition = a_o.skinPartition;
			skinData = a_o.skinData;
			boneCount = a_o.boneCount;
			mesh = a_o.mesh;
		}
		// The shown flags belong to the skin instance. RaceMenu relinks an overlay onto a new skin instance after an armor change, and
		// the old flags drew only the partitions the armor had left shown.
		if (a_f & (kSkin | kDismember))
			shown = a_o.shown;
		if (a_f & kProperty)
			property = a_o.property;
		if (a_f & kAlpha)
			alpha = a_o.alpha;
		if (a_f & kLayer) {
			layerProperty = a_o.layerProperty;
			altIndexList = a_o.altIndexList;
			altIndexBuffer = a_o.altIndexBuffer;
			altIndexHeld = a_o.altIndexHeld;
			altPrimCount = a_o.altPrimCount;
		}
		if (a_f & kExtra)
			extraValues = a_o.extraValues;
		if (a_f & kMultiParams)
			multiParams = a_o.multiParams;
		if (a_f & kRanges)
			ranges = a_o.ranges;
	}

	void PropertyRecord::Assign(const PropertyRecord& a_o, std::uint32_t a_f)
	{
		if (a_f & kRtti) {
			rtti = a_o.rtti;
			lighting = a_o.lighting;
			port = a_o.port;
		}
		if (a_f & kFlags)
			flags = a_o.flags;
		if (a_f & kMaterial)
			material = a_o.material;
		if (a_f & kMaterialAlpha)
			materialAlpha = a_o.materialAlpha;
		if (a_f & kMaterialOther) {
			feature = a_o.feature;
			contributorBits = a_o.contributorBits;
			sourcePath = a_o.sourcePath;
			emptyOverlay = a_o.emptyOverlay;
			diffuseView = a_o.diffuseView;
			diffuseHeld = a_o.diffuseHeld;
		}
		if (a_f & kFadeNode)
			fadeNode = a_o.fadeNode;  // lifetime-ok: a record's own key
		if (a_f & kEmissive)
			emissive = a_o.emissive;
		if (a_f & kControllers)
			controllers = a_o.controllers;
		if (a_f & kAlphaValue)
			alpha = a_o.alpha;
		if (a_f & kProjected)
			projected = a_o.projected;
		if (a_f & kLandBlend)
			landBlend = a_o.landBlend;
		if (a_f & kShadowPasses)
			shadowPasses = a_o.shadowPasses;
		if (a_f & kEffectData) {
			effectData = a_o.effectData;
			blockOut = a_o.blockOut;
		}
		writer = 2;
		writtenFrame = SceneClock::Step();
	}

	void AlphaRecord::Assign(const AlphaRecord& a_o, std::uint32_t a_f)
	{
		if (a_f & kFlags)
			flags = a_o.flags;
		if (a_f & kThreshold)
			threshold = a_o.threshold;
		if (a_f & kRtti)
			rtti = a_o.rtti;
		if (a_f & kControllers)
			controllers = a_o.controllers;
	}
}
