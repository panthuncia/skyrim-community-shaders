#ifndef DCLF_GRASS_LAYOUT_HLSLI
#define DCLF_GRASS_LAYOUT_HLSLI

// Byte offsets and flags of grass's GPU rows, for every shader that reads them. Must match GrassLayout.h, which describes the fields.

static const uint kTiers = 3;                     // Mirrors kTiers
static const uint kLitInstances = 65536;          // Mirrors kLitInstances
static const uint kMaxDrawSlots = kTiers * 1024;  // Mirrors kMaxDrawSlots
static const uint kNoIndices = 0xFFFFFFFFu;       // Mirrors kNoIndices
static const uint kNoMesh = 0xFFFFFFFFu;          // Mirrors kNoMesh

static const uint kInstanceBytes = 32;       // Mirrors sizeof(GrassInstances::Instance)
static const uint kInstanceLightBytes = 32;  // Mirrors sizeof(GrassInstances::InstanceLight)

static const uint kShapeRowBytes = 32;    // Mirrors sizeof(GrassInstances::ShapeRow)
static const uint kShapeBucket = 12;      // Mirrors offsetof(GrassInstances::ShapeRow, bucket)
static const uint kShapeCount = 20;       // Mirrors offsetof(GrassInstances::ShapeRow, count)
static const uint kShapeSpawnStart = 24;  // Mirrors offsetof(GrassInstances::ShapeRow, spawnStart)

static const uint kMeshRowBytes = 48;      // Mirrors sizeof(GrassInstances::MeshRow)
static const uint kMeshIndexRef = 8;       // Mirrors offsetof(GrassInstances::MeshRow, indexRef)
static const uint kMeshVertexLayout = 16;  // Mirrors offsetof(GrassInstances::MeshRow, vertexDesc)
static const uint kMeshIndexCount = 24;    // Mirrors offsetof(GrassInstances::MeshRow, indexCount)
static const uint kMeshFirstIndex = 32;    // Mirrors offsetof(GrassInstances::MeshRow, firstIndex)
static const uint kMeshVertexCount = 36;   // Mirrors offsetof(GrassInstances::MeshRow, vertexCount)

// BucketEntry: the BucketRow, then a TextureRow per tier. Fields named "per tier" are arrays by tier.
static const uint kBucketRowBytes = 288;        // Mirrors sizeof(BucketEntry)
static const uint kBucketFlags = 12;            // Mirrors offsetof(BucketRow, flags)
static const uint kBucketVisibleBase = 16;      // Mirrors offsetof(BucketRow, visibleBase). Per tier
static const uint kBucketInstanceCount = 28;    // Mirrors offsetof(BucketRow, instanceCount)
static const uint kBucketSamplers = 32;         // Mirrors offsetof(BucketRow, pbrSampler). PBR, depth, colour
static const uint kBucketColourSampler = 40;    // Mirrors offsetof(BucketRow, colourSampler)
static const uint kBucketAlphaRef = 44;         // Mirrors offsetof(BucketRow, alphaRef)
static const uint kBucketBoundCenter = 48;      // Mirrors offsetof(BucketRow, boundCenter)
static const uint kBucketModelRadius = 60;      // Mirrors offsetof(BucketRow, modelRadius)
static const uint kBucketWavePeriod = 64;       // Mirrors offsetof(BucketRow, wavePeriod)
static const uint kBucketDistScale = 68;        // Mirrors offsetof(BucketRow, distScale)
static const uint kBucketMinPixelScale = 72;    // Mirrors offsetof(BucketRow, minPixelScale)
static const uint kBucketPbrFlags = 76;         // Mirrors offsetof(BucketRow, pbrFlags)
static const uint kBucketScaleMask = 80;        // Mirrors offsetof(BucketRow, scaleMask)
static const uint kBucketOcclusionRadius = 92;  // Mirrors offsetof(BucketRow, occlusionRadius)
static const uint kBucketCanopyHeight = 96;     // Mirrors offsetof(BucketRow, canopyHeight). Per tier
static const uint kBucketFuzzRoughness = 108;   // Mirrors offsetof(BucketRow, fuzzRoughness)
static const uint kBucketPbrParams1 = 112;      // Mirrors offsetof(BucketRow, pbrParams1)
static const uint kBucketPbrParams2 = 128;      // Mirrors offsetof(BucketRow, pbrParams2)
static const uint kBucketWindDirection = 144;   // Mirrors offsetof(BucketRow, windDirection)
static const uint kBucketLodMeshCost = 152;     // Mirrors offsetof(BucketRow, lodMeshCost). Tiers 1 and 2
static const uint kBucketPbrParams3 = 160;      // Mirrors offsetof(BucketRow, pbrParams3)
static const uint kBucketPbrParams4 = 176;      // Mirrors offsetof(BucketRow, pbrParams4)
static const uint kBucketTextures = 192;        // Mirrors offsetof(BucketEntry, textures). Per tier
static const uint kTextureRowBytes = 32;        // Mirrors sizeof(GrassInstances::TextureRow)

