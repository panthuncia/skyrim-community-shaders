# GPU hardware counters

The **Nsight Perf** tab of the menu's Developer Tools measures the GPU's hardware counters per render graph pass: time, unit throughput and why
shaders wait. On NVIDIA that needs Vulkan and a build with the Nsight Perf SDK.

Use counters to learn why a pass is slow. For how long it takes, use the graph's own timestamps, because the profiler waits for the GPU around each
range and makes passes look dearer than they are:

- **One build:** the menu's profiler, or `gpu-summary.txt` and `gpu-passes.csv` in a [diagnostic capture](./diagnostic-capture.md).
- **A against B:** `CS_GPU_EVENT_TIMERS` with the test command `org:gpu-window=<label>` for each side, both in one launch
  ([test commands](./devtools.md)). Two launches differ by more than two windows of one.

On Intel GPUs the same tools read the driver's own counters. That must be asked for before the game starts (`CS_INTEL_GPU_CAPTURE=1`). Other GPUs and
D3D12 have no hardware counters here.

## Building with Nsight Perf

The [Nsight Perf SDK](https://developer.nvidia.com/nsight-perf-sdk) needs an NVIDIA login, so the build never downloads it. Extract it and configure
with `NVPERF_SUPPORT=ON` and `NVPERF_SDK_ROOT=<the folder that holds include/nvperf_host.h>`. The `ALL-WITH-NVPERF` preset in
`CMakeUserPresets.json.template` does that. The build copies `nvperf_grfx_host.dll` to `SKSE/Plugins/CommunityShaders/bin`. Without the DLL, or in a
build without the option, the tab says the counters are not available.

If a capture fails for lack of privileges, allow all users to read GPU performance counters in the NVIDIA Control Panel ([NVIDIA's
page](https://developer.nvidia.com/ERR_NVGPUCTRPERM)).

## Captures

- **Ranges** are the graph's pass names, such as `cs.dclf.main-opaque`. A trailing `*` matches a prefix. The barriers around a pass are ranges of
  their own, `cs.org.barrier.<where>.<pass>`, because a pass's range covers only its commands.
- **Metrics** are written `name[:kind]`, for example `gpu__time_duration:counter` or `sm__throughput:throughput`. The kinds are `counter` (a sum, the
  default), `ratio`, `throughput`, `active`, `elapsed` and `percycle`.
- **A sample takes several frames.** The chip can count only a few things at once, so each frame is one profiler pass, from one present to the next.
- **Starting takes a moment.** A range is written into a command list when it is recorded, and the graph keeps its lists. So a capture first makes the
  graph record again, and waits until that is done.
- **Only the graphics queue is measured**, and of nested ranges only the outermost. A chosen pass that runs on another queue is listed in a warning.

Results are in the tab, in `CommunityShaders.log` (`[GpuCounters]`) and, for every range, in `CommunityShaders-GpuCounters.csv` beside the log.

### Metric lists

For the tab's **Extra metrics** and the DevBench tool's `metrics`. Add `gpu__time_duration:counter` to each: averages are weighted by it.

- **Which unit is busy:** `<unit>__throughput:throughput`, with `fe`, `pda`, `vaf`, `vpc`, `raster`, `prop`, `zrop`, `crop`, `sm`, `l1tex`, `lts` and
  `dram` for the unit.
- **Why shaders wait:** `smsp__inst_executed:counter`, `sm__warps_active:active`, and `smsp__warp_issue_stalled_<reason>_per_warp_active:ratio` with
  `long_scoreboard`, `short_scoreboard`, `tex_throttle`, `math_pipe_throttle`, `mio_throttle`, `lg_throttle`, `wait`, `no_instruction` and `barrier`
  for the reason.
- **Memory traffic:** `dram__bytes_read:counter`, `dram__bytes_write:counter`, `smsp__inst_executed_pipe_lsu:counter`,
  `smsp__inst_executed_pipe_tex:counter`, and for register spills `l1tex__t_sectors_pipe_lsu_mem_local_op_ld:counter` and
  `l1tex__t_sectors_pipe_lsu_mem_local_op_st:counter`.
- **Early depth and geometry:** `prop__earlyz_output_samples:counter`, `pda__input_prims:counter`.

## Without the menu

**Switches:** `CS_GPU_COUNTERS_RANGES=cs.dclf.*` starts a capture on its own, with `CS_GPU_COUNTERS_SAMPLES` and `CS_GPU_COUNTERS_START_FRAME`.

**DevBench:** the tool `communityshaders.nvperf` (`status`, `metrics`, `capture`, `result`, `cancel`).

**Test runs:** the command `org:nvperf=<ranges>` and the wait `nvperf` ([test commands](./devtools.md)).

## Code

All in `src/Features/RemoteControl/`: `GpuCounters.h` is the interface, `GpuCountersBackend.h` what a GPU vendor's backend implements
(`NvPerfVulkan.cpp`, `IntelVulkan.cpp`). The NVIDIA backend uses ORG's `Telemetry/NvPerfCapture`.
