# Handoff notes (claude.ai project → Claude Code, 2026-11-01)

Material that lived only in the claude.ai project or the cloud workspace, copied here so it travels with the repo.

| File | What it is | Status |
|---|---|---|
| `HEAP_INVESTIGATION_PART_E.md` | Read-only investigation of the internal/DMA heap low-water (~12–16 B) seen on 0.1.4 with both providers enabled | **Open.** Cause not established; leading hypothesis = cJSON parse of adsb.lol responses. Next: device A/B runs (OpenSky only / adsb.lol only / both) on the new firmware. Fix F1 (cJSON hooks PSRAM-first) only after evidence + approval. Note: its line numbers refer to 0.1.6. |
| `DIAG_EXPORT_AND_LOG_CAPTURE_PLAN.md` | The read-only plan written before 0.1.7/0.1.8 | **Historical.** Implemented (with later decisions: next-boot enable, internal 4 KB writer stack, DMA deferral below 4 KB, 5 s batching, strict lock rule, 403 on the setup hotspot). The code and `PROJECT_STATE_COMPACT.md` are authoritative. |
| `evidence/` | `/diag` snapshots from the device (0.1.4, 2026-10-08), provider config, host-only cJSON allocation estimate | Evidence for Part E. Host estimates are labelled and are not device measurements. |

The storage-integrity audit is already in `docs/TF_HISTORY_INTEGRITY_AUDIT.md`.

## Release artifacts built in the cloud workspace (not in git)
- `Flight-radar-7-0_1_7-diag-export.zip` (export only), `Flight-radar-7-0_1_8-tf-console-logs.zip`,
  `Flight-radar-7-0_1_9-provider-diagnostics.zip`; checkpoint `Flight-radar-7-0_1_7-combined-checkpoint.zip`
  (the combined 0.1.7 that is currently in the GitHub folder). This handoff tree = 0.1.9 + `CLAUDE.md` + this folder.
