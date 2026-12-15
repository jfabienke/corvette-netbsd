# Clean-Room Functional Specification: IBM "Corvette" (`0x8EFC`) Microcode Rev 0x77

> **Clean-Room Methodology**: This specification was produced using a strict two-team clean-room workflow. Three isolated read-only analyst subagents inspected the public `REV77.BIN` flash microcode image exclusively and emitted sanitized behavioral specifications (wire layouts, bit masks, numeric codes, and state transitions, with zero verbatim assembly or copied code). The clean-room coordinator then audited those specifications against [`driver/corvreg.h`](../driver/corvreg.h), [`driver/corv_mca.c`](../driver/corv_mca.c), and [`harness/stage2-corvette/scsi_corvette.c`](../harness/stage2-corvette/scsi_corvette.c).

All multi-byte fields in host DMA structures and Command Interface words are **little-endian**.

---

## 1. Host Attention, Command Interface & EOI Sequencing

| Attention Upper Nibble | Operation | DMA Fetch Size | Notes |
| :--- | :--- | :--- | :--- |
| `0x10 \| ldn` | Immediate Command | 0 B (CIR directly) | Only `0x0400` (Reset) and `0x040F` (Abort) are intercepted in the host Attention ISR; all other opcodes dispatch via `CIR[5:0]` (`0x00..0x2F`). |
| `0x30 \| ldn` | Short SCB | `0x1C` (28 B) | Auto-upgraded to 36 B if opcode is `0x1F` with high byte `0x24`. |
| `0x40 \| ldn` / `0xF0 \| ldn` | Long SCB | `0x24` (36 B) | Standard submission path for `Send Other SCSI Command` (`0x241F`). |
| `0x60 \| ldn` | Resume / Continue | 0 B | Resumes an LDN paused after a `0x60` intermediate-service interrupt. |
| `0x90 \| ldn` | Initialize Move Mode | `0x58` (88 B) | Switches adapter from Legacy SCB (Locate) Mode to Move Mode (250 LDs). |
| `0xE0 \| ldn` | End of Interrupt (EOI) | 0 B | Pops the 16-entry circular ISR FIFO head and clears LDN ISR-held/busy flags. |

**Critical Sequencing Rules**:
1. The adapter presents one ISR byte at a time from an internal **16-entry circular ISR FIFO**.
2. The host **must** write `EOI` (`0xE0 | ldn`) matching the presented ISR **before** submitting a new SCB to that LDN; submitting prior to EOI is silently dropped.
3. Sending EOI for an LDN that does not hold the presented ISR re-presents the real head ISR and faults the wrongly-EOI'd active LDN with `0xF0 | ldn`.
4. Hardware Reset (`BCR` bit 7) posts **`0x0F`** on clean POST or **`0x3F`** if a SCSI bus fault (stuck `RST`, termination power, or differential sense fault) is detected (followed by `0x0F` if a transient fault clears). Both require `EOI 0xEF` before subsequent interrupts can drain.

---

## 2. `GET_POS_INFO` (`0x1C0A`, LDN `0xF`) Exact Layout

- **Constraints**: Adapter LDN `0x0F` only; Scatter-Gather (`PT`) **prohibited** (`ISR 0xEF`); Buffer Byte Count high word must be `0`, low word **`1..256` (`0x0001..0x0100`)**.
- **Returned Structure (256 bytes)**:

