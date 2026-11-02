# Diagnostics export and persistent console logging: investigation and plan (read-only)

Flight-radar-7, source revision **0.1.6**. The repository is byte-identical to the working tree (combined SHA-256 of `src/main/*.[ch]`, `sdkconfig*`, `partitions.csv` and `VERSION` matches). Date: 2026-10-09.

**Nothing was changed, built or packaged.** The labels below mean:
- **[SRC]** verified in project or ESP-IDF 6.1 source
- **[CFG]** read from `sdkconfig`
- **[DEV]** read from the device (earlier, read-only)
- **[EST]** an estimate, not measured

---

## 1. Current architecture

### 1.1 How `/diag` is generated [SRC]

- **Routes.** `WebDiag_Register` (`web_diag.c:1404`) registers 3 routes:
  - `GET /diag` → `DiagPage` (1022)
  - `POST /diag/advanced` → `AdvancedPost` (352: Debugging, Advanced and Expert switches)
  - `POST /diag/tf` → `TfActionPost` (951: flush, self-test, unmount, reinit, reboot)
- **Handler budget.** The httpd uses **35 of 36** `max_uri_handlers` (`webserver.c:1331`, 35 `.uri` entries). Stack is 16,384 B. There is a single httpd task, so handlers run one at a time.
- **No separate data layer.** The page has no report or model layer. Every metric is read inline and written straight into HTML through three file-local helpers:
  - `Send` (45)
  - `SendFormat` (50, 512-B stack buffer)
  - `Row` (159: `<tr><td>label</td><td>value</td><td class='ev'>evidence</td></tr>`)
- **Sections.** `TfSection` 480, `MinTimingSection` 740, `NorthRefSection` 782, `OpsSection` 838, RAM rows ~1110, etc. They are grouped by `GroupOpen`/`GroupClose` (`<details>`). The page head comes from `WebStyle_SendHead`.
  - Exactly 3 call sites in the file call `httpd_resp_send_chunk` directly.
- **Read-only.** Rendering only calls getters: `heap_caps_*`, `DiagTelemetry_Get*`, `TfHistory_GetStats/GetInitInfo/...`, `SeenAircraft_GetPersistStats`, `nvs_get_stats`, cached image metadata, and `AdvDiag_GetDmaFreeBlocks` (a brief heap walk, Advanced mode only). No counter is reset and no background work starts.
  - The only side effect is that the request lowers the httpd task's own stack high-water mark, which the page reports.
- **Not an atomic snapshot.** Values are read section by section while the page streams; a full page is ~27 KB of HTML in the host harness and somewhat more on the device.
- **Existing download pattern to reuse.** `web_seen.c:412` `SeenExport` sets `text/csv` and a `Content-Disposition` header, batches through a 1 KB buffer, and never holds the storage lock while sending.

### 1.2 Logging backend [SRC/CFG]

- **Configuration.** `CONFIG_LOG_VERSION_1=y`, `LOG_DEFAULT_LEVEL=3` and `LOG_MAXIMUM_LEVEL=3` (INFO). DEBUG and VERBOSE are compiled out. No colors. The timestamp source is RTOS ticks. Console is UART0 at 115200 plus a secondary USB-Serial-JTAG. `LOG_IN_IRAM=y`.
- **The one hook point.** In log v1, every `ESP_LOGx` from the app and from ESP-IDF components runs `esp_log_va` → `esp_log_vprint_func(format,args)` (`log/src/log.c:42`). The default is `vprintf`, which writes to stdout and from there to both consoles.
  - `esp_log_set_vprintf()` (`log/src/os/log_write.c:19`) swaps that function atomically.
  - The format string already contains the level letter and the millisecond timestamp, e.g. `I (12345) TAG: …`.
- **Usage in the app.** It has **243 `ESP_LOGx` call sites** and installs **no custom hook today**. `DiagTelemetry` events (`DIAGT`) also go through `ESP_LOGI` (`diag_telemetry.c:71–74`).
- **Output a vprintf hook can never see:**
  - `esp_rom_printf`, including Expert Debug **FAILED_ALLOC** lines (`expert_debug.c`, 17 sites), `ESP_EARLY_LOG*` and `ESP_DRAM_LOG*`.
  - The bootloader, and startup output before the hook is installed.
  - Panic and abort output. Core dump is disabled [CFG].
  - LVGL warnings, which use `printf` directly (`LV_LOG_PRINTF=y`, level WARN).
  - Any direct `printf`. None found in `main/` apart from `fprintf` to CSV files.

