# Part E: dual-source internal heap / DMA low-water investigation (read-only)

Flight-radar-7, source revision 0.1.6. The device under investigation runs 0.1.4, and the fetch code is identical in both (see §9).
Investigation date: 2026-10-08. **No production file, configuration, partition table or release was changed.** This was a read-only phase.

Evidence labels used throughout:
- **[SRC]**: verified in project or ESP-IDF 6.1 source.
- **[DEV]**: read from the running device, read-only.
- **[DOC]**: recorded earlier in the project docs; not re-measured.
- **[HOST]**: host-side estimate. Never device evidence.
- **[INF]**: inference from the items above.

---

## 1. Executive finding

**Causation has not been established.** The available evidence does not prove that enabling the second provider caused the low-water marks. It does make one mechanism the best-supported explanation: a recurring, traffic-dependent internal-RAM drain during adsb.lol JSON parsing. That mechanism is supported but unconfirmed.

**What is known (verified):**
1. Both minimums are ESP-IDF allocator values from `heap_caps_get_minimum_free_size()` [SRC].
   - Each is the **sum, over every matching heap region, of that region's own lowest-ever free bytes**.
   - The regions can reach their minimums at different moments, so the figure is not "free bytes at one instant".
   - Every term is ≥ 0, so a sum of 12 B means **every DMA-capable internal region individually fell to ≤ 12 B free** at some point. The internal sum of 16 B means **the non-DMA internal region(s) fell to ≤ 4 B**.
   - This is real near-exhaustion, not a reporting artefact.
2. **The thing that drained internal RAM used ordinary (non-DMA) allocations** [SRC + INF].
   - The non-DMA internal heap, RTC FAST (≤ 8 KB), is only offered to plain `malloc()` (internal first, ≤ 16 KB) **after** the DMA-capable DIRAM/DRAM heaps have failed the request.
   - Wi-Fi (caps 0x80c), AES (0x8) and SHA (0x808) allocations can never be placed there.
   - So the recorded Wi-Fi allocation failure is consistent with Wi-Fi being a **victim** of the drain, not its cause.
3. **The 32 KB `SPIRAM_MALLOC_RESERVE_INTERNAL` pool was not left intact** [SRC].
   - ESP-IDF registers it with DEFAULT caps at the lowest priority, and plain `malloc()` falls into it before trying PSRAM.
   - Its region is DMA-capable, so it is one of the terms in the 12 B DMA sum.
4. **There were at least two separate deep events about 70 s apart** [DEV + SRC].
   - The DMA minimum was first sampled at 17:10:55. The internal minimum was later lowered by 4 B at 17:12:05 while the DMA minimum stayed at 12 B.
   - The sampler reads both in the same pass, so the 17:12:05 drop happened in a non-DMA region during a later event. The one exception would be a drain in another task that was still in progress during the 17:10:55 sample.
5. **Both minimums happened about 12–13 minutes after a power-on boot (16:58:51).** The History flush (≈17:08:54, regular 600 s cadence) and the OpenSky token renewals (≈16:59, ≈17:28, …) do not line up with them. The first Seen flush after boot can only be placed between ≈17:09 and 17:16:35, so timing does not exclude it [DEV, derived in §5].
6. **The fetches are strictly sequential in one task (RadarTask).** Each HTTPS client is cleaned up before its JSON is parsed. Two TLS sessions never overlap [SRC].
7. **Parsing is a large internal-RAM consumer that dual-source operation adds.**
   - Both parsers use `cJSON_Parse`, and cJSON has no allocation hooks set, so every node and string goes through plain `malloc()` (internal first) and stays live until `cJSON_Delete` [SRC].
   - An adsb.lol aircraft object has about 3× the JSON members of an OpenSky state vector [SRC + HOST].
8. **Normalization and merging allocate nothing in internal RAM.** Results go to the static `gAircraft[]`; merge snapshots and visibility tables are in PSRAM [SRC].
9. **No new failed allocations occurred in the 35 minutes before 23:41:50** (still 74, at 4 aircraft, both providers polling) [DEV]. The 74 failures carry no timestamp on 0.1.4, so they cannot be placed in time.