| Offset | Size | Field | Verified Rev 0x77 Value / Semantics |
| :--- | :--- | :--- | :--- |
| `+0x00` | 2 B | `pos_id` | Constant `0x8EFC` |
| `+0x02` | 1 B | `pos_3a` | Bus 0 (Internal) host SCSI ID: bits `7:5` = ID`[2:0]`, bit `4` = ID`[3]` when `+0x12` bit 3 (`0x08`) is `1` |
| `+0x03` | 1 B | `pos_2` | POS2 register (`bit 0` = Card Enable, `bits 3:1` = I/O base index `0x3540..0x3578`) |
| `+0x04` | 1 B | `int_level` | Constant `0x0E` (14) |
| `+0x05` | 1 B | `pos_4a` | `POS4 & 0x7E`; **bits `6:3` (`(val >> 3) & 0x0F`) = Bus 1 (External) host SCSI ID (`0..15`)** |
| `+0x06` | 2 B | `connector_size` / rev | Bits `11:0` = `0x077` (microcode rev). **Bit 12 (`0x1000`): `0` = 32-bit MCA slot (32-bit DMA enabled); `1` = 16-bit MCA slot (24-bit DMA only, addresses `>= 16 MB` rejected with `cmd_error=0x0C` / `ISR 0xE0`)** |
| `+0x08` | 1 B | `num_luns` (const) | **Literal `0x20` (`32`)** (not `8`!) |
| `+0x09` | 1 B | `num_puns` (const) | **Literal `0x1E` (`30`)** (15 targets × 2 buses; not `16`!) |
| `+0x0A` | 1 B | `pacing_factor` | DMA pacing percentage (`0x19..0x64`, default `0x64` = 100%) |
| `+0x0B` | 1 B | `num_ldns` | **Literal `0x10` (`16`)** (Locate Mode LDNs `0..15`; also advertised S/G count, though S/G engine accepts up to `17`) |
| `+0x0C..+0x0D` | 2 B | `eoi_off` / `max_busy` | Literal `0x1E01` (`0x01`, `0x1E`) |
| `+0x0E..+0x0F` | 2 B | `cache_stat` | Literal `0xFFFF` |
| `+0x10..+0x11` | 2 B | `ld_ctrl_bitmap` | Per-LDN bitmap controlled by Immediate Command `0x12` subcommands `1`/`2` |
| `+0x12` | 1 B | `pos_4b` (Ext Config) | Hardware configuration register (see table below) |
| `+0x13` | 1 B | `pos_3b` (Ext POS4B) | Extended I/O upper-byte bits when `+0x15` bit 5 (`0x20`) is set |
| `+0x14` | 1 B | `pos_6` | Raw POS5/6 register |
| `+0x15` | 1 B | `pos_5` | Bit 5 (`0x20`) selects extended I/O base decoding |
| `+0x16..+0x17` | 2 B | `max_overlap` | Literal `0x00FA` (`250` Move Mode slots) |
| `+0x18..+0x19` | 2 B | `num_bus` / cap | Literal `0x0001` (Move Mode capability word; **NOT** the bus count!) |
| `+0x20..+0xFF` | 224 B | `vpd1` | Direct copy of 224-byte VPD1 flash block |

### Extended Configuration Register (`GET_POS_INFO` byte `+0x12`)

| Bit | Mask | `1` Behavior | `0` Behavior |
| :--- | :--- | :--- | :--- |
| 0 | `0x01` | Bus 0 (Internal) Wide negotiation **disabled** | Bus 0 Wide (16-bit) enabled |
| 1 | `0x02` | Bus 1 (External) Wide negotiation **disabled** | Bus 1 Wide (16-bit) enabled |
| 2 | `0x04` | Bus 1 (External) Fast SCSI-2 (`10 MB/s` / `100 ns`) enabled | Bus 1 limited to `5 MB/s` (`200 ns`) |
| **3** | **`0x08`** | **Separate Dual-Bus / 16-ID Mode**: Bus 0 & Bus 1 independent; IDs `0..15` allowed (`ASSIGN` bit 27 honored); Bus 1 uses `POS4[6:3]` own ID; no Bus 0→1 failover | **Combined / Legacy Mode**: IDs `0..7` only (`ASSIGN` bit 27 silently ignored); Bus 1 copies Bus 0 own ID; Bus 0 selection timeout automatically fails over to Bus 1 |
| 5:4 | `0x30` | Move Mode reset/sync control sub-field | Standard behavior |
| 6 | `0x40` | Global Disconnect **disabled** (`IDENTIFY` = `0x80 \| lun`) | Disconnect permitted |
| 7 | `0x80` | SCSI Bus Parity **disabled** | SCSI Bus Parity enabled |

---

## 3. Immediate `ASSIGN` (`0x040E`, LDN `0xF`) & Dual-Bus Addressing

| 32-Bit Word Bits | Mask | Field | Exact Rev 0x77 Semantics |
| :--- | :--- | :--- | :--- |
| `5:0` | `0x0000003F` | Opcode | `0x0E` (conventionally low 16 bits = `0x040E`) |
| `19:16` | `0x000F0000` | `LDN` | Target LDN `0x0..0xE` (`0xF` rejected with `0xCF` / `cmd_error=0x13`). Ignored if Bit 23 = `1`. |
| `22:20` | `0x00700000` | `PUN[2:0]` | Low 3 bits of SCSI Target ID (`0..7`). |
| **`23`** | **`0x00800000`** | **`RA` (Remove ALL)** | **`1` = UNASSIGNS ALL LDNs `0..14` GLOBALLY** (NOT single-LDN remove!). Fails with `0xCF` (`cmd_error=0x08`) if **any** LDN `0..14` has an active command. |
| `26:24` | `0x07000000` | `LUN` | 3-bit SCSI LUN (`0..7`). |
| **`27`** | **`0x08000000`** | **`PUN[3]`** | High bit of 4-bit Wide SCSI ID (`+8` → `8..15`). **Honored ONLY if `+0x12` bit 3 (`0x08`) == `1`**; silently ignored otherwise. |
| **`28`** | **`0x10000000`** | **`BUS`** | **SCSI Bus Select**: `0` = Bus 0 (Internal), `1` = Bus 1 (External). |
| `30:29` | `0x60000000` | Reserved | **Must be `00`** for Initiator Mode (`TM=0`); non-zero fails with `0xCF` (`cmd_error=0x08`). |
| `31` | `0x80000000` | `TM` | `0` = Initiator Mode, `1` = Target Mode. |