static const uint kBucketTruePbr = 1u << 0;       // Mirrors kBucketTruePbr
static const uint kBucketSphereNormal = 1u << 1;  // Mirrors kBucketSphereNormal
static const uint kBucketTierOne = 1u << 2;       // Mirrors kBucketTierOne
static const uint kBucketTierTwo = 1u << 3;       // Mirrors kBucketTierTwo
static const uint kBucketWindStill = 1u << 4;     // Mirrors kBucketWindStill
static const uint kBucketUnderwater = 1u << 5;    // Mirrors kBucketUnderwater
static const uint kBucketPinBase = 1u << 6;       // Mirrors kBucketPinBase: shifted by the tier
static const uint kBucketNoMaps = 1u << 9;        // Mirrors kBucketNoMaps: shifted by the tier

// InstanceFrame: the wind halfs, then the fade (unorm16) with the flags in the high 16 bits, then the light number.
static const uint kFrameBytes = 12;               // Mirrors sizeof(GrassInstances::InstanceFrame)
static const uint kFrameTierMask = 3;             // Mirrors kFrameTierMask
static const uint kFrameCollision = 1u << 2;      // Mirrors kFrameCollision
static const uint kFrameSimpleShading = 1u << 3;  // Mirrors kFrameSimpleShading

// DrawRow: the tables' refs first.
static const uint kRowInstances = 0;                        // Mirrors offsetof(GrassInstances::DrawRow, instances)
static const uint kRowShapes = 8;                           // Mirrors offsetof(GrassInstances::DrawRow, shapes)
static const uint kRowBuckets = 16;                         // Mirrors offsetof(GrassInstances::DrawRow, buckets)
static const uint kRowMeshes = 24;                          // Mirrors offsetof(GrassInstances::DrawRow, meshes)
static const uint kRowOwners = 32;                          // Mirrors offsetof(GrassInstances::DrawRow, owners)
static const uint kRowFrame = 40;                           // Mirrors offsetof(GrassInstances::DrawRow, frame)
static const uint kRowVisible = 48;                         // Mirrors offsetof(GrassInstances::DrawRow, visible)
static const uint kRowInstanceSlots = 56;                   // Mirrors offsetof(GrassInstances::DrawRow, instanceSlots)
static const uint kRowWindVector = 64;                      // Mirrors offsetof(GrassInstances::DrawRow, windVector)
static const uint kRowTimeBase = 80;                        // Mirrors offsetof(GrassInstances::DrawRow, timeBase)
static const uint kRowDirLightDirection = 96;               // Mirrors offsetof(GrassInstances::DrawRow, dirLightDirection)
static const uint kRowDirLightColor = 112;                  // Mirrors offsetof(GrassInstances::DrawRow, dirLightColor)
static const uint kRowAmbientColor = 128;                   // Mirrors offsetof(GrassInstances::DrawRow, ambientColor)
static const uint kRowShadowMaskTexture = 144;              // Mirrors offsetof(GrassInstances::DrawRow, shadowMaskIndex)
static const uint kRowCollisionTexture = 148;               // Mirrors offsetof(GrassInstances::DrawRow, collisionIndex)
static const uint kRowBucketSlots = 152;                    // Mirrors offsetof(GrassInstances::DrawRow, bucketSlots)
static const uint kRowCollisionMask = 156;                  // Mirrors offsetof(GrassInstances::DrawRow, collisionMaskIndex)
static const uint kRowCollision = 160;                      // Mirrors offsetof(GrassInstances::DrawRow, collision). GrassShared::CollisionConstants
static const uint kRowWrapSampler = 224;                    // Mirrors offsetof(GrassInstances::DrawRow, wrapSampler)
static const uint kRowLight = 232;                          // Mirrors offsetof(GrassInstances::DrawRow, light)
static const uint kRowFeedback = 240;                       // Mirrors offsetof(GrassInstances::DrawRow, feedback)
static const uint kRowIndexArena = 248;                     // Mirrors offsetof(GrassInstances::DrawRow, indexArena)
static const uint kRowCull = 256;                           // Mirrors offsetof(GrassInstances::DrawRow, cull)
static const uint kRowWind = 384;                           // Mirrors offsetof(GrassInstances::DrawRow, wind)
static const uint kRowWindStormWave = kRowWind + 288;       // Mirrors offsetof(GrassInstances::DrawRow, wind) + offsetof(GrassShared::WindConstants, stormWave)
static const uint kRowWindStormTime = kRowWind + 304;       // Mirrors offsetof(GrassInstances::DrawRow, wind) + offsetof(WindRow, stormTime)
static const uint kRowWindEnabled = kRowWind + 312;         // Mirrors offsetof(GrassInstances::DrawRow, wind) + offsetof(WindRow, enabled)
static const uint kRowWindEngineStrength = kRowWind + 316;  // Mirrors offsetof(GrassInstances::DrawRow, wind) + offsetof(WindRow, engineStrength)

