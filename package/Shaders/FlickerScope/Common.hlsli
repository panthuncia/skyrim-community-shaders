#ifndef FLICKERSCOPE_COMMON_HLSLI
#define FLICKERSCOPE_COMMON_HLSLI

// FlickerScope's shared layout (src/FlickerScope/Analyzer.cpp). The ring has one array slice per analysis frame: colour as YCoCg in
// RGBA8 (Co and Cg offset by one half), NDC depth and motion vectors. Each frame T the newest slot is written, and the hold starting
// at s = T - (maxHold + 1) is tested against its baselines b = s - 1 and a = s + h.
// Frames are named by role: role 0 is b - 1, role 1 is b (the view every role is aligned to), role 2 is s, up to role
// maxHold + 3 = T.

#define FS_CELL 8            // analysis pixels a cell side: one detect group
#define FS_HEADER_WORDS 192  // Core::kHeaderWords
#define FS_ITEM_WORDS 8      // Core::kItemWords
#define FS_MAX_HOLD 8
#define FS_MAX_ROLES 12  // maxHold + 4

// Header words (Core::HeaderWord).
#define FS_COUNT 0
#define FS_STAMP 1
#define FS_VALID_CELLS 2
#define FS_RAW_FLAGGED 3
#define FS_LUMA_SUM 4
#define FS_PIXELS 5
#define FS_DARK_PIXELS 6
#define FS_TESTED 7
#define FS_HISTOGRAM 8
#define FS_GRID 24
#define FS_GRID_COUNT 96
#define FS_GRID_X 9
#define FS_GRID_Y 8

#define FS_MODE_MV 0
#define FS_MODE_CAMERA 1
#define FS_MODE_NONE 2

#define FS_INJECT_NONE 0
#define FS_INJECT_BLANK 1
#define FS_INJECT_FLASH 2
#define FS_INJECT_VANISH 3
#define FS_INJECT_BLIP 4
#define FS_INJECT_SHADOW 5

// Crops: the newest frames as RGB in a deeper ring, so that the CPU can still ask for a window once a readback has flagged it. Each
// role of a request becomes one tile of packed RGBA8 in the crop buffer, after FS_CROP_HEADER words.
#define FS_CROP_SLOTS 16
#define FS_MAX_REQUESTS 4
#define FS_CROP_ROLES 7
#define FS_TILE_W 64
#define FS_TILE_H 36
#define FS_CROP_HEADER 16

// Mirrors Analyzer.cpp, as do CropConstants and CameraConstants. Every member is a whole 16-byte row.
struct FrameConstants
{
	uint4 Size;          // analysis width, height, cells x, cells y
	uint4 Ring;          // newest slot, slots, max hold, motion mode
	float4 Scale;        // 1 / analysis width, 1 / analysis height, depth and motion UV scale x, y (dynamic resolution)
	float4 Gate;         // absolute floor, ratio over the noise floor, blink cap, minimum valid fraction
	float4 Ema;          // noise EMA rate, blink EMA rate, depth tolerance (share of distance), dark luma
	uint4 Run;           // readback stamp, FS_RUN_* bits, injected kind, list capacity
	float4 InjectRect;   // the injected rect in analysis UV: x0, y0, x1, y1
	float4 InjectParam;  // the injected value
	uint4 Crop;          // the newest frame's crop ring slot, crop requests this run, 0, 0
};

// Per request r: its rect in analysis UV (x0, y0, x1, y1), and its roles' crop ring slots: roles 0-3 in Slots[r * 2], 4-6 in
// Slots[r * 2 + 1], whose w is the role count.
struct CropConstants
{
	float4 Rect[FS_MAX_REQUESTS];
	uint4 Slots[FS_MAX_REQUESTS * 2];
};

// Per role, eight rows: Forward (role 1's NDC position to this role's clip space, rows 0-3) and Back (this role's NDC position
// to a position relative to role 1's eye, rows 4-7). Row-major, applied as dot(row, float4(ndc, 1)).
struct CameraConstants
{
	float4 Rows[FS_MAX_ROLES * 8];
};

float3 ToYCoCg(float3 rgb)
{
	return float3(dot(rgb, float3(0.25, 0.5, 0.25)), dot(rgb, float3(0.5, 0.0, -0.5)), dot(rgb, float3(-0.25, 0.5, -0.25)));
}

float Distance(float3 a, float3 b)
{
	const float3 d = abs(a - b);
	return d.x + 0.5 * (d.y + d.z);
}

uint RoleSlot(FrameConstants frame, uint role)
{
	return (frame.Ring.x + 1 + role) % frame.Ring.y;
}

#endif  // FLICKERSCOPE_COMMON_HLSLI