**Key Rules**:
- **Single-LDN reassignment requires NO prior remove**: issuing `ASSIGN` (`Bit 23 = 0`) for an idle `LDN` directly overwrites its `(Bus, PUN, LUN)` mapping (preserving timeout-disable bit 0, clearing sync-negotiated flag, and copying/clearing wide state).
- Assigning a busy LDN fails with `0xCF` (`cmd_error=0x08`). Assigning the adapter's own SCSI ID on the selected bus, or duplicating an `(Bus, PUN, LUN, TM)` already on another LDN, fails with `0xEF` (`cmd_error=0x09`).
- **Post-reset defaults**: LDNs `0..7` (except `own_id`) are mapped to Bus 0 `PUN = LDN, LUN = 0`; LDNs `8..14` and `own_id` are unassigned; LDN `15` is the adapter.

---

## 4. Legacy Long SCB (`0x241F`), Scatter-Gather Limits, Sync/Wide & TSB

- **SCB Length**: Strictly `36` bytes (`0x24`), Command Word high byte **must** be `0x24` (`0x241F` base).
- **CDB Length (`SCB+0x04[3:0]`)**:
  - `0`: Auto-decodes ONLY Group 0 (6 B), Group 1 (10 B), and Group 5 (12 B); **rejects Group 2 (`0x40..0x5F`) and vendor groups with `ISR 0xE0`**.
  - `1..12`: Explicit length. **Firmware quirk**: copies `len >> 1` 16-bit words, so odd lengths (`1, 3, 5, 7, 9, 11`) drop their final byte; standard even CDB lengths (`6, 10, 12`) copy cleanly. `13..15` rejected (`ISR 0xE0`).
- **Scatter-Gather (`PT = 0x1000`) Hard Limits**:
  - S/G list byte count (`SCB+0x0C`) must have high 16 bits `== 0`, be non-zero, a multiple of 8, and **`<= 0x88` (136 bytes = max 17 entries of `{u32 addr, u32 len}`)**. Exceeding 17 entries fails with `ISR 0xE0 | ldn` (no TSB written).
  - Total transfer sum must be `> 0` and `< 16 MB` (`<= 0x00FFFFFF`, 24-bit Cutlass/Malibu byte counter limit).
- **TSB Write Rules (`26` bytes to `SCB+0x10`)**:
  - `SS` (`0x4000`) + `ES` (`0x0400`) suppresses TSB DMA writeback on short Data-In (`ISR 0x10`); keeping `SS = 0` ensures TSB (with exact `residual_byte_count`) is always written on `0x10`/`0x50` as well as `0xC0`/`0x70`.
  - `ES` (`0x0400`, Suppress Short) applies to **Data-In only**; Data-Out underrun always fails with `ISR 0xC0`, `end_status |= 0x0002`, `dev_error = 0x20`.
  - **Selection Timeout** writes `ISR 0xC0 | ldn`, `scsi_status = 0x00`, `dev_error = 0x10`, `cmd_error = 0x00`.
  - **CHECK CONDITION** (`0x02`), **BUSY** (`0x08`), **QUEUE FULL** (`0x28`) write `ISR 0xC0 | ldn` with no automatic `REQUEST SENSE` or retry in Legacy SCB mode.
- **Synchronous (SDTR) & Wide (WDTR) Negotiation**:
  - Bus 0 defaults to Fast (`100 ns`, `10 MB/s` narrow / `20 MB/s` wide), max REQ/ACK offset `7`. Bus 1 defaults to `200 ns` (`5 MB/s`) unless `+0x12` bit 2 (`0x04`) is set (`100 ns`).
  - `NO_SYNC` (`SCB+0x00` bit 6 = `0x0040`) suppresses adapter-initiated SDTR while target is still async and replies async to target-initiated SDTR, **but does not downgrade a target that has already negotiated sync** (until a SCSI reset or `CHECK CONDITION` clears cached sync state).
  - `NO_DISCONNECT` (`SCB+0x00` bit 7 = `0x0080`) clears `IDENTIFY` bit 6 (`0x80 | lun`) and aborts if the target disconnects anyway.
- **`IM_ABORT` (`0x040F`) & DMA Quiescence Guarantee**:
  - Emits **at most one** interrupt total on the LDN:
    - If abort intercepts an active SCB: halts MCA DMA (writes `0x80` and polls until DMA-active clears) **before** posting `0xA0 | ldn` (clean abort) or `0xC0 | ldn` (bus failure), with **no TSB written**.
    - If the original SCB already completed into the ISR register or 16-entry FIFO: **`IM_ABORT` is silently dropped** — no `0xA0 | ldn` ever arrives, only the original SCB completion.

