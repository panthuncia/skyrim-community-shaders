# sched-p3: Skyrim's job lists on the scheduler, step one (2026-11-29)

Lead `sched-p3`, branch `sched/p3` (from org_integration 0fecd6aaf), worktree `org-port-worktrees/sched-p3`, stage `sched-p3`.
Plan: [cpu-scheduling.md](cpu-scheduling.md), phase 3 and the Director's review (decision 283). Step one only: every id
checked in Ghidra on both runtimes, a counting hook at the dispatch point that proves no job is lost, the mod check, and the
design of step two. Jobs still run on Skyrim's JobThreads; nothing moves.

## Commits

CS `sched/p3`: the counting hook (`src/Scheduling/EngineJobs.{h,cpp}`, the frame-job thunk counters in
`src/EngineZones.cpp`, the install in `src/XSEPlugin.cpp`), the `ragdolls` cs-test config, and these notes (shas in the
report).

## 1. Ghidra: the job system on AE 1.6.1170 and SE 1.5.97

Every row was decompiled or disassembled on both programs (`/skyrim/ae/...`, `/skyrim/se/...`) and the ids taken from the
address libraries (`perf-tools/addrid.py`). The SE program carries PDB names; they differ from CommonLib's and the AE rename
database for the first three rows, so the table uses one name per function.

### Functions

| Function | AE id | AE address | SE id | SE address | Notes |
|---|---|---|---|---|---|
| `JobList::Begin` (SE PDB: `BSJobs::JobList::Submit(JobList*, bool)`) | 69352 | 0x140cf67f0 | 67991 | 0x140c31e80 | `test rdx; jz; mov rdx,[rdx]; mov rcx,[rcx]; jmp Submit` twice (+0xB, +0x13 on both). r8 (force inline) passes through |
| `JobList::Finish` | 69353 | 0x140cf6810 | 67992 | 0x140c31ea0 | `mov rcx,[rcx]; test rcx,rcx; jnz Wait; ret` on both. Ghidra's SE decompile shows Wait inlined; the bytes are the jump |
| `JobList::CallClear` | 69355 | 0x140cf68a0 | 67994 | 0x140c31f40 | `mov rcx,[rcx]; test; jnz Clear; ret` (13 bytes) |
| Submit (SE PDB: `JobList::Begin_impl`) | 69376 | 0x140cf7470 | 68008 | 0x140c32770 | currentJob = 0, clears flag 2, appends the end marker once (flag 8), bumps a done guard; usedThreads 0 or forced: runs inline (sign up, RJI with a stack state, sign off, SetEvent); else NotifyJobThreadForBegin. Inline RJI call AE +0x1D2 / SE +0xC1, Notify call AE +0x1F3 / SE +0xDF |
| Wait (SE PDB: `JobList::Finish_impl`) | 69377 | 0x140cf76b0 | **68009** | 0x140c32890 | the SE id the prompt left open. Returns at once if the job array is empty, flag 2 (done) is set or there is no signal count. Loop while the last signal count > 0: a JobThread (thread-id lookup AE 69366 / SE 68001) with `bJoblistActiveWait` helps through Run(thread, list); **any other thread calls `SwitchToThread()`**. Then ++version, `WaitForSingleObjectEx(threadSignOffEvent)` while numThreadsSignedUp > 0, Clear (call AE +0xDF / SE +0xFD), flag 2 |
| RunJobsInternal (SE PDB: `JobList::Process`) | 69378 | 0x140cf77b0 | 68010 | 0x140c329b0 | `(list, threadNumber, state, limit)`; threadNumber is **unused** on both. The job call is the only indirect call: `mov edx,[rbx+0x10]; mov rax,[rdi]; add rdx,rdx; mov rcx,[rax+rdx*8+8]; call [rax+rdx*8]` at AE +0xC7 / SE +0xC0 (rdi = list, rbx = state), the same 17 bytes on both |
| Run (the worker loop; SE PDB: `BSJobs::JobThread::sub`) | 69380 | 0x140cf7af0 | 68012 | 0x140c32cb0 | RJI call AE +0x35C / SE +0x22C. On SE only Wait's helping calls it |
| JobThread::ThreadProc (vtable slot 1) | 69344 | 0x140cf6150 | 68058 | 0x140c34930 | AE calls Run; **SE inlines the worker loop** and calls RJI itself at +0x313, so SE has three RJI call sites, AE two |
| NotifyJobThreadForBegin | 69398 | 0x140cf94f0 | 68047 | 0x140c34210 | only caller: Submit. Wide lists (flag 0x40): min(usedThreads, 26) to ring B, the rest to ring A; one ReleaseSemaphore per thread. AE inlines the ring push; SE calls it (SE 68059, 0x140c34d60). Ring full: release the semaphore and `SwitchToThread()` |
| Clear | 69404 | 0x140cf9b30 | 68054 | 0x140c34650 | callers: Wait, CallClear, the list ctor. Static lists (flag 0x10) get their signal counts back; others empty their arrays and clear flag 8. ResetEvent(+0x68), flags \|= 3 |
| JobList destructor | (0x140cf6460) | | | | waits (Wait) unless flag 2, then frees |
| JobThread init | 69362 | 0x140cf6a90 | 67999 | 0x140c32050 | count = min(clamp(iMaxJobThreads, 1..32), X); X = physical cores on AE (`processorCoreCount`), **logical CPUs on SE** (`logicalProcessorCount`: 16 here). Per thread (SE 68057, 0x140c34840; inlined on AE): threadNumber, **Havok pre-registration with a 0x32000 stack** (AE 79091 / SE 77203), create callback, ring A + semaphore A for threads 0-5, ring B + semaphore B for 6+, `BSThread::Create`, priority from the table |
| ServingThread::ThreadProc | 35423 | 0x1405fc870 | 34567 | 0x140576cd0 | GetThreadScrapHeap, then per update: Begin each serving list, block on its `jobsDone`, its end function; then Finish each submitted one. SE calls the loop as 0x140576700 |
| `BSThread::Create` | 68261 | 0x140cc9f10 | 67003 | 0x140c07de0 | `CreateThread(entry)`, below normal, ResumeThread. Entry AE 0x140cca100 / SE 0x140c07fd0 = `jmp StartAddress` |
| BSThread StartAddress | 68445 | 0x140cd0d80 | 67147 | 0x140c0d680 | BSThreadEvent{thread, 0 = start}; vtable ThreadProc; BSThreadEvent{thread, 1 = stop}. Nothing else: no TLS write, no name |
| BSThreadEvent send | 68462 | 0x140cd1300 | 67164 | 0x140c0dc30 | `BSTEventSource::SendEvent` on source+8 |
| HavokThreadMemorySink::ProcessEvent | 79103 | 0x140ecf200 | 77215 | 0x140ded7c0 | start: router for this BSThread* from the map, or a new one with a 0x5000 stack; installs it on the thread. Stop: removes it; the router's dtor on its own thread quits Havok's thread state |
| Havok pre-registration (JobThreads only) | 79091 | 0x140ece870 | 77203 | 0x140decdb0 | `(BSThread*, 0x32000)`: puts a router with a 0x32000 stack in the sink's map before the thread starts |
| `MemoryManager::GetThreadScrapHeap` | 68088 | 0x140cc3660 | 66841 | 0x140c01800 | lazy: builds the scrap heap in TLS on first call, links it into MemoryManager+0x410 |

