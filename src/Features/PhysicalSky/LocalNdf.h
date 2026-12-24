#pragma once

#include "Ndf.h"

struct LocalNdfManager
{
	void SetupResources();
	bool Update(const NdfSettings& settings, NdfTextureManager& textures, const std::string& worldspace);
	void DrawSettings(NdfSettings& settings, const std::string& worldspace, float2 cameraMeters);
	void DrawDebug();
	void RefreshAssets();
	static std::filesystem::path AssetPath(const std::string& asset);
	float4 GetRect() const { return rect; }
	float4 GetAltitude() const { return altitude; }
	NdfTextureSet GetTextures() const;
	ID3D11ShaderResourceView* GetMaximum() const { return maximum ? maximum->srv.get() : nullptr; }
	/** @brief The layer weights, for the cloud renderer's latch (ORGVolumetricClouds). */
	const std::vector<float4>& LayerWeights() const { return layerWeights; }

private:
	struct Parameters
	{
		float4 rect;
		float4 centerSize;
		float4 rotationWeights;
		float4 heightFeather;
		float4 altitude;
		uint32_t hasMask;
		uint32_t modelingAlpha;
		uint32_t dimension;
		uint32_t modelingBlend;
	};
	static_assert(sizeof(Parameters) == 96);
	eastl::unique_ptr<Texture2D> height, modeling, maximum;
	std::vector<float4> layerWeights;
	std::vector<std::string> assets;
	std::vector<std::string> activeAssets;
	std::vector<std::string> rejectedAssets;
	std::string key;
	uint64_t textureRevision = 0;
	float4 rect = {};
	float4 altitude = {};
	float effectiveTexelSize = 0.f;
	bool scanned = false;
};