---

## 5. Audit Against Current Driver (`6694e56`) & Action Items

| # | Severity | Finding from Clean-Room Audit | Current Driver (`6694e56`) | Required Fix |
| :--- | :--- | :--- | :--- | :--- |
| **F1** | **Critical** | `GET_POS_INFO` returns `num_luns=32` (`0x20`), `num_puns=30` (`0x1E`), `num_bus=1` (Move Mode cap) on Rev 0x77 | `corv_mca.c:551` requires `num_luns <= 8 && num_puns <= 16` → **rejects real Corvette `GET_POS_INFO`**, disabling 32-bit DMA & Extended POS! | Accept Corvette Rev 0x77 constants (`num_luns <= 32`, `num_puns <= 30`) while keeping strict sentinel (`!= 0xFF`) & `pos_id`/`pos_2`/`connector_size` checks. |
| **F2** | **Critical** | `ASSIGN` Bit 23 is **REMOVE ALL (`0..14`)** and fails (`0xCF`) if any LDN is busy | `corv_alloc_ldn()` issues `CORV_ASSIGN_REMOVE` before reassigning an idle LRU LDN → fails under load or wipes all 15 LDNs! | On Corvette (`0x8EFC`), overwrite idle LRU LDNs directly with `CORV_ASSIGN_SET` (never issue `REMOVE` during LRU eviction); issue a single `REMOVE_ALL` once on attach/post-reset when all LDNs are idle. |
| **F3** | **Critical** | Legacy Long SCB hard S/G limit is **17 entries (`<= 0x88` bytes)** | `CORV_MAX_SG = 32` → any 18..32-seg `bus_dmamap_load` fails with `ISR 0xE0` | Lower `CORV_MAX_SG` to **`17`** (still 100% zero-copy for unaligned 64 KB `MAXPHYS`). |
| **F4** | **High** | Dual-Bus Separate Mode addressing confirmed: `pos_4b` (`+0x12`) bit 3 = Separate/16-ID, `ASSIGN` bit 28 (`0x10000000`) = Bus 1, `POS4[6:3]` (`+0x05`) = Bus 1 host ID | Hardcoded `CORV_MAX_BUS = 1`, `(void)bus`, `sc_ntargets = 16` even if Combined Mode (`pos_4b & 0x08 == 0`) | Enable true dual-channel `CORV_MAX_BUS = 2` when `pos_4b & 0x08` (with independent `sc_adapter_id[0/1]` and `ASSIGN` bit 28), and restrict to 8 targets / 1 channel in Combined Mode! |
| **F5** | **High** | `IM_ABORT` (`0x040F`) racing a queued completion is **silently dropped** on Rev 0x77 (never produces a second `0xA0` interrupt) | `corv_intr_locked()` sets `ldn_abort_ack_pending = true` on `SCB_OK` during abort → triggers spurious HBA reset after 2s on real Corvette! | On Corvette, receiving `SCB_OK`/`SCB_RETRY` (or `CMD_FAIL`) while aborting completes the LDN cleanly without waiting for a nonexistent second `0xA0`; keep delayed-ack handling only if needed for Spock/legacy emulation or align emulator with Rev 0x77. |
| **F6** | **Medium** | Hardware Reset can return `0x3F` (bus fault) as well as `0x0F`; odd CDB lengths (`1,3,5,7,9,11`) lose final byte in Rev 0x77 word copy | `corv_hw_reset_raw()` rejects `0x30`; `corv_scsipi_request()` accepts odd `xs->cmdlen` | Accept `0x30` on HW reset with a warning log; reject or pad odd CDB lengths cleanly. |

**Already Verified Matching Real Rev 0x77 Hardware**:
- `CORV_CMD_OTHER_SCSI` (`0x241F`), `CORV_ATTN_LONG_SCB` (`0x40`), 36-byte Long SCB layout, `cdb_len` at `+0x04`.
- `CORV_ENA_TSB_ON_ERR` (`0x4000`) cleared so TSB is always written with exact residual bytes on short Data-In.
- `EOI` (`0xE0 | ldn`) issued before `scsipi_done(xs)`.
- `GET_POS_INFO` `+0x06` bit 12 (`0x1000 == 0` → 32-bit slot, `0x1000 == 1` → 16-bit slot).
- `CORV_CMD_NO_SYNC` (`0x0040`) and `CORV_CMD_NO_DISCONNECT` (`0x0080`) bit positions.
- `TSB` 26-byte layout and `dev_error == 0x10` selection-timeout detection.
