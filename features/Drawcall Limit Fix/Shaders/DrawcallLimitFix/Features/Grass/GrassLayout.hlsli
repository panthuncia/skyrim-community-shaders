#ifndef DCLF_GRASS_LAYOUT_HLSLI
#define DCLF_GRASS_LAYOUT_HLSLI

// Byte offsets and flags of grass's GPU rows, for every shader that reads them. Must match GrassLayout.h, which describes the fields.

static const uint kTiers = 3;
static const uint kLitInstances = 65536;
static const uint kMaxDrawSlots = kTiers * 1024;
static const uint kNoIndices = 0xFFFFFFFFu;
static const uint kNoMesh = 0xFFFFFFFFu;

static const uint kInstanceBytes = 32;
static const uint kInstanceLightBytes = 32;

static const uint kShapeRowBytes = 32;
static const uint kShapeBucket = 12;
static const uint kShapeCount = 20;
static const uint kShapeSpawnStart = 24;

static const uint kMeshRowBytes = 48;
static const uint kMeshIndexRef = 8;
static const uint kMeshVertexLayout = 16;
static const uint kMeshIndexCount = 24;
static const uint kMeshFirstIndex = 32;
static const uint kMeshVertexCount = 36;

// BucketEntry: the BucketRow, then a TextureRow per tier. Fields named "per tier" are arrays by tier.
static const uint kBucketRowBytes = 288;
static const uint kBucketFlags = 12;
static const uint kBucketVisibleBase = 16;  // per tier
static const uint kBucketInstanceCount = 28;
static const uint kBucketSamplers = 32;  // PBR, depth, colour
static const uint kBucketColourSampler = 40;
static const uint kBucketAlphaRef = 44;
static const uint kBucketBoundCenter = 48;
static const uint kBucketModelRadius = 60;
static const uint kBucketWavePeriod = 64;
static const uint kBucketDistScale = 68;
static const uint kBucketMinPixelScale = 72;
static const uint kBucketPbrFlags = 76;
static const uint kBucketScaleMask = 80;
static const uint kBucketOcclusionRadius = 92;
static const uint kBucketCanopyHeight = 96;  // per tier
static const uint kBucketFuzzRoughness = 108;
static const uint kBucketPbrParams1 = 112;
static const uint kBucketPbrParams2 = 128;
static const uint kBucketWindDirection = 144;
static const uint kBucketLodMeshCost = 152;  // tiers 1 and 2
static const uint kBucketPbrParams3 = 160;
static const uint kBucketPbrParams4 = 176;
static const uint kBucketTextures = 192;  // per tier
static const uint kTextureRowBytes = 32;

static const uint kBucketTruePbr = 1u << 0;
static const uint kBucketSphereNormal = 1u << 1;
static const uint kBucketTierOne = 1u << 2;
static const uint kBucketTierTwo = 1u << 3;
static const uint kBucketWindStill = 1u << 4;
static const uint kBucketUnderwater = 1u << 5;
static const uint kBucketPinBase = 1u << 6;  // shifted by the tier
static const uint kBucketNoMaps = 1u << 9;   // shifted by the tier

// InstanceFrame: the wind halfs, then the fade (unorm16) with the flags in the high 16 bits, then the light number.
static const uint kFrameBytes = 12;
static const uint kFrameTierMask = 3;
static const uint kFrameCollision = 1u << 2;
static const uint kFrameSimpleShading = 1u << 3;

// DrawRow: the tables' refs first.
static const uint kRowInstances = 0;
static const uint kRowShapes = 8;
static const uint kRowBuckets = 16;
static const uint kRowMeshes = 24;
static const uint kRowOwners = 32;
static const uint kRowFrame = 40;
static const uint kRowVisible = 48;
static const uint kRowInstanceSlots = 56;
static const uint kRowWindVector = 64;
static const uint kRowTimeBase = 80;
static const uint kRowDirLightDirection = 96;
static const uint kRowDirLightColor = 112;
static const uint kRowAmbientColor = 128;
static const uint kRowShadowMaskTexture = 144;
static const uint kRowCollisionTexture = 148;
static const uint kRowBucketSlots = 152;
static const uint kRowCollisionMask = 156;
static const uint kRowCollision = 160;  // GrassCollision::PerFrame
static const uint kRowWrapSampler = 224;
static const uint kRowLight = 232;
static const uint kRowFeedback = 240;
static const uint kRowIndexArena = 248;
static const uint kRowCull = 256;
static const uint kRowWind = 384;
static const uint kRowWindStormWave = kRowWind + 288;  // after the gust table: storm wave, variation, last frame's seconds
static const uint kRowWindStormTime = kRowWind + 304;
static const uint kRowWindEnabled = kRowWind + 312;
static const uint kRowWindEngineStrength = kRowWind + 316;

static const uint kCullMidLod = 1u << 0;
static const uint kCullFarLod = 1u << 1;
static const uint kCullOcclusion = 1u << 2;

// The draws buffer: DrawsHeader, two count arrays, then a DrawArgs array per depth phase.
static const uint kPhaseOneDraws = 0;
static const uint kPhaseTwoDraws = 4;
static const uint kColourDraws = 8;
static const uint kRetests = 16;
static const uint kTested = 20;
static const uint kPhaseOneInstances = 24;
static const uint kPhaseTwoInstances = 28;
static const uint kStatLive = 32;
static const uint kStatOutside = 36;
static const uint kStatThinned = 40;
static const uint kStatFaded = 44;
static const uint kStatFar = 48;
static const uint kStatCopies = 52;
static const uint kCountsOffset = 64;
static const uint kPhaseOneCountsOffset = kCountsOffset + kMaxDrawSlots * 4;
static const uint kPhaseOneArgs = kPhaseOneCountsOffset + kMaxDrawSlots * 4;
static const uint kDrawArgsBytes = 24;  // the first instance word, then the arguments
static const uint kPhaseTwoArgs = kPhaseOneArgs + kMaxDrawSlots * kDrawArgsBytes;

#endif  // DCLF_GRASS_LAYOUT_HLSLI