### Globals

| Global | AE id | AE address | SE id | SE address |
|---|---|---|---|---|
| marker data: signal / sync / end | 410353 / 410354 / 410355 | 0x1432580c0 / c4 / c8 | 523799 / 523800 / 523801 | 0x142ff7780 / 84 / 88 |
| end marker's function | 69397 | 0x140cf94e0 | 68045 | 0x140c34100 |
| JobThread count (`lReleaseCount`) | 410356 | 0x1432580cc | 523793 | 0x142ff7760 |
| JobThread create / start callbacks (null in retail, no engine writer) | 410357 / 410358 | 0x1432580d0 / d8 | 523797 / 523798 | 0x142ff7770 / 78 |
| JobThread array (32 x 0xA78) | 410367 | 0x143258110 | 523807 | 0x142ff77b0 |
| ring A + semaphore A (threads 0-5) | 410368, 410366 | 0x14326d010, 0x143258108 | 523809, 523806 | 0x14300c6b0, 0x142ff77a8 |
| ring B + semaphore B (threads 6+, wide lists) | 410374, 410373 | 0x14326f030, 0x14326f028 | 523815, 523814 | 0x14300e6d0, 0x14300e6c8 |
| `iMaxJobThreads:General` Setting (value at +8, default 32) | 380745 | 0x142012410 (value 0x142012418) | 508784 | 0x141deec48 (value 0x141deec50) |
| `bJoblistActiveWait:General` Setting | 388518 | 0x142029a08 (value 0x142029a10) | 511942 | 0x141e06048 (value 0x141e06050) |
| serving lists (`BSTArray<ManagerJL*>`) | 403104 | 0x1431771b8 | 516843 | 0x142f26648 |
| serving lists' (function, name) table, the stall probe's names | | 0x142011920 | | (not needed: the probe is AE only) |
| BSThreadEvent source | 410209 | 0x1431cc318 | 523670 | 0x142f6b9d8 |
| Havok `hkMemoryRouter` TLS index | 407383 | 0x1431b14d4 | 520865 | 0x142f50b74 |

SE versus AE: the same two rings and the same 6-thread split; SE counts logical CPUs (16 JobThreads here, AE 8), so SE has
ten ring-B threads that only wide lists wake. SE's ThreadProc inlines the worker loop (a third RJI call site). Everything
else, layouts included, matches.

### Layouts