### 1.3 TF card ownership and locking [SRC]

- **Mount.** `tf_history.c` `MountTfCard` (339) mounts SDSPI at `/sdcard` with these settings:
  - `max_files=6`
  - 16 KB allocation unit
  - `max_transfer_sz=512`: one permanent internal DMA bounce buffer, deliberately small
  - `CONFIG_FATFS_LFN_NONE=y`, so **only 8.3 file names**
  - 4096-B sector buffers, `PER_FILE_CACHE` and `ALLOC_PREFER_EXTRAM` (the file cache goes to PSRAM)
  - `FS_LOCK=0`
  - FATFS volume mutex timeout 10 s
- **One lock.** A **recursive static mutex `s_lock`** (`tf_history.c:117–129`) serializes everything. Timeouts are:
  - radar `Lookup/Upsert/Rebuild`: forever
  - `Init`: forever
  - `/diag` self-test, unmount and reinit: 3 s (`TF_LOCK_DIAG_MS`)
  - `/history` browsing: 1 s (`TF_LOCK_BROWSE_MS`)
- **Unmount and reinit** take the lock, so no TF operation is ever in flight underneath them (`TfHistory_Unmount` 1830, `Reinit` 1883).
- **Who touches the card:**
  - RadarTask: `HistoryManager_Observe/FlushIfDue` and idle maintenance
  - httpd: `/history` browse, `/diag/tf` actions, reboot flush
  - `app_main`: `TfHistory_Init`
- **Files.** History lives only in `/sdcard/history/`: buckets, `indexv2.dat`, legacy `index.dat` and `_SELFTST.TMP`. There is no other owner of card files today.
- **Card state on the device [DEV].** FAT32, 64 GB, 5.7 MB used.

### 1.4 Resources

- **Settings storage [DEV/CFG].** NVS is 24 KB, with 319 of 756 entries used.
- **Flash headroom [measured build].** 0.1.6 app image is 2,239,936 B, leaving 381,504 B free.
- **Internal RAM [DEV, 0.1.4].** About 77 KB free, but the DMA min-ever is 12 B (Part E, still open).
- **PSRAM [DEV].** About 3.26 MB free.
- **Other task stacks [CFG].** Small tasks that log include sys_evt 2304, timer service 2048, IPC 1280 and esp_timer 3584.

---

## 2. Feature A: export the `/diag` report

**Design: one renderer, three outputs, no duplicated metric code.**

- Route `Send` / `SendFormat` / `Row` through one internal `DiagOut(req, buf, len)`.
  - A file-static `s_outFmt` (HTML / TEXT / JSON) is safe because httpd runs handlers one at a time in one task.
  - HTML passes through unchanged; the page bytes stay identical.
  - **TEXT and JSON go through a small streaming HTML-to-structure filter.** A character state machine keeps no buffers beyond one 512-B line or cell.
- **Text filter rules:**
  - Each `<summary>` becomes `== Group ==` and each `<h3>` becomes `--- Section ---`.
  - In each `<tr>`, cells are joined with ` | `; `<p class='ev'>` notes are kept as text.
  - Content of `<script>`, `<style>`, `<form>` and `<button>` is dropped (UI controls only).
  - A fixed entity table covers `&rarr; &deg; &amp; &lt; &gt; &mdash; &middot; &#39;`.
  - Labels, values with their units, timestamps exactly as shown, and evidence texts are all preserved.
- **JSON:**
  - `"rows"`: every table row as `{group, section, header:[…], cells:[…]}`, as strings from the same filter. This is lossless with respect to the page.
  - `"metrics"`: a typed core block with numbers, no unit text, and uptime and UTC seconds. It is built by calling the **same getters** the page uses, no new calculations:
    - heap internal / DMA / PSRAM: free, largest, min_ever
    - failed allocations: count, last size/caps/task, last-failure uptime
    - minimum stamps
    - recurring operations
    - TF stats
  - A metric that is unavailable is emitted as `null` with a `"reason"`; it is never set to 0.