**What is not known:**
- When adsb.lol was switched on. Neither NVS nor `/diag` records it.
- Which operation was running at each minimum.
- How large the adsb.lol responses were and how many aircraft they held at 17:10–17:12.
- When the 74 failures happened. Some may date from boot.
- Whether internal RAM drains on every busy-traffic adsb.lol poll or only rarely.
- Whether anything other than Wi-Fi frames was affected.

---

## 2. Metric definitions (Investigation A)

| Metric (`/diag`) | Source | Mask / storage | When | Meaning |
|---|---|---|---|---|
| Internal heap free / largest (now) | `heap_caps_get_free_size` / `heap_caps_get_largest_free_block` [SRC `web_diag.c` ~1113–1124] | `INTERNAL\|8BIT` | instantaneous, at page render | Sum of free bytes in all internal 8-bit heaps / largest single block in any of them |
| DMA-capable free / largest (now) | same APIs [SRC ~1125–1131] | `DMA\|INTERNAL` | at render | DMA-capable internal heaps only (subset of the row above) |
| Internal min-ever | `heap_caps_get_minimum_free_size` [SRC ~1115, IDF `heap_caps.c:306`] | `INTERNAL\|8BIT` | at render; the allocator updates it on **every** allocation in any task | **Σ over matching heaps of each heap's lowest-ever free bytes** (`multi_heap_minimum_free_size`). Not reset anywhere in the project (no `monitor_local_minimum` use) |
| DMA min-ever | same API [SRC ~1133] | `DMA\|INTERNAL` | same | same, DMA-capable heaps only |
| "Minimums and when they happened" | `DiagTelemetry_SampleHeaps` (same API and masks) [SRC `diag_telemetry.c:339–345`, `NoteHeap:245`] | static `s_heap[]` | **RadarTask only, once per loop pass**: after both providers' poll(s) **and** a 250 ms delay [SRC `main.c:2425–2440`] | Value: the allocator's own number at sampling time, so never missed. Stamp: the **sample** in which a lower value was first read. The event happened before that, by up to one RadarTask pass (both providers' fetch + parse, each request up to its 30 s timeout) plus 250 ms |
| Failed heap allocations / last | `heap_caps_register_failed_alloc_callback` → `FailedAllocHook` [SRC `expert_debug.c:120`, registered at 185] | DRAM counters | inside the allocator, on failure | Counts calls of `heap_caps_alloc_failed`: explicit-caps allocations that failed, and plain `malloc` only if **both** the internal and the PSRAM attempt fail. **Silent fallbacks from internal to PSRAM are not counted.** 0.1.4: size/caps/task, no time. 0.1.6: also uptime (§1 of the 0.1.6 notes) |

**Heap regions behind the masks** [SRC, IDF `esp32s3/memory_layout.c`, `esp_psram.c:647`, `heap_caps_base.c:142`]:
- **Both masks:** DIRAM (`MALLOC_DIRAM_BASE_CAPS`, priority 0), DRAM regions (priority 1), and the 32 KB reserve pool carved out at startup (DMA|INTERNAL at priority 1, DEFAULT at priority 2).
- **`INTERNAL|8BIT` only:** RTC FAST (≤ 8 KB, DEFAULT|INTERNAL at priority 2, **not DMA**).
- On the device the two "free (now)" rows differ by 11,016 B (76,879 − 65,863) [DEV]. The exact split of that non-DMA internal memory was not verified on the device.

**Allocation policy that matters** [SRC `heap_caps.c:107–134`]:
- `malloc(n)` with n ≤ 16,384 (`SPIRAM_MALLOC_ALWAYSINTERNAL`) tries `DEFAULT|INTERNAL` over every internal heap in priority order (DIRAM → DRAM → reserve pool / RTC FAST) and only then PSRAM.
- PSRAM fallback succeeds silently.
- `heap_caps_malloc_extmem_enable()` sets a single **global** threshold [SRC `heap_caps.c:99`]. It is not per task.

**Answers to A1–A6:**
1. All values come from ESP-IDF heap APIs. The custom parts are only the sampler's copy with its timestamp, and the failure counter.
2. The masks overlap: DMA|INTERNAL ⊂ INTERNAL|8BIT. 16 − 12 = 4 B is the summed minimum of the non-DMA internal heap(s).
3. The stamps are the **time of the RadarTask sample** that first saw a lower value. They are not the event time and not the page-render time. The values themselves are page-render reads of allocator state.
4. Yes. The allocator updates the minimums asynchronously from any task, and the sampler cannot miss a value, only its time.
5. 12–16 B is a genuine allocator figure. Because it is a sum of per-region minimums reached at possibly different times, it **understates** how little was free simultaneously. Even so, it shows each region individually came within a few bytes of exhaustion.
6. The 0.1.6 change does **not** affect the 0.1.4 evidence. 0.1.6 has +396 B of static DIRAM versus 0.1.4 (203,843 → 204,239 B, `idf.py size`), and `_heap_start` moved from 0x3fcb9cc0 to 0x3fcb9e20 = **352 B less internal heap** [SRC/build]. That is about 0.5 % of the ~77 KB free and does not change the mechanism; it slightly lowers headroom for the next test on 0.1.6.

---

## 3. Source call chain: activation → fetch → parse → merge → cleanup

```
WebUI Setup POST "/"  (httpd task)                        webserver.c RadarSetupHandler:164
  body: char body[769] on the httpd stack (no heap)
  └─ AircraftProvider_SetIntervalSeconds(p, …)            aircraft_provider.c:208   NVS write if changed
  └─ AircraftProvider_SetEnabledMask(mask)                aircraft_provider.c:174   (called at webserver.c:486)
       ProviderMerge_Forget(disabled ones); enabledMask = mask
       SaveU32(ENABLED_KEY), SaveU32(PROVIDER_KEY)          NVS open/set/commit (small transient internal)
       ── nothing provider-specific is initialised here: adsb.lol's 32 KB response buffer was
          allocated in PSRAM at boot whether or not it was enabled (AircraftProvider_Init:260 → AdsbLol_Init:84)

RadarTask (xTaskCreate main.c:2890, stack 12288, prio 5)   radar_update_timer_cb main.c:2425
  loop:
   for p in {OpenSky, adsb.lol}: PollProviderIfDue(p)       main.c:2365
      newly enabled → everPolled=false → polled on the very next 250 ms slice
      effective interval = max(provider, day/night, quiet-traffic)   main.c:1504
      first fetch of the boot only: BootWarmup_NetCurrentTask(); AdvDiag_HeapCheckpoint("CP3")
      AircraftProvider_GetAircraftJsonFor(p)                aircraft_provider.c:343   (telemetry t0 → OpEnd)
        ├─ OpenSky_GetAircraftJson                          opensky_client.c:713
        │    EnsureToken → RequestToken → RequestTokenImpl  :665/:657/:508   (when the token has expired, ~29 min)
        │       esp_http_client_init (no PSRAM window)       :550   → perform → cleanup (:582/:593/:600/:604)
        │       cJSON_Parse(token JSON) → strncpy → cJSON_Delete   :611–645  (after cleanup)
        │    extmem(2047) → esp_http_client_init → extmem(16384)  :793–796
        │    if authenticated: extmem(1522) → set_header(Authorization) → extmem(16384)  :817–819
        │    perform → status → cleanup (:850 on error, :864)   → response in 64 KB PSRAM buffer
        └─ AdsbLol_GetAircraftJson                          adsblol_client.c:131
             esp_http_client_init (no PSRAM window)          :173  → perform :182 → cleanup :188/:193
             response in 32 KB PSRAM buffer (bounded; overflow → ESP_FAIL in the event handler :115)
      AircraftProvider_ParseAircraftFor(p, json)            aircraft_provider.c:373
        VisPolicy_BeginPoll                                  visibility_policy.c:219
        ├─ OpenSky_ParseAircraft  cJSON_Parse … cJSON_Delete opensky_client.c:178–425
        └─ AdsbLol_ParseAircraft  cJSON_Parse … cJSON_Delete adsblol_client.c:215–426
             entries copied into static gAircraft[] (36,000 B .bss); VisPolicy_Admit:253 (no alloc)
        ProviderMerge_Store (PSRAM snapshot, allocated once per provider)   provider_merge.c:21
        ProviderMerge_Build (no alloc)                        provider_merge.c:143
        VisPolicy_EndPollFrom (PSRAM tables, allocated once)  visibility_policy.c:405
      OnSuccessfulPoll                                       main.c:2278
        SeenAircraft_ObservePoll (table full at 3000, already in PSRAM)
        HistoryManager_Observe (+TfHistory_Lookup on first sighting: FATFS over SPI SD)
        IdleMaint; LVGL redraw under lvgl_port_lock (LVGL pool in PSRAM)
   vTaskDelay(250 ms) → DiagTelemetry_Tick (heap min sample) → stack sample → Seen/History flush if due
```

---

## 4. HTTPS allocation comparison

| | OpenSky token | OpenSky aircraft | adsb.lol |
|---|---|---|---|
| Init site | `opensky_client.c:550` | `:794` | `adsblol_client.c:173` |
| Config RX / TX buffers | 2048 / 1024 | 2048 / **4096** | 2048 / 1024 |
| Buffer allocation | `malloc(buffer_size_tx/rx)` [IDF `esp_http_client.c:1016–1017`] | same | same |
| PSRAM window | **none**: RX and TX internal-first | **2047** around init: both buffers (> 2047) go PSRAM-first | **none**: RX and TX internal-first |
| Restored on every exit | n/a | **Yes.** The restore is the next statement after init, unconditional, before the NULL check (`:796`), so nothing returns between enable and restore | n/a |
| Header copy | small (Content-Type); POST body on the stack (`char postBody[512]`) | `Authorization` ~1523 B copy inside a **1522** window (`:817–819`), restored unconditionally | `user_agent` (small) |
| Other allocations | client struct, parser, header lists, URL parts, transport + esp-tls struct (plain `malloc`, internal-first). TLS records and context in PSRAM (`MBEDTLS_EXTERNAL_MEM_ALLOC=y`, IN 16384 / OUT 4096). AES bounce buffers, Wi-Fi TX/RX and SHA must be **internal DMA**. lwIP uses plain `malloc` with PSRAM fallback (`lwipopts.h:1747`, TRY_ALLOCATE off) | same | same |
| Response storage | shared 64 KB PSRAM buffer | 64 KB PSRAM | 32 KB PSRAM |
| Cleanup | before parse; on every error path (`:582/:593/:600/:604`) | `:850` (error), `:864` | `:188` (error), `:193` |
| Parse (internal-first, all live until Delete) | small token JSON (~1.5 KB JWT string) | ~1 KB heap per aircraft [HOST] | ~3 KB heap per aircraft [HOST] |
| Existing instrumentation | heap log, OAuth checkpoints A–D, alloc trace, PCB trace (Advanced) | heap log, HDIAG, ACTRACE (Expert) | **none** |
| Lingering after cleanup | the closing TCP PCB stays allocated in TIME_WAIT for 2×MSL = 120 s (`LWIP_TCP_MSL=60000`, `MEMP_MEM_MALLOC=1`, internal-first) [SRC]; size and count were not measured | same | same |

**[HOST] cJSON demand estimate** (`evidence/host_estimate_cjson/`): the firmware's cJSON 1.7.19 parsing **synthetic** responses with a counting allocator, converted to 40-byte device nodes plus ~6 B TLSF overhead per block. Field mixes are modelled on the parsers' field lists; they are not real captures.

| Aircraft | OpenSky JSON → est. heap | adsb.lol JSON → est. heap |
|---|---|---|
| 5 | 0.8 KB → ~5 KB | 3.4 KB → ~17 KB |
| 20 | 3.0 KB → ~20 KB | 12.7 KB → ~63 KB |
| 35 | 5.2 KB → ~35 KB | 22.1 KB → ~110 KB |

All of it is in blocks of 64 B or less, i.e. internal-first.

For comparison:
- Internal free now: ~77 KB [DEV]. Documented healthy OpenSky-only DMA min-ever: ~32 KB [DOC].
- The 32 KB adsb.lol buffer cap allows responses of roughly 50 synthetic aircraft.

These figures show an order of magnitude only; a real response may differ substantially.

---

## 5. Evidence matrix (Investigation C)

| # | Explanation | Supporting | Contradicting / limiting | Classification |
|---|---|---|---|---|
| 1 | Peak while **enabling** the second provider | The user's account: the first-ever dual enable coincided with the observation | The transition only writes NVS and flips a mask. The httpd body is on the stack; nothing is initialised; first-use allocations (merge snapshot, visibility counts) are PSRAM. That is far too little to drain ~77 KB. The first adsb.lol poll follows within one 250 ms slice, so the two cannot be separated in time | **Ruled out as the consumer** (source). It cannot be separated from #2 by timing |
| 2a | Peak during the **first adsb.lol request** | It is an adsb.lol fetch + parse (see #3, #5) | Source shows nothing that makes the first poll heavier than later ones | **Supported but unconfirmed**, only as an instance of #3/#5 |
| 2b | Peak during the **OpenSky token** request | Internal-first buffers, no PSRAM window | Runs about every 29 min in single-source too, where the documented DMA min was ~32 KB [DOC]. Token times derived from `/diag` (16:59 + n×~29 min) do not fall near 17:10/17:12 | **Plausible but unsupported** |
| 3 | **Recurring** dual-source fetches | ≥ 2 distinct deep events 70 s apart (§1.4). 74 failures over 6 h. No new failures in the last 35 min at 4 aircraft, consistent with traffic-dependent load. adsb.lol polls every 20–45 s here [DEV config] | No per-event timestamps on 0.1.4. Minimums at the floor cannot show repeats | **Supported but unconfirmed** |
| 4 | TLS/HTTP allocations that cannot use PSRAM | Fact: adsb.lol and token clients keep RX 2048 + TX 1024 + structs internal-first. AES/Wi-Fi must be internal DMA | A few KB; sessions are closed before the parse; the drained RTC FAST region cannot hold DMA-only requests | **Plausible but unsupported** as the main cause; possible small contributor |
| 5 | **JSON parse** (cJSON) | No cJSON hooks → plain `malloc` internal-first, thousands of ≤ 64 B blocks live together [SRC]. ~3× more per aircraft for adsb.lol [HOST]. A non-DMA region drained → the consumer used plain malloc after DIRAM was full [SRC+INF]. The PSRAM min-ever (17:13:30) is 48.5 KB below the current free, consistent with spill-over (also consistent with a TLS session) | Real response sizes and aircraft counts at 17:10 are unknown. The host figures are synthetic | **Supported but unconfirmed** |
| 5b | Normalization / merge | — | `gAircraft[]` is static; snapshots and tables are in PSRAM; `ProviderMerge_Build` and `VisPolicy_Admit` allocate nothing | **Ruled out** (source) |
| 6 | Fragmentation | DMA largest 31.7 KB of 65.9 KB free (some fragmentation exists) | A minimum-free of 12–16 B counts bytes, not contiguity. A 124-B request failing means exhaustion | **Ruled out** for the recorded minimums |
| 7 | Sampling makes the event look later | Stamps are first-sample times (§2) | Affects timing only, never the values | **Confirmed as a reporting property**; not a cause |
| 8 | Unrelated operation near the timestamps | WebUI activity at that time (e.g. the Setup save) is possible and unrecorded. The first Seen flush after boot falls somewhere in ≈17:09–17:16:35 (39 runs, each ≥ 600 s apart) | History flush (regular 600 s cadence → ≈17:08:54, 17:18:54) and token renewals (≈29.4 min apart from ≈16:59) would have been stamped within one RadarTask pass; both are ≥ 2 min away. Seen flush: measured worst internal use before/after ≤ 12 B; the last flush's mid-write minimum was 81,835 B | History flush, token: **unsupported, contradicted by derived timing**. Seen flush, WebUI, other traffic: **plausible but unsupported** |
| 9 | +380 B static RAM in 0.1.6 | — | The device ran 0.1.4 (image size 2,236,224 B matches the 0.1.4 build) | **Ruled out** for this event; 352 B less heap on 0.1.6 |
| 10 | Two providers' TLS sessions overlapping | — | Single task, sequential, each client cleaned up before return | **Ruled out** (source) |

---

## 6. Risk assessment (Investigation E)

**While internal RAM is drained, the following allocations fail [SRC]:**
- Wi-Fi driver buffers (0x80c).
- AES DMA bounce buffers (TLS errors if a session is active).
- SHA, SPI-SD DMA bounce buffers.
- New FreeRTOS objects and task stacks.

Plain `malloc` users (lwIP, cJSON, httpd) fall back to PSRAM. RadarTask's own TLS and SD operations do not overlap its own parse; Wi-Fi, tcpip, httpd and esp_timer run concurrently.

**Observed so far [DEV]:**
- 74 failures since boot, the last in the Wi-Fi task.
- No reboot (uptime 6 h 42 m, power-on reset), no TF errors.
- 2 provider-refresh failures, both after 22:19. They were not shown to be memory-related.

**Not shown either way:** dropped Wi-Fi frames, retransmissions, disconnects, slow WebUI responses during the windows.

**Counter limits:**
- It does not count internal→PSRAM fallbacks, so it understates pressure.
- It does not record which task or allocation drained memory, only the victim.
- 0.1.4 has no failure times.

**Sampling limits:** the minimum values are never missed. Event times are only known to within one RadarTask pass (seconds, up to about a minute when requests time out).

**Practical risk:** genuine intermittent loss of Wi-Fi buffer allocations under load is evidenced. Instability beyond that (failed TLS handshakes, Wi-Fi drop, a crash from an assert in a driver) is **not** evidenced, but cannot be excluded while internal RAM is periodically drained to ≈ 0.

**Evidence needed to call dual-source safe:**
- Per-phase internal and DMA minima per provider under peak traffic, over several hours: no drained window, a DMA minimum comfortably above the ~1.6 KB AES and Wi-Fi needs.
- Zero failed allocations with timestamps.
- No Wi-Fi disconnects.
- Repeatable across OpenSky-only, adsb.lol-only and both.

---

## 7. Instrumentation proposal (smallest first; nothing implemented)

**Step 0, no code changes; needs the physical CrowPanel:** flash the already-built 0.1.6, which records the last-failure time and has per-provider fetch rows.
- Run three configurations, each from a fresh boot at comparable busy traffic (e.g. weekday 17:00–19:00), with the same radius and intervals, for ≥ 1 h: OpenSky only / adsb.lol only / both.
- Record `/diag` every ~10 min: min-evers, failed count + last time vs each provider's last-run stamp, max aircraft.
- Optionally capture USB serial with Provider diagnostics = NORMAL, which logs each response's byte count and parse counts.
- Purpose: separates "adsb.lol parse volume" from "two providers together" and checks whether failures line up with adsb.lol polls.

**Step 1, existing Expert Debug (reboot to apply):** FAILED_ALLOC lines with backtraces, `largest_for_caps`, `dma_free` and `dma_largest` for the first 32 failures. This identifies the victims and the state at each failure. It does not identify the drainer.

**Step 2, temporary diagnostic build (not for release):**
- **Phase window:** in `PollProviderIfDue`, per provider, around the fetch (`GetAircraftJsonFor`), the parse (`ParseAircraftFor`) and post-processing (`OnSuccessfulPoll`).
  - Read `heap_caps_get_free_size` (internal, DMA) before and after.
  - Read the window's own minimum with `heap_caps_monitor_local_minimum_free_size_start/stop` (ESP-IDF 6.1). This makes one allocation of about 4 B per heap on first use. On stop the true lifetime minimum is restored [SRC `heap_caps.c:331–383`]. While a window is open, `/diag`'s min-ever rows show the window value; this would be documented.
- **Phase tag:** a static `volatile uint8_t` phase id that `FailedAllocHook` copies into the failure record, so each failure is attributed to a phase.
- **Enable stamp:** the uptime of the last `SetEnabledMask` change, so the transition can be placed in time.
- **Parse volume:** `cJSON_InitHooks` with wrappers that only call `malloc`/`free` and count bytes and blocks. Placement is unchanged.
- **Response size and raw aircraft count** per provider.
- **Storage:** one fixed table of about 2 × 3 × 32 B, allocated once in PSRAM (`heap_caps_calloc`, SPIRAM). Internal RAM changes by only the phase byte. Nothing is allocated in the hot path. Results shown on `/diag`.

**Step 3, host replay [HOST]:** save a real adsb.lol response at a busy time from a PC (`https://api.adsb.lol/v2/point/<lat>/<lon>/13`) and run the counting harness on it. This turns the synthetic estimate into a demand figure for that real payload. It is still not device evidence.

---

## 8. Recommended next steps

**Diagnostic (ordered by evidence value per cost):**
1. Step 0 A/B/C on 0.1.6 (no code).
2. If inconclusive: Step 1 (Expert Debug) during the "both" run.
3. Step 2 diagnostic build, only with your approval.
4. Step 3 host replay in parallel. It needs a saved real response.

**Potential production fixes (described only; each needs separate approval after the evidence above):**

**F1 (only if Step 0/2 confirm the parse phase): route cJSON allocations to PSRAM-first with internal fallback.**
- Change: call `cJSON_InitHooks` once at start-up (e.g. `main.c` `app_main` before `AircraftProvider_Init`) with `heap_caps_malloc_prefer(size, 2, SPIRAM|8BIT, DEFAULT|INTERNAL)`.
- Basis: §5 #5.
- Effect: removes the per-poll internal demand (estimated ~3 KB per adsb.lol aircraft, ~1 KB per OpenSky aircraft); the same amount moves to PSRAM transiently; internal static 0 B; flash +~100 B; parsing slower (to be measured).
- Scope: it affects every cJSON user (token, config import). All of that data is CPU-only, so this is consistent with the memory rules.
- Failure paths: unchanged. Parse failure keeps the previous list.
- Tests: host test that the hooks route via PSRAM-first; device A/B.
- Rollback: remove the one call.

**F2 (lower value; only if fetch-phase minima show it):** apply the existing 2047 window to the adsb.lol and token `esp_http_client_init` calls, as already done for OpenSky. This saves ~2 KB per request. The window is global across tasks for its duration.

**Not recommended:** any change to `ALWAYSINTERNAL`, the reserve pool, `SPIRAM_TRY_ALLOCATE_WIFI_LWIP`, Wi-Fi/lwIP/TLS buffers or stacks (forbidden, and not indicated by the evidence).

---

## 9. Files inspected

**Project, v0.1.6 working tree.** It is byte-identical to the checkpoint (34/34 files) and to the user's repository: the combined SHA-256 of `src/main/*.[ch]` + `sdkconfig*` + `partitions.csv` + `VERSION` matches, and so do `run.sh`, `diag_harness.c`, `README.md` and `PROJECT_STATE_COMPACT.md`. The fetch, parse, merge, sampling, Wi-Fi/TLS and config sources are unchanged between 0.1.4 (device) and 0.1.6: `opensky_client.c`, `adsblol_client.c`, `provider_merge.c`, `visibility_policy.c`, `boot_warmup.c`, `adv_diag.c`, `seen_aircraft.c`, `tf_history.c`, `webserver.c`, `lvgl_port.c` and `sdkconfig` are identical. `main.c` differs only in the clock fragment; `aircraft_provider.c` and `diag_telemetry.c` only in telemetry.

- `src/main/aircraft_provider.c`: `SetEnabledMask` 174, `SetIntervalSeconds` 208, `Init` 260, `GetAircraftJsonFor` 343, `ParseAircraftFor` 373.
- `src/main/main.c`: `GetEffectivePollIntervalSecondsFor` 1504, `OnSuccessfulPoll` 2278, `PollProviderIfDue` 2365, `radar_update_timer_cb` 2425, `AircraftProvider_Init` call 2680, `xTaskCreate` 2890/2898.
- `src/main/opensky_client.c`: `LogHttpMemory` 95, `OpenSky_ParseAircraft` 178, `HttpEventHandler` 433, `RequestTokenImpl` 508, `EnsureToken` 665, `OpenSky_Init` 679, `OpenSky_GetAircraftJson` 713 (windows 793–796, 817–819).
- `src/main/adsblol_client.c`: `AdsbLol_Init` 84, `HttpEventHandler` 110, `AdsbLol_GetAircraftJson` 131, `AdsbLol_ParseAircraft` 215.
- `src/main/provider_merge.c` (`Store` 21, `Build` 143); `src/main/visibility_policy.c` (`BeginPoll` 219, `Admit` 253, `EndPollFrom` 405).
- `src/main/webserver.c` `RadarSetupHandler` 164 (provider save at 485–486).
- `src/main/diag_telemetry.c` (`NoteHeap` 245, `SampleHeaps` 339, `Tick` 357); `src/main/web_diag.c` (`FailedAllocText` 139, `MinTimingSection` 740, RAM rows 1110–1160).
- `src/main/expert_debug.c` (`FailedAllocHook` 120, `LoadAtBoot` 185); `src/main/adv_diag.h`; `src/main/history_manager.c` 251–290; `src/main/seen_aircraft.c` 150–180.
- `src/sdkconfig`: SPIRAM_*, MBEDTLS_*, LWIP_*, ESP_WIFI_*, FATFS_*, FR_ALLOC_TRACE=y, RTC_FAST_MEM_AS_HEAP=y.

**ESP-IDF 6.1:**
- `heap/heap_caps.c` 99–134, 294–316, 325–383.
- `heap/heap_caps_base.c` 142–.
- `heap/port/esp32s3/memory_layout.c`.
- `esp_psram/system_layer/esp_psram.c` 647–675 and its Kconfig.
- `esp_http_client/esp_http_client.c` 354–390, 873–884, 1016–1017.
- `lwip/port/include/lwipopts.h` 98–105, 1744–1748.
- `esp_timer`.
- cJSON 1.7.19 (`managed_components/espressif__cjson`).

**Evidence:**
- `diag_snapshot_0.1.4_2026-10-08_2306.txt` (checkpoint).
- **New, read-only:** `diag_snapshot_0.1.4_2026-10-08_2341.txt` and `setup_provider_config_2026-10-08_2342.txt`. Both providers are enabled; OpenSky 25 s, adsb.lol 5 s, day 20 s, night 30 s, quiet 45 s below 10 aircraft; range 25 km.
- `host_estimate_cjson/` (host estimate, labelled).
- **No serial logs exist for this boot**: Advanced and Expert Debug were OFF.

**Discrepancies found:**
1. **My 0.1.6 report gave the image size as 2,240,960 B; that is a hex-conversion error.** `0x222DC0` = **2,239,936 B** (the `.bin` file size). Headroom 381,504 B was correct. The increase over 0.1.5 is +2,528 B, not +3,552 B. `PROJECT_STATE.md` and `PROJECT_STATE_COMPACT.md` in 0.1.6 carry the wrong figure. They were not edited in this read-only phase; the fix is proposed for the next approved scope.
2. The repository's last commit predates 0.1.4. The 0.1.4–0.1.6 changes are uncommitted in the working tree (informational).
3. "Running stably for about two hours" cannot have been this boot (power-on at 16:58:51; minimums at T+12–13 min). The stable period was presumably an earlier boot.

## 10. Files changed

**None.** No production source, configuration, partition, threshold, test or release file was changed. `src/VERSION` is still `0.1.6` and the 0.1.6 ZIP and checkpoint were not modified. The new artefacts are only this report and the evidence files listed above, outside the repository.