static const uint kCullMidLod = 1u << 0;     // Mirrors kCullMidLod
static const uint kCullFarLod = 1u << 1;     // Mirrors kCullFarLod
static const uint kCullOcclusion = 1u << 2;  // Mirrors kCullOcclusion

// The draws buffer: DrawsHeader, two count arrays, then a DrawArgs array per depth phase.
static const uint kPhaseOneDraws = 0;                                              // Mirrors offsetof(DrawsHeader, phaseOneDraws)
static const uint kPhaseTwoDraws = 4;                                              // Mirrors offsetof(DrawsHeader, phaseTwoDraws)
static const uint kColourDraws = 8;                                                // Mirrors offsetof(DrawsHeader, colourDraws)
static const uint kRetests = 16;                                                   // Mirrors offsetof(DrawsHeader, retests)
static const uint kTested = 20;                                                    // Mirrors offsetof(DrawsHeader, tested)
static const uint kPhaseOneInstances = 24;                                         // Mirrors offsetof(DrawsHeader, phaseOneInstances)
static const uint kPhaseTwoInstances = 28;                                         // Mirrors offsetof(DrawsHeader, phaseTwoInstances)
static const uint kStatLive = 32;                                                  // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatLive
static const uint kStatOutside = 36;                                               // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatOutside
static const uint kStatThinned = 40;                                               // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatThinned
static const uint kStatFaded = 44;                                                 // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatFaded
static const uint kStatFar = 48;                                                   // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatFar
static const uint kStatCopies = 52;                                                // Mirrors offsetof(DrawsHeader, stats) + 4 * kStatCopies
static const uint kCountsOffset = 64;                                              // Mirrors kCountsOffset
static const uint kPhaseOneCountsOffset = kCountsOffset + kMaxDrawSlots * 4;       // Mirrors kPhaseOneCountsOffset
static const uint kPhaseOneArgs = kPhaseOneCountsOffset + kMaxDrawSlots * 4;       // Mirrors kPhaseOneArgs
static const uint kDrawArgsBytes = 24;                                             // Mirrors sizeof(GrassInstances::DrawArgs). The first instance word, then the arguments
static const uint kPhaseTwoArgs = kPhaseOneArgs + kMaxDrawSlots * kDrawArgsBytes;  // Mirrors kPhaseTwoArgs

#endif  // DCLF_GRASS_LAYOUT_HLSLI
