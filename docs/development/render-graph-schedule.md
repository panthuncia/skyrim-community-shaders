# Render graph schedule

How to see what the render graph executes: the passes per queue, how they are batched, the barriers before each pass, and every wait between queues
with its cause. The data is ORG's `org::ScheduleTrace` (`extern/OpenRenderGraph/include/Render/RenderGraph/ScheduleTrace.h`). How CS runs the graph is
in [render-graph.md](./render-graph.md).

## How the order and the barriers are made

They depend on what the passes declare, never on the frame, so recorded command lists stay valid. No rule knows a pass by name.

- **Order.** Passes that conflict on a resource keep the order they were added in. CS lets ORG order the others level by level (`PassOrder`), so
  independent passes wait together once and overlap on the GPU.
- **Read groups.** Reads of a texture in the same layout on one queue share one barrier. So do reads of a buffer.
- **Wait groups.** The barriers of passes that don't depend on each other are recorded together before the first of them. A pass skipped at run time
  gives its barriers to the next pass that runs.
- **Submissions** cost GPU time, so while the GPU still has work queued, the submission thread collects them and submits them together (`SubmitHold`
  in ORG). It never holds back work that something waits for, such as a present.

Some passes do something their declarations don't show, so they keep their order among themselves on their queue: a pass with external waits, one that
uses the swap chain, one that declares no write, and one marked `KeepOrder()`. Mark both passes when one hands the other a value while recording, or
when both use a resource the graph does not know. Better: declare the use.

## Finding a missing declaration

- `CS_ORG_SHUFFLE_PASSES=<seed>` shuffles the passes that nothing orders, always the same way for one seed. If the image changes, or synchronization
  validation reports a hazard, some pass uses what it does not declare. Try a few seeds, then look in the schedule at the passes that use the resource.
- Development builds stop at a descriptor index or buffer ref that no pass declared. The `undeclared access` message names the code and the resource.

A resource no pass writes cannot be read too early, so reading it needs no declaration.

## Reading the schedule

Each of these has every epoch's passes in order, their barriers and the waits between queues with their causes:

- `CS_ORG_GRAPH_RESOURCES_FRAME=<n>` writes them at frame n to `<log directory>/graph-trace-<frame>/epoch-<n>.txt`. The test command `graph-trace` does
  the same at the next frame.
- A [diagnostic capture](./diagnostic-capture.md) has them in `schedule/<epoch>.json`, with the resource behind each entry.