- **Snapshot header.** Firmware version, uptime, UTC or "not synced", reset reason, and export format version are captured **once at the start**. A note states that the sections are read in sequence (not atomic). The heap minimums are monotonic, so reading them in sequence is harmless.
- **Truncation is detectable.** The last line is `END OF REPORT (complete)` (text) or `"complete": true` (JSON). HTTP status cannot change after streaming starts, so a missing trailer marks a truncated export. A failed send aborts the response as `/diag` does today.
- **HTTP.**
  - URLs: `GET /diag?fmt=txt` and `GET /diag?fmt=json`, so **no new handler is needed**: `DiagPage` reads the query.
  - Headers: `Content-Type: text/plain; charset=utf-8` or `application/json`, `Cache-Control: no-store`, `Content-Disposition: attachment; filename="fr7-diag_<fw>_<YYYYMMDD-HHMMSS>.txt"`. The timestamp is local time, or `T<uptime>s` when the clock is not synced.
  - Two "Download report (.txt / .json)" links go at the top of `/diag`.
- **Side effects.** None beyond those of viewing `/diag`: the same getters, no counters touched, no task, no allocation (chunked, stack buffers only).
- **Staging.** Text first (smallest, covers "stop copy-pasting"), JSON second. Both reuse the filter.

---

## 3. Feature B: persistent console-log capture to the TF card

### 3.1 Capture: what and how

- **Setting.** NVS `diag`/`logcap` (u8), in the same namespace as Advanced and Expert, **read once at boot**. Recommended semantics:
  - *Enable* takes effect at the next boot, with a "Save and reboot now" button, like Expert Debug. This captures the boot from the start and keeps memory behaviour fixed per boot.
  - *Disable* stops immediately and is persisted.
- **Hook.** When the setting is on, `app_main` installs the vprintf hook right after `nvs_flash_init` (next to `AdvDiag_LoadAtBoot`, `main.c:2622`). When it is off, nothing is installed, so **zero overhead**. The hook does this, in order:
  1. Calls the **original** vprintf first with a `va_copy`, so serial output is unchanged on both consoles.
  2. Skips capture if: in an ISR (`xPortInIsrContext()`); the scheduler is not running; the caller is the writer task; or a per-task re-entry flag is set (a log from inside capture). These rules prevent recursive logging.
  3. Takes the capture mutex with a **2-tick timeout**. On timeout it counts `dropBusy` and goes no further.
  4. `vsnprintf` into a 256-B PSRAM scratch. Long lines are truncated and counted.
  5. Appends to a **32 KB PSRAM byte ring**. When the ring is full it **drops the new line** and counts `dropFull`, so the boot header and older context survive.
  6. Releases the mutex and gives a notification to the writer.
- **What it captures:**
  - Every `ESP_LOGx` at INFO and above from the app and ESP-IDF components (Wi-Fi, TLS, httpd, FATFS, …), from the hook installation onward.
  - Each line already carries its level letter and millisecond tick timestamp.
- **What it does not capture.** Everything listed in §1.2 that never reaches the hook.
  - Partly compensated: the writer polls `ExpertDebug_FailedAllocCount()` each cycle. When it changes, the writer emits a synthetic line with the delta, last size/caps/task and the 0.1.6 uptime stamp. FAILED_ALLOC is therefore summarized, never lost silently.
  - LVGL warnings could be added later through `lv_log_register_print_cb` (optional).
- **Stack in the logging task.** The hook runs `vsnprintf` **after** the original vprintf returns, not nested inside it. Peak stack is therefore about the existing vprintf depth plus a ~100 B frame. Risk remains for already-tight tasks; acceptance tests measure sys_evt and timer task stack high-water marks with capture on.
- **Heap.** No allocation in the hook path. Newlib may `malloc` small blocks when formatting `%f`, exactly as the existing vprintf already does, now twice per float log line. The capture buffers are PSRAM.

### 3.2 Writer (asynchronous, bounded)

- **Recommended: a dedicated writer task, `LogWr`.** Priority 2, between RadarPredict (1) and RadarTask (5); core 0; created only when capture is active.
  - Stack is 3,072–4,096 B, to be fixed from a measured high-water mark.
  - **The stack must be internal unless a PSRAM stack is proven safe for SDSPI + FATFS calls** (unresolved Q2). Expected internal cost is ~3.5–4.5 KB, only while enabled.
- **Alternative with no new internal RAM:** flush from RadarTask after each loop pass, which already owns TF writes.
  - Downside: nothing is flushed while RadarTask sits in a TLS request (up to ~30 s) or hangs.
  - At the estimated volume (§5) the 32 KB ring covers that gap.