`JobListLocal` (0xD8) is CommonLib's `BSJobs::JobListLocal`, confirmed on both: jobArray +0x00 (16-byte `(fn, data)`
entries, size at +0x10), signalJobCountArray +0x18 (int64 per signal group, size at +0x28), its static copy +0x30,
stalledJobCountArray +0x48 (uint32 per sync, high bit = resolved), name +0x60, threadSignOffEvent +0x68, doneGuards +0x70,
currentJob +0x90 (the claim cursor), numThreadsSignedUp +0x98, version +0xA0, waitForGuard +0xA8, eventFlag +0xB0 (the
serving list's `jobsDone`), numSyncs +0xB8, batchSize +0xC0, lastSignalJob +0xC4, currentDoneGuard +0xC8, usedThreads +0xCC,
flags +0xD0 (0x2 done, 0x8 end marker in the array, 0x10 static signal counts, 0x40 wide), overallPriority +0xD4.

A worker's list state (0x20; CommonLib's `ThreadJobListState` names +0x10 and +0x14 the other way round): list +0x00,
version +0x08 (int32), signal index +0x0C, the entry being run +0x10, the claim cursor's snapshot +0x14, single-threaded
+0x18, priority +0x19. A ring descriptor (0x20): list, jobIndexStart, signalIndexStart, version, toConsume, toConsumeCommit.

Entries: each is `(fn, data)`. Markers are entries whose data is the signal or sync marker; the list ends at an entry whose
data is the end marker. Every entry but the end is claimed by compare-and-swap on currentJob and called, markers included
(their functions do nothing). A signal marker starts a new signal group; a group's count is its entries, the marker first.

### How a job runs and signs off

1. A worker signs up (`++numThreadsSignedUp`; Run does it twice around one RJI call and its re-push), then calls RJI with
   its state. RJI returns 0x20 at once if the state's version is not the list's.
2. RJI claims the next entry, calls `fn(data)`, decrements the current signal group's count. When the last group's count
   reaches zero it sets `eventFlag` (`jobsDone`) and returns done (0x2 \| 0x1).
3. At a sync marker whose previous group still counts jobs, RJI adds one to the sync's stalled count and returns 0x4: the
   worker drops the state and signs off. The worker that later passes the sync (count zero, stalled count N > 0) returns
   0x10 and **re-pushes the list into its ring for N workers** from that entry, then goes on.
4. The end marker returns 0x2. Sign-off: `--numThreadsSignedUp`; at zero, `SetEvent(threadSignOffEvent)`.
5. Wait sees the last group's count at zero, bumps the version (stale ring descriptors then return 0x20), blocks until
   every worker signed off, and clears the list.

### BSThread's start path, and what the arena observer must set up

Read on both runtimes: `BSThread::Create`, its entry jump, StartAddress, the BSThreadEvent send, every sink of that event
(the engine registers exactly one, `HavokThreadMemorySink`, AE 0x140ece790; SE 0x140ded370; nothing else reads or writes
the source), JobThread init and ThreadProc, the Havok sink, the router setup (AE 0x140edb2c0 / 0x140a99650 / 0x140a89500 /
0x140a8e4b0) and teardown (0x140edb130 -> 0x140a99670), the scrap heap, and the exe's TLS directory (template 0x2A0C bytes,
no TLS callbacks on either runtime).

Per-thread state a JobThread has before it runs a job, and how a TBB worker gets each:

| State | Where | Set up by | TBB worker |
|---|---|---|---|
| Static TLS block (scrap heap pointer +0x6C0, the heap itself +0x6D0, +0x760, memory-context tag +0x768, main-thread flag +0x880) | the exe's implicit TLS | the OS loader from the template, for every thread | the same: the template is per thread and there are no TLS callbacks |
| Scrap heap | TLS +0x6C0/+0x6D0, linked into MemoryManager+0x410 | JobThread::ThreadProc calls `GetThreadScrapHeap` first (lazy anyway) | **observer: call GetThreadScrapHeap** once per thread (AE 68088 / SE 66841), as ThreadProc does |
| Memory-context tag | TLS +0x768 | saved and restored around each tagged call (Create, Submit, the sink, ...) | nothing: template value 2, transient |
| Main-thread flag | TLS +0x880 | set to 1 for the main thread in SetupJobLists | nothing: 0 on workers, as on JobThreads |
| Havok memory router and thread state | Win32 TLS (`hkMemoryRouter` index AE 0x1431b14d4 / SE 0x142f50b74, a 0x28-byte block at the index AE 0x1431b1570), the router object in the sink's map keyed by the BSThread* | JobThread init pre-registers a router with a **0x32000** stack (AE 79091 / SE 77203); the start event installs it on the thread (sink AE 79103 / SE 77215) | **observer: pre-register with 0x32000 for a per-worker stand-in BSThread object, then send BSThreadEvent{stand-in, start} through the engine's source** (AE 410209 + send 68462 / SE 523670 + 67164), so any plugin's sink sees it too. Teardown at thread exit: BSThreadEvent{stand-in, stop} on the same thread |
| JobThread start callback | AE 410358 / SE 523798 | null in retail; called with the JobThread* | **fatal if non-null** in step two (it expects a JobThread). Logged at kDataLoaded in step one |
| JobThread index | the thread array, searched by thread id (AE 69366 / SE 68001) | JobThread init | not needed: only Wait looks it up, and step two replaces Wait; RJI ignores its thread number |
| Thread priority | | Create (below normal), init (table: normal) | the arena observer (phase 2) |
| Name, affinity, ideal processor | | none in retail (empty stubs) | none |

