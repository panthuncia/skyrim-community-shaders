# GPU hardware counters and traces

The **Nsight Perf** tab of the menu's Developer Tools measures GPU work per render graph pass. It has two sources:

| Source            | What it gives                                                               | Needs                                                             |
| ----------------- | --------------------------------------------------------------------------- | ----------------------------------------------------------------- |
| Hardware counters | NVIDIA's counters for named passes: time, unit throughput, why shaders wait | An NVIDIA GPU, Vulkan and a build with the Nsight Perf SDK        |
| Pass timestamps   | Time of every pass, every frame, on every queue                             | Nothing                                                           |

A **capture** measures counters once. A **trace** runs a template, either many captures or many frames of timestamps, and writes one report that can
be compared with an earlier one. To compare two builds, use a timestamp trace.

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

## Traces

Pick a template, give the report a name, optionally pick a report to compare with, and press **Run trace**. The report goes to `NvPerf/<name>.json`
and `.txt` beside the log.

| Template                                                | Measures                                                                                 |
| ------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| `frame-timing`                                          | every pass, from timestamps                                                              |
| `dclf-timing`, `dclf-barrier-timing`                    | Drawcall Limit Fix's (DCLF) passes, from timestamps; the second also the barriers        |
| `frame`                                                 | every outermost range's time, from counters                                              |
| `dclf-passes`, `dclf-barriers`                          | DCLF's passes by epoch, from counters                                                    |
| `dclf-units`, `dclf-shader`, `dclf-memory`, `dclf-full` | the same with unit throughput, shader occupancy and stalls, memory traffic, or all of it |

How to read a report:

- **A row** is a range's time per frame. Groups sum their rows. With timestamps, the parts inside a pass have rows of their own. The total leaves them
  out, and so does a group that holds whole passes.
- **A difference marked `*`** is larger than both confidence intervals together. Ignore one without it.
- **Hitches are dropped and counted**: frames far from the median.
- **Ranges overlap.** A range starts when the queue reaches the pass and ends when its work is done, so a barrier's range holds the tail of the pass
  before it, and a sum counts some work twice. A **span** (`span:<name>`) is the time from the first of its ranges to the end of the last. Compare a
  stretch of passes by its span.
- **`[compute]` rows** ran on the compute queue, beside the graphics work. They are left out of the total.

A timestamp trace starts once a game is loaded, skips frames until the graph has recorded its lists with timers, and ends when every row's mean is
known well enough or `maxSamples` frames have passed.

### Templates of your own

Put `*.json` files in `Data/SKSE/Plugins/CommunityShaders/NvPerfTemplates`; `examples.json` there shows the form. A template can extend another:

```json
{
    "name": "dclf-shadow-timing",
    "extends": "dclf-timing",
    "ranges": ["cs.dclf.shadow.*", "cs.org.barrier.*"],
    "relativeHalfWidth": 0.01,
    "minSamples": 120,
    "maxSamples": 6000
}
```

`source` is `nvperf` or `timestamps`. `ranges`, `metricGroups` and `groups` replace the base's; `addRanges` and `addGroups` add to them. `startFrame`
is how many presents after the load the trace starts. DCLF builds pipelines in the first ones. The fields and their defaults are in `Template` in
`src/Features/RemoteControl/GpuCountersTrace.h`.

## Without the menu

**Switches** run a trace or a capture on their own:

```
CS_NVPERF_TEMPLATE=dclf-timing  CS_NVPERF_LABEL=before
CS_NVPERF_TEMPLATE=dclf-timing  CS_NVPERF_LABEL=after  CS_NVPERF_BASELINE=before
```

`CS_NVPERF_START_FRAME`, `CS_NVPERF_SAMPLES`, `CS_NVPERF_REPEATS`, `CS_NVPERF_MAX_REPEATS`, `CS_NVPERF_MIN_SAMPLES`, `CS_NVPERF_MAX_SAMPLES` and
`CS_NVPERF_HALF_WIDTH` override the template's values. `CS_GPU_COUNTERS_RANGES=cs.dclf.*` starts a single capture instead, with
`CS_GPU_COUNTERS_SAMPLES` and `CS_GPU_COUNTERS_START_FRAME`.

**DevBench** has two tools: `communityshaders.trace` (`templates`, `start`, `status`, `result`, `cancel`) and `communityshaders.nvperf` for captures
(`status`, `metrics`, `capture`, `result`, `cancel`).

## Code

All in `src/Features/RemoteControl/`: `GpuCounters.h` is the interface, `GpuCountersBackend.h` what a GPU vendor's backend implements
(`NvPerfVulkan.cpp`, `IntelVulkan.cpp`), `GpuCountersTrace.h` the traces, and `TraceStatistics.h` the statistics.
`src/RenderGraph/GpuTimingSource.h` is the timestamp source. The NVIDIA backend uses ORG's `Telemetry/NvPerfCapture`.