- **Write cycle.** Wake on notification or every 2 s. Copy up to 4 KB out of the ring (mutex held only for the `memcpy`). Then:
  1. `TfHistory_StorageLock(500 ms)`: a **new thin wrapper over the existing `s_lock`**.
  2. Check that the card is mounted.
  3. `fopen("a")`, `fwrite`, `fclose`.
  4. Unlock.
  - If the lock times out, the data stays in the ring and is retried next cycle.
  - **Lock order:** ring mutex and TF lock are never held together, and the hook never takes the TF lock, so no deadlock is possible. The radar may wait at most one batch write (~tens of ms [EST]).
- **Session metadata in the file:**
  - Header on each file: `=== FR7LOG v1 boot=<n> seg=<s> fw=<ver> reset=<reason> up_ms=<t> utc=<t|unsynced> ===`
  - `=== MARK up_ms=… local=… utc=… ===` every 5 min and once when SNTP first syncs. This correlates the millisecond tick stamps with `/diag` uptime and local time.
  - `=== DROPPED n lines (full=a busy=b card=c) ===` whenever drops occurred.
- **Boot counter.** NVS `diag`/`logboot` (u32), incremented once per boot, only while capture is on.
- **Failure behaviour:**

| Condition | Behaviour |
|---|---|
| Card missing or not mounted at boot | Lines accumulate in the ring (boot logs kept). Status: "waiting for card". Ring full → new lines dropped and counted. No retry storm: the mount state is checked each cycle. |
| Unmounted from `/diag` | The writer holds no open file (append-close per batch) and is serialized by `s_lock`, so unmount waits ≤ 1 batch. Writing resumes after reinit with a DROPPED marker. |
| Card nearly full | Free space is checked every 64 writes via `f_getfree` under the lock. Below a floor (64 MB or 1 %, whichever is larger), stop writing; status "card full". **History is never affected and only log files are ever deleted.** |
| Write or open error | Count it, keep the last error (errno, FRESULT if available, time). Back off 60 s. The writer's own `ESP_LOG` goes only to serial (task check). |
| Reboot via WebUI or maintenance | `RebootFlush_BeforeRestart` gets a final bounded log flush (≤ 1 s) after the Seen and History flushes. |
| Panic or power loss | At most the unflushed ring (≤ 2 s typical) is lost. The next boot's header records the reset reason. |

---

## 4. Feature C: WebUI log management (inside `/diag`, Debugging group)

- **Handlers. No new URI handler is needed** (budget 35/36):
  - Page and listing: part of `GET /diag` (new "Console log capture" section)
  - Download: `GET /diag?log=<NAME>`
  - Enable/disable: `POST /diag/advanced mode=logcap`
  - Delete one / clear all: `POST /diag/tf act=logdel f=<NAME>` and `act=logclr confirm=DELETE`
- **Status rows:** saved and active state, active file, bytes written this boot, ring use and high-water, dropped counts (full / busy / card), write errors and last error, card free space.
- **Listing:** under the TF lock with a 1 s timeout, `opendir` + `stat`, at most 64 entries copied into a small array. The lock is released **before** rendering.
  - Columns: name, size, FAT modified time (correct only once the clock was synced when written; the boot number in the name is always valid).
  - "busy" if the lock times out.
- **Download:**
  - The file name is validated first.
  - The size is fixed at the start, so a file being appended downloads as a consistent prefix.
  - Loop: take the lock (1 s), `fopen`, `fseek`, read 4 KB into a PSRAM buffer, `fclose`, unlock, **send the chunk without the lock**.
  - Headers: `text/plain; charset=utf-8`, `Content-Disposition: attachment; filename="fr7-<NAME>"`.
  - A client disconnect ends the loop.
  - Single httpd task: other pages wait during a large download. Files are ≤ 1 MB.
- **Deletion: ownership boundary.**
  - Allowed only for paths built from the fixed directory plus a name that matches `^L[0-9]{7}\.LOG$`. No user path is ever concatenated; `/`, `..` and other names are rejected with 400.
  - The **active file is never deletable**: "rotate first", or the writer starts a new segment.
  - Clear-all deletes only matching names in that directory, never `history/`, Seen (SPIFFS) or anything else.
  - Both use a browser `confirm()` plus a server-side confirmation field, and both run under the TF lock.