The stand-in BSThread object: 0x50 bytes in BSThread's layout (vtable `RE::VTABLE_BSThread`, handle +0x30, thread id +0x40,
initialized +0x48), one per worker, alive until its stop event. The Havok sink only keys by the pointer; the fields are for
plugins' sinks.

Not per thread, so nothing to set up: stage events, the serving thread's events, list versions, the job lists themselves.

## 2. The counting hook (`src/Scheduling/EngineJobs.{h,cpp}`)

Installed at plugin load (before Main's init makes the JobThreads), in every mode, not in VR, only on AE 1.6.1170 and SE
1.5.97 (other runtimes: a log line, nothing written). Every site's bytes are checked first; a mismatch is fatal and names the
site and, for a branch, where it goes.

| Hook | Site | What it does |
|---|---|---|
| Begin | Begin's two `jmp Submit` | ends a round left open (checks it), opens a round (version, entries before the end marker), calls Submit |
| Dispatch | Submit's call to NotifyJobThreadForBegin | counts the dispatch and its wakes (usedThreads), passes on. Step two replaces this call |
| Run | Submit's inline RJI call, Run's, SE ThreadProc's | one sign-up and its sign-off: counts sign-offs, stalls (0x4), stall wakes (0x10), stale states (0x20, which must run nothing) |
| Entry | RJI's job call, rewritten as a call to a stub (with unwind data) that makes the same call and then counts | counts each entry (jobs and markers) against the open round; fatal if it runs outside a round, at another version, or outside a counted RJI call |
| Close | Wait's call to Clear, CallClear's body | checks the round: entries run = entries in the list = the engine's claim cursor; the end marker in place; every signal count zero; at Wait also no worker signed up (engine's count and ours) and at least one sign-off |
| Frame jobs | EngineZones' frame-job thunks (stall probe, AE) | each thunk counts its calls; at each update's end with the serving thread idle, every thunk's calls must equal the jobs the hook saw run through it |

At exit it logs one line per list and a total, and writes `engine_jobs` into the status report.

## 3. Mods that hook the job system