- **Privacy note.** The WebUI has no authentication (none found in `webserver.c` / `web_wifi.c`). Logs can contain the Wi-Fi SSID (ESP-IDF's own "connected with …" line), the radar coordinates and URLs. The section should state this; see Q5.

---

## 5. Files, rotation and retention (proposal)

**8.3 names are required.**
- **Directory:** `/sdcard/FR7LOG/`, owned solely by the log subsystem.
- **File names:** `L` + 5-digit boot number + 2-digit segment + `.LOG`, e.g. `L0004201.LOG`. That gives 100 segments per boot and unique names for 99,999 boots before wrap (wrap handling tested).
- **Segment size:** 1 MiB; then the next segment.
- **Retention:** total ≤ 32 MiB and ≤ 64 files. The oldest (lowest boot/segment) is deleted first, never the active file. Free-space floor as in §3.2.

**TF write volume [EST].**
- At INFO level with the current configuration (OpenSky 25 s, adsb.lol 20–45 s), roughly 20–40 B/s ≈ 2–3.5 MB/day.
- 32 MiB therefore holds about 10–15 days.
- With Provider diagnostics at NORMAL or above, expect several times more.
- Writes are about one 0.5–4 KB append every 2 s.

| Resource | Estimate |
|---|---|
| Internal RAM, capture off | ~0 (a few hundred bytes of static state at most) |
| Internal RAM, capture on | ~0.3 KB static (counters, `StaticSemaphore`) + writer task stack/TCB ~3.5–4.5 KB (none with the RadarTask option) |
| PSRAM, capture on | 32 KB ring + 0.25 KB scratch; 4 KB download buffer per active download; FATFS per-file cache 4 KB while a file is open |
| Internal DMA | No new allocation. SD writes use the existing 512-B bounce buffer; no TLS or Wi-Fi changes |
| Flash | Export ~2–4 KB, capture ~5–7 KB, WebUI ~3 KB → ~10–15 KB of 381 KB headroom |
| NVS | 2 entries; one u32 write per boot while enabled |

---

## 6. Risks and mitigations

| Risk | Mitigation |
|---|---|
| Recursive logging (FATFS or the writer logs while writing) | Writer-task exclusion, re-entry flag, try-lock |
| Logging from an ISR or with the scheduler stopped | Skip capture (serial only) |
| Blocking high-priority loggers (Wi-Fi task at prio 23) | 2-tick mutex timeout; critical section is only `vsnprintf` + `memcpy` (~tens of µs [EST]); priority inheritance |
| Ring overflow during long card outages | Drop newest, count, write a DROPPED marker; boot header kept |
| Deadlock with TF history | Strict order: never hold the ring mutex and the TF lock together; the hook never touches the TF lock |
| Radar delayed by log writes | Batch ≤ 4 KB, append-close, lock ≤ 500 ms try; measure Upsert latency in a soak |
| Unmount or card removal mid-write | Serialized by `s_lock`; no file held open between batches; errors counted with back-off |
| Download blocks the WebUI | ≤ 1 MB files, 4 KB chunks, lock never held while sending |
| Deleting the wrong files | Fixed directory + strict name regex + active-file guard + confirmation |
| Stack overflow in small tasks | Sequential (not nested) formatting; high-water checks in tests |
| Interference with Part E heap measurements | Internal cost only with capture on and none in the hot path; still, **run Part E A/B baselines with capture off**, or note it was on |
| Privacy (unauthenticated LAN WebUI) | Warning text; optional future redaction (Q5) |

---

## 7. Implementation sequence (small, reviewable steps; each is its own version)

1. **Text export.** Output-format plumbing in `web_diag.c` plus the HTML-to-text filter; `?fmt=txt`; download link. Host test: render the existing `diag_harness` page to text and compare with the HTML rows.
2. **JSON export.** Filter JSON rows plus the typed `metrics` block; `?fmt=json`. Host test: valid JSON, types, `null` + reason, `complete:true`.
3. **Capture core, no file I/O.** NVS setting, hook, PSRAM ring, counters, status on `/diag`. Host tests: ring overflow, recursion guard, concurrency (TSAN), hook-off state.
4. **Writer.** Task (or RadarTask option), `TfHistory_StorageLock`, append/rotate/retention/free-space policy, headers, MARK, DROPPED, failed-alloc summary lines, reboot flush. Host tests: naming, rotation and retention policies on a temp directory; TF unavailable; write errors.
5. **WebUI management.** Listing, download, delete, clear-all. Host tests: name validation (traversal, wrong pattern, active file), chunked download of a growing file, lock released between chunks.
6. **Device soak and documentation.** `PROJECT_STATE_COMPACT.md`, `README.md`, `PROJECT_STATE.md`; version bump per the packaging rules.

---

## 8. Acceptance tests (expected results)

**Feature A**

| # | Test | Expected |
|---|---|---|
| A1 | Download txt and json on the device | Every `/diag` row is present; firmware, uptime and time are present; trailer present; JSON parses |
| A2 | Unsynced clock | Times show `T+…s (clock not synced)` / `utc:null` |
| A3 | Export twice | No counter changes except the uptime-based ones |

**Feature B**

| # | Test | Expected |
|---|---|---|
| B1 | Capture off | No hook installed (status "off"); serial unchanged; internal free unchanged versus 0.1.6 |
| B2 | Enable + reboot | New `L<boot>01.LOG` with header; lines match serial (sampled diff) |
| B3 | 5-min MARK and SNTP MARK | Present |
| B4 | Several reboots | Distinct boot numbers; counter increments; segment rotates at 1 MiB; retention at 32 MiB / 64 files deletes only the oldest log files |
| B5 | No card at boot | Status "waiting for card", ring fills, then drops are counted; no errors spam |
| B6 | Unmount, then reinit from `/diag` | Writing pauses, resumes, DROPPED marker if applicable; history unaffected |
| B7 | Card nearly full (small test card) | Logging stops at the floor; history writes continue |
| B8 | Write error (read-only card or fault injection on host) | Counted; back-off; no recursion |
| B9 | Concurrency soak (history flushes + `/history` browsing + log download + adsb.lol polling) | No deadlock; radar Upsert latency within +X ms (to be measured) |
| B10 | Stack high-water marks with capture on (sys_evt, timer, esp_timer, httpd, LogWr) | Above agreed minimums |
| B11 | Memory-pressure soak, ≥ 6 h dual-source, capture on versus off | Internal/DMA min-ever and failed-allocation count compared and reported; no new failures attributable to capture |

**Feature C**

| # | Test | Expected |
|---|---|---|
| C1 | Download during active writing | Consistent prefix |
| C2 | Delete with a bad name or the active file | 400 / refused; nothing deleted |
| C3 | Clear-all | Only `FR7LOG/L*.LOG` removed; `history/`, `indexv2.dat` and SPIFFS untouched (verify by listing before and after) |

---

## 9. Unresolved questions (not answerable from the repository)

- **Q1.** Enable semantics: next boot (recommended) or immediate?
- **Q2.** Writer placement: a dedicated task with internal stack (~4 KB internal while enabled), a PSRAM stack (needs verification that the SDSPI/FATFS path uses no stack DMA buffers), or RadarTask piggyback (0 new RAM, flush delayed while RadarTask is busy)?
- **Q3.** Retention: are 1 MiB segments, 32 MiB / 64 files and a 64 MB free-space floor acceptable?
- **Q4.** Should LVGL warnings be added via `lv_log_register_print_cb`? FAILED_ALLOC lines would be summarized only, as `esp_rom_printf` output cannot be captured.
- **Q5.** Privacy: is downloading and deleting logs on the unauthenticated LAN WebUI acceptable? Should SSIDs or coordinates be redacted?
- **Q6.** JSON scope: is the typed core subset plus string rows sufficient, or are typed values needed for every row?
- **Q7.** Should this work wait until the Part E A/B measurement is done? Capture would add internal RAM use while enabled.

## 10. Files inspected

**Project:**
- `src/main/web_diag.c` (45, 50, 139, 159, 205–215, 352, 740, 838, 951, 1022–1402, 1404)
- `web_seen.c` 395–440
- `webserver.c` 164, 1298–1420
- `tf_history.c` 100–140, 339–430, 1518–1540, 1830–1935
- `reboot_flush.c` / `.h`
- `diag_telemetry.c` 71–74, 245, 339–360
- `expert_debug.c` / `.h`
- `main.c` 2604–2680, 2425–2455
- `history_manager.c`
- `src/sdkconfig`: LOG, CONSOLE, FATFS, SPIRAM, task stacks, LVGL logging

**ESP-IDF 6.1:**
- `components/log/src/log.c`
- `src/os/log_write.c`
- `include/esp_private/log_print.h`
- `src/os/log_lock.c`

**Files changed: none.**