- **Statically:** every SKSE plugin DLL in the MO2 instance (`C:\Modding\MO2\mods`, 362 DLLs, 59 active mods) searched for
  `JobList`, `JobListManager`, `JobThread`, `iMaxJobThreads`, `bJoblistActiveWait` and `NotifyJobThread`. Hits: CS itself
  (EngineZones' site names), Crash Logger (RTTI names it prints), RaceMenu's `skee64.dll` (`JobListTool`, the name of its
  xbyak code buffer in its init's error path, not a job-list hook), and the user's own SSECullingOptimizations (inactive in
  the profile; it reads job lists for culling diagnostics). Engine Fixes and SSE Display Tweaks link oneTBB but carry no
  job-system strings. No known public plugin patches JobListManager or these functions.
- **At run time:** every hooked site is checked before writing (the branch opcode and its engine target, or the exact bytes);
  another plugin's patch at any of them is fatal with the site's name and the module it jumps to. Every run in section 5
  installed cleanly with this modlist, so nothing else writes these sites. The JobThread create and start callbacks, which a
  plugin could set to run code on each JobThread, are null in every run (`[EngineJobs] ... callbacks: create 0x0, start 0x0`).
- What the check can still miss: a plugin that hooks a *caller* of Begin or Finish, or swaps job functions in a list's
  entries (as the stall probe does). Both keep working under step two, since lists, entries and functions stay the engine's.

## 4. Step two's design (against an abstract frame arena)

Phase 2 (sched-p2) owns the scheduler. Step two needs only this from it; the names are placeholders:

```cpp
// The frame arena: high priority, W workers plus the caller's slot.
struct FrameArena
{
	void Enqueue(Task a_task);                  // any thread, also from outside the arena
	void OnWorkerEntry(void (*a_once)());       // the observer: runs once per worker thread before its first task
};
```

### Dispatch: a list becomes tasks

`EngineJobs::Dispatch` (Submit's NotifyJobThreadForBegin call) stops calling the engine and enqueues `usedThreads` tasks,
wide or not (rings A and B go; the 26 cap goes):

```cpp
struct ListTask { List* list; std::int32_t version; std::uint32_t entry; std::uint32_t signal; };

void Dispatch(List* a_list)
{
	CountDispatch(a_list);  // step one's bookkeeping stays
	for (auto n = a_list->usedThreads; n; --n)
		arena.Enqueue([t = ListTask{ a_list, Version(*a_list), 0, 0 }] { RunListTask(t); });
}

// What Submit's inline path and Run do for one state: sign up, run, sign off.
void RunListTask(const ListTask& a_task)
{
	auto* list = a_task.list;
	++list->numThreadsSignedUp;
	State state{ list, a_task.version, a_task.signal, a_task.entry, a_task.entry, false, list->overallPriority };
	std::uint32_t status;
	do {
		status = RunJobs(list, 0, &state, Limit(list));  // step one's counting wrapper around RJI
		if (status & kWakeStalled)
			Requeue(list, state);                            // below
	} while (!(status & (kDone | kStalled | kStale)));
	if (--list->numThreadsSignedUp == 0)
		SetEvent(list->threadSignOffEvent);
	Progress(list);                                          // wakes a blocked waiter (below)
}
```

- `Limit(list)`: Run passes `bJobList...` (AE 0x142029a04) for lists with a nonzero `overallPriority`, else 0; the task does
  the same.
- A task's RJI result with none of 0x2, 0x4, 0x20 means it ran up to its limit or found the claim cursor behind its state;
  it loops. The loop is bounded by the list's entries: each pass claims one or returns.
- The JobThread index: RJI ignores it, so tasks pass 0.

### Sync points: re-enqueue with a bound

A task that stops at an unmet sync (0x4) ends: RJI already added it to that sync's stalled count. The task that passes the
sync (0x10) re-enqueues the stalled count's tasks from its own position, exactly what Run's re-push does with the ring:

```cpp
void Requeue(List* a_list, const State& a_state)
{
	const auto stalled = a_list->stalledJobCountArray[a_state.signalIndex - 1] & 0x7FFFFFFF;
	CountRequeue(a_list, stalled);  // fatal past the bound
	for (auto n = stalled; n; --n)
		arena.Enqueue([t = ListTask{ a_list, a_state.version, a_state.entry, a_state.signalIndex }] { RunListTask(t); });
}
```

Nothing spins: a stalled task frees its worker and the list comes back as new tasks only when the sync is met. Bound: a
round re-enqueues at most `usedThreads * numSyncs` tasks (each sync's stalled count is at most the tasks alive at it, and
those are at most usedThreads plus the waiters). The census reports re-enqueues per round; more than the bound is fatal.

### Waiting: help, then block

`Wait` (AE 69377 / SE 68009) is replaced whole: Finish jumps to it, the destructor calls it, and its JobThread lookup and
`SwitchToThread` loop go. The waiter runs that list's entries itself, the same body as a task, so it never runs another
list's work, and it blocks only when the list cannot move without other threads:

```cpp
void Wait(List* a_list)
{
	if (!a_list->jobArray.size() || (a_list->flags & kFlagDone) || !a_list->signalJobCountArray.size()) {
		a_list->flags |= kFlagDone;  // as the engine does for the empty case
		return;
	}
	auto& slot = Slot(a_list);
	while (LastSignalCount(a_list) > 0) {
		const auto seen = slot.progress.load();
		const auto status = HelpOnce(a_list);  // RunListTask at the current version, from entry 0
		if ((status & kStalled) && LastSignalCount(a_list) > 0) {
			++slot.waiters;
			WaitOnAddress(&slot.progress, &seen, sizeof(seen), INFINITE);  // woken by Progress()
			--slot.waiters;
		}
	}
	++a_list->version;
	while (a_list->numThreadsSignedUp > 0)
		WaitForSingleObjectEx(a_list->threadSignOffEvent, INFINITE, FALSE);  // as the engine: a kernel wait
	ClearAfterWait(a_list);  // step one's round check, then Clear
	a_list->flags |= kFlagDone;
}

void Progress(List* a_list)
{
	auto& slot = Slot(a_list);
	++slot.progress;
	if (slot.waiters)
		WakeByAddressAll(&slot.progress);
}
```

- No deadlock with nested lists: a job on a worker that begins and finishes a sub-list runs the sub-list's unclaimed entries
  itself. It blocks only on entries already claimed, and those run on live threads; a chain of nested waits ends at a thread
  that runs its own list's entries. The tasks still queued for that list find nothing left and return at once.
- The main thread helps only on the list it waits for, as JobThreads do today. It is raised to above normal in the same
  change (the Director's review).
- A stalled waiter's own stall is in the sync's stalled count, so the resolver also enqueues one task for it; that task finds
  the list moved on and returns. Counted, inside the bound.

### The observer

`OnWorkerEntry`, once per worker thread (a `thread_local` flag: workers move between arenas, so not per arena entry), before
its first Skyrim job, in this order:

1. `MemoryManager::GetThreadScrapHeap` (AE 68088 / SE 66841).
2. A stand-in BSThread (0x50 bytes: vtable, duplicated thread handle at +0x30, thread id at +0x40, initialized at +0x48).
3. Havok pre-registration with a 0x32000 stack for the stand-in (AE 79091 / SE 77203), as JobThread init does.
4. BSThreadEvent{stand-in, 0} through the engine's source (AE 410209 / SE 523670, sent with AE 68462 / SE 67164): the Havok
   sink installs the router on this thread, and plugins' sinks see a thread start.
5. Fatal if the JobThread start callback (AE 410358 / SE 523798) is set: it expects a JobThread.

Teardown, in a `thread_local` object's destructor on the worker's own thread at its exit: BSThreadEvent{stand-in, 1}, which
removes the router and quits Havok's thread state. The scrap heap stays linked, as the engine leaves an exited BSThread's.

### iMaxJobThreads

Only after step one's proof (every config in section 5 with no mismatch) and with the dispatch hook enqueuing tasks: write 1
to the Setting's value (AE 0x142012418 / SE 0x141deec50) at plugin load, before Main's init reads it. Not 0: JobThread init
maps 0 to 32 (`clamp`), so 0 would make the most threads, not none. The one JobThread then blocks on its semaphore
forever: no list reaches a ring (step two checks that the rings' cursors never move). SE drops from 16 JobThreads to 1, AE
from 8.

### What stays from step one

The counting hooks stay on as the proof: Begin, the round checks at Clear, the entry stub and the frame-job comparison. The
Run-site counting moves into `RunListTask` and `HelpOnce`; the RJI call sites in Run and SE's ThreadProc stay hooked and must
then count nothing (a fatal if a JobThread ever runs a list).

## 5. Runs

All on stage `sched-p3` (Dev-Fast, /Od), AE 1.6.1170, 16 CPUs. `cpu_load` reported no saturated seconds in any run, so
none was void. The stall-walk and ragdoll runs had the stall probe on (`CS_STALL_PROBE=1`), so they also compared the
probe's 52 frame-job thunks (54 entries in the 7 serving lists) with the hook's counts at every update's end.

| Config | Label | Result | Lists | Rounds | Jobs + markers | Sign-offs | Stale | Frame-job checks |
|---|---|---|---|---|---|---|---|---|
| `d3d11+quick` | sched-p3-d3d11-quick | fatal (a wrong check, fixed: below) | | | | | | |
| `d3d11+quick` | sched-p3-d3d11-quick2 | passed | 26 | 2,777 | 807,138 + 2,715 | 297,932 | 93,021 | - |
| `guest+quick` | sched-p3-guest-quick | passed | 26 | 2,982 | 883,863 + 2,968 | 457,057 | 199,767 | - |
| `native-vulkan+quick` | sched-p3-nvk-quick | passed | 23 | 2,523 | 905,885 + 3,049 | 568,095 | 281,988 | - |
| `native-vulkan+stall-walk` | sched-p3-nvk-walk | passed | 22 | 87,858 | 30,514,323 + 106,696 | 11,851,235 | 3,432,736 | 3,934, all equal |
| `d3d11+stall-walk` | sched-p3-d3d11-walk | passed | 26 | 87,170 | 25,038,553 + 87,158 | 7,297,119 | 1,477,420 | 3,145, all equal |
| `d3d11+quick` with `ragdolls.toml`'s steps (`--set`) | sched-p3-d3d11-ragdolls | passed | 26 | 27,087 | 7,832,831 + 26,236 | 4,400,226 | 2,647,490 | 946, all equal |

Every round in every passing run matched the engine's bookkeeping, and every frame-job check matched. The first run's
fatal was `list 'TES::CellAnimations' (round 2, version 1) at its wait: the engine counts 3 workers still signed up`. Wait
returns once it reads the sign-up count at zero, and workers holding an older ring descriptor can sign up right after; they
see the new version and run nothing (0x20). The check was wrong, not the engine: the engine's count is not final at Clear.
It now checks only the workers at the round's version (ours), which is final.

The ragdoll run: the guard fight ran 600 frames with combat on, then `killall`; the shot shows the guard's ragdoll on the
road. `RagdollsPostphysics` ran 49,036 jobs in 937 rounds there (5,328 in 97 rounds in `d3d11+quick`).

Per-list counts from one walk (`d3d11+stall-walk`, about 3,136 updates):

| List | Rounds | Jobs | Markers | Sign-offs | Stalls |
|---|---|---|---|---|---|
| UpdateParticles | 3,136 | 17,549,584 | 0 | 102,807 | 0 |
| TES::UpdateAnimatedRefs | 3,140 | 2,897,152 | 0 | 100,497 | 0 |
| DynamicCellNode | 3,136 | 2,074,060 | 0 | 455,237 | 0 |
| DynamicPreRender | 6,272 | 1,677,895 | 0 | 1,468,345 | 0 |
| TESAnimations | 3,136 | 134,718 | 0 | 297,304 | 0 |
| DynamicActorMovement | 3,136 | 96,303 | 0 | 321,639 | 0 |
| UpdateNonRenderSafeAI | 3,136 | 93,170 | 0 | 323,739 | 0 |
| RagdollsPostphysics | 3,136 | 93,167 | 0 | 12,393 | 0 |
| DynamicActorAnim | 3,136 | 92,647 | 0 | 418,054 | 0 |
| TES::CellAnimations | 2,812 | 78,736 | 5,624 | 3,016,065 | 1,933,243 |
| Main prepare render | 3,136 | 43,904 | 25,088 | 147,314 | 62,642 |
| Main render scene | 3,136 | 43,904 | 18,816 | 125,363 | 46,963 |
| SceneListAccumCulling | 9,081 | 38,806 | 0 | 54,475 | 0 |
| Main render 1st person | 3,136 | 31,360 | 18,816 | 104,184 | 38,323 |
| Clear Lists | 3,136 | 21,952 | 0 | 40,768 | 0 |
| Main post render | 3,135 | 15,675 | 6,270 | 53,284 | 15,675 |
| Main update cells | 3,136 | 15,680 | 0 | 31,360 | 0 |
| Main render end | 3,136 | 12,544 | 12,544 | 72,127 | 31,359 |
| ActorCombat | 3,136 | 9,621 | 0 | 41,516 | 0 |
| SceneListAccumRegister | 3,136 | 6,272 | 0 | 6,271 | 0 |
| Main update player | 3,136 | 6,272 | 0 | 21,952 | 0 |
| UpdateMorphing | 3,135 | 3,186 | 0 | 50,384 | 0 |
| DynamicActorUpdate | 3,136 | 1,478 | 0 | 4,444 | 0 |
| DynamicPostRender | 3,136 | 361 | 0 | 25,982 | 0 |
| PathRequests | 3,136 | 95 | 0 | 1,549 | 0 |
| ProjectileUpdate | 11 | 11 | 0 | 66 | 0 |

Every list ran dispatched (none inline). The wide culling lists ("Culling geometry list") never began in these runs.

What the counts say for step two:
- **Sign-offs far above jobs on small lists** (DynamicActorAnim: 418k sign-offs for 93k jobs): six workers wake for every
  list however few entries it has, and most find nothing. Tasks would do the same; step two can size the task count by
  the entry count.
- **TES::CellAnimations stalls about 690 times a round** (about 28 entries, 2 sync markers) with about one stall wake a
  round, so these are not ring re-pushes. They fit a JobThread waiting on the list inside a job: its Finish helps by calling
  Run in a loop, and each call stops at the unmet sync and returns. That is Skyrim's helping wait spinning through RJI;
  step two's Wait blocks on progress instead. Inferred from the counts and the code, not traced per caller.
- Stale sign-ups (0x20) are common (up to one in four): ring tokens left after a list finished.
- SE: see "SE 1.5.97" below.

### SE 1.5.97 (the Director's follow-up)

cs-test targets SE with the README's recipe, no hand launch: `CS_TEST_MO2="D:\MO2 installations\MO2 1.5.97 Dev"
CS_TEST_LAB=D:\CSLab-SE CS_TEST_DOCUMENTS=D:\CSLab-SE\documents`, staged with `--base-aio` the SE instance's `CS AB p3-se`
(plus DXVK and Streamline DLLs copied from `CS AB nfg`), `--set game.save=SETest` (Riverwood, in Tamriel, so stall-walk's
`setpos` route runs as is), `game.mods_off` with `TressFXSSE` (and `ImprovedCameraSE` for native), and `*TerrainHelper.esp`
added to the SE profile's `plugins.txt` for the runs and removed after. For these runs the hook also counts RJI calls per
call site (`[EngineJobs] RunJobsInternal calls by site`).

| Config | Label | Result | Lists | Rounds | Jobs + markers | Sign-offs | RJI calls: inline / worker loop / ThreadProc |
|---|---|---|---|---|---|---|---|
| `d3d11+quick` | sched-p3-se-d3d11-quick | passed (before the site counters) | 25 | 2,716 | 207,436 + 2,716 | 416,858 | - |
| `d3d11+quick` | sched-p3-se-d3d11-quick2 | passed | 25 | 2,744 | 209,547 + 2,744 | 161,402 | 0 / 76,980 / 104,513 |
| `d3d11+stall-walk` (probe on) | sched-p3-se-d3d11-walk | passed | 25 | 122,665 | 8,857,516 + 122,664 | 8,223,763 | 0 / 4,019,640 / 5,699,858 |
| `native-vulkan+quick` | sched-p3-se-nvk-quick | hang after a DCLF tap error | | | | | |
| `native-vulkan+stall-walk` | sched-p3-se-nvk-walk | hang after the same tap error | | | | | |
| `native-vulkan+quick`, base build (stage `dir`, org_integration eeb630dd9, no EngineJobs) | sched-p3-se-base-nvk-quick | the same hang | | | | | |

- Every SE round matched; no EngineJobs mismatch in any SE run, the native ones included (the hook logged its install, 3
  RJI sites, 16 JobThreads, null callbacks).
- Both JobThread sites count on SE: the ThreadProc's (the inlined worker loop, SE only) and the worker loop's, which on SE
  only Wait's helping reaches (76,980 calls in the quick run: that is the helping waiter, much of it TES::CellAnimations'
  stalls, about 750 a round here too). **Submit's inline site counted 0 on both runtimes**: no list in these runs asks for
  no workers or is forced inline. Its hook is installed and byte-checked; no run exercised it.
- SE native fails in this lab with `frame tap error ... a Drawcall Limit Fix draw's inputs were incomplete ... frame buffer
  t98 (1 elements of 272 bytes) is not filled` about 1,700-2,100 frames in, then the hang. The base build without this
  branch fails the same way, so it is not this change: an SE native defect for the DCLF owner.
- The frame-job comparison does not run on SE (the stall probe's job thunks are AE only).
- SE's walk differs from AE's: UpdateParticles ran 0.5 million jobs (AE 17.5 million) and PathRequests none. The SE profile
  has a different mod list and the save's weather and place differ, so the per-list counts are not comparable across
  runtimes.

Cost: a few atomic increments per entry (Dev-Fast; not timed). Step one is a correctness check; frame rates were not
compared with a baseline.

## Decisions made by the agent (to confirm)

- **Rounds close at Clear, not at Finish.** Wait's Clear call and CallClear see the list done and still filled; a list
  neither waited for nor cleared is checked at its next Begin. Finish itself only jumps to Wait.
- **Hooks at Begin's two jumps, Submit's two calls, every RJI call site, the job call and the clears, not only at
  NotifyJobThreadForBegin.** The dispatch point alone cannot count jobs or sign-offs; the job call (RJI's one indirect call)
  is the only place every entry passes, inline or dispatched.
- **The job call becomes a call to a small stub with registered unwind data** (`RtlAddFunctionTable`), so crash logs still
  walk through jobs.
- **Only AE 1.6.1170 and SE 1.5.97 install the check;** other runtimes log a line and run without it (not Ghidra-checked,
  and a byte mismatch there would stop users for a diagnostic). Step two must decide the same for its dispatch hook.
- **The frame-job comparison runs at Main::Update's return, only while the serving thread is idle** (state 0, not
  processing). No check was skipped in these runs.
- **The engine's sign-up count is not checked at Clear** (the first run's false fatal); our count of workers at the round's
  version is.
- **The Havok-heavy case is the save's guard fight with combat on, then `killall`** (`ragdolls.toml` in this branch; the run
  passed its steps through `--set`, since runs take configs from the main checkout).
- **Correction to the plan:** `iMaxJobThreads = 0` does not stop Skyrim's jobs; it makes 32 JobThreads (JobThread init maps
  0, and anything over 32, to 32). The plan's reason for "never 0" is wrong; its conclusion (use 1) stands.
- **The observer sends BSThreadEvent start and stop through the engine's source with a stand-in BSThread**, after the
  0x32000 Havok pre-registration, instead of calling Havok directly, so plugins' sinks see TBB workers start too.
- Runs skipped: native D3D12 (no ORG, BasicRHI or device change) and the census configs (step one moves no work).

## Proposed decision-log entry

**28x. CPU scheduling phase 3, step one: Skyrim's job lists counted at dispatch** (`sched-p3.md`). Every phase 3 id is
checked in Ghidra on AE and SE (SE's Wait is 68009; SE's JobThread::ThreadProc inlines the worker loop, a third
RunJobsInternal call; SE makes 16 JobThreads, AE 8). `Scheduling::EngineJobs` counts each list round (Begin to Clear):
entries run, sign-offs, stalls, stale states. Each round must match the engine's claim cursor, entry count and signal
counts, and with the stall probe each frame-job thunk's calls must match the jobs the hook saw. Installed at plugin load in
every mode (not VR, AE 1.6.1170 and SE 1.5.97 only), bytes checked, fatal on a mismatch. d3d11, guest and native quick,
both stall walks and a ragdoll fight passed with no mismatch (up to 30.5 million jobs and 3,934 frame-job checks a run);
on SE 1.5.97, d3d11 quick and stall-walk passed with every round matched and both JobThread RJI sites counting (SE native
fails on a DCLF tap error that the base build shares).
The arena observer sets up the scrap heap and the Havok router (0x32000 stack, through BSThreadEvent) and is fatal on a
JobThread start callback. Step two's design (tasks per list, re-enqueue at syncs with a bound, Wait helps on its own list
then blocks on progress) is in the notes.

## Open items

- SE native fails with a DCLF tap error (frame buffer t98 not filled) on the base build too: for the DCLF owner.
- Submit's inline RJI site never ran in any run; step two's inline path stays the engine's.
- Six workers wake for every list whatever its size (sign-offs far above jobs); step two can size the task count by entries.
- The attribution of TES::CellAnimations' stalls to a helping waiter is inferred, not traced.
