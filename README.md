# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — NetBSD Driver & 86Box Harness

Development workspace for a NetBSD-current (`i386`, endian-clean for `rs6000`) MCA SCSI driver targeting the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`) and IBM SCSI-2 Differential Fast/Wide Adapter/A ("Corvette Turbo"), alongside a two-stage 86Box emulation harness.

## Key Features (`corv_mca.c` & Stage 2 `scsi_corvette.c`)

Compared to minimal early bring-up prototypes (such as polled, read-only, single-target / 8-target / 1-LUN drivers like `ibmsc0`), `driver/corv_mca.c` and the Stage 2 86Box `harness/stage2-corvette/scsi_corvette.c` emulator already implement:

- **Interrupt-driven + polled I/O**: Shared `IST_LEVEL` MCA interrupts with `BSR_BUSY` synchronization and `IM_EOI` (`0xE0`), plus full `XS_CTL_POLL` polled completion for early boot / crash dumps.
- **True 32-bit zero-copy bus-master DMA**: Adds `mca32_bus_dma_tag` (zero bounce copies up to 4 GB on 32-bit MCA slots confirmed only after validating adapter ID, `pos_2`, `connector_size` sentinel `0x0077` vs `0x1077`, and Rev `0x77` header bounds in `GET_POS_INFO`, with conservative 24-bit fallback whenever slot capability is uncertain or on 16-bit slots / Spock) and `17` scatter-gather (`IM_POINTER_TO_LIST`) segments per LDN (matching Rev `0x77`'s exact `0x88`-byte hardware limit while still mapping unaligned 64 KB `MAXPHYS` transfers with zero copies).
- **Full read/write with erratum mitigation**: Full scatter-gather DMA read/write support with automatic serialization of 1-, 2-, and 3-byte writes to prevent the Corvette concurrent short-write hardware erratum (verified live via raw `SCIOCCOMMAND` `corv_shortwrite` paired with `scsi_corvette.c`'s erratum trap and serialization log).
- **Dynamic 15-LDN LRU mapping & true Dual-Bus Separate/Combined Mode**: Maps up to **2 independent 16-target Wide channels × 8 LUNs** (`scsibus0` internal + `scsibus1` external with independent Bus 0/1 host SCSI IDs and `ASSIGN` Bit 28 `0x10000000` bus routing in Separate Mode when `pos_4b & 0x08`, or 1 channel × 8 targets in Combined Mode) across the adapter's 15 target LDNs (`0x0–0xE`), issuing a single `REMOVE_ALL` (`Bit 23 = 1`) on Corvette attach/reset and direct idle-LDN overwrite (`CORV_ASSIGN_SET`) during LRU eviction so active I/O never hits `0xCF`.
- **Safe timeout, abort, shutdown & offline recovery**: Per-CCB `callout_t` timers with `ldn_draining` race protection, strict `IM_ABORT_IMM_CMD` (`0x040F`) event validation (matching Rev `0x77`'s single-interrupt drop-on-race behavior on Corvette and preserving bounded `ldn_abort_ack_pending` for Spock), per-command `ccb_seq` tokens protecting polled loops against LDN reuse, `HW_RESET` (`0x0F` / `0x3F` bus-fault warning) + MCA `POS2` slot-isolation escalation (halting via explicit `panic()` if DMA isolation cannot be confirmed during `XS_CTL_POLL`), and a `pmf_device_register1()` shutdown hook (`corv_shutdown()`) that drains active I/O and disables BCR DMA/interrupts across reboot/halt.
- **Runtime `sysctl` & `cf_flags` hardware-bringup controls**: Supports kernel config / `userconf` `flags` (`0x01` = force async `CORV_CMD_NO_SYNC`, `0x02` = `CORV_CMD_NO_DISCONNECT`, `0x04` = verbose POS/TSB logging), `ADAPTER_REQ_SET_XFER_MODE` per-target sync tracking, and live read-write `hw.corvN.debug`, `hw.corvN.nosync`, and `hw.corvN.nodisconnect` sysctls.
- **Big-endian wire-format portability (`rs6000` groundwork)**: Strictly little-endian wire structures (`htole16`/`htole32`/`le16toh`/`le32toh`) across `corv_scb`, `corv_sge`, `corv_tsb`, and `corv_pos_info`, alongside a draft `GENERIC_CORVETTE_RS6000` config. Note: NetBSD's `rs6000` port still lists machine-independent MCA `bus_dma(9)` support as outstanding, so RS/6000 hardware bring-up is a separate porting milestone beyond `i386` Stage 3.

## Workspace Layout

- `docs/` — Hardware architecture, SCB/register programming specification, errata, driver design (`SPEC.md`, `DRIVER_DESIGN.md`), clean-room Rev `0x77` firmware functional specification (`FIRMWARE_REV77_SPEC.md`), and the upstream NetBSD PS/2 bootloader `INT 15h AH=0xC7` convergence note (`PS2_BOOT_INT15_C7_BUG.md`).
- `driver/` — NetBSD `sys/dev/mca/` driver sources (`corvreg.h`, `corv_mca.c`), `corv(4)` manpage, `PS2_CORVETTE` / `GENERIC_CORVETTE` / `GENERIC_CORVETTE_RS6000` configs, and `netbsd-mca-tree.patch` (including `mca32_bus_dma_tag` and the `getextmemx.c` `INT 15h AH=0xC7` bootloader fix).
- `harness/` — Stage 1 (`stage1-spock/` including live Spock `0x8EFF` smoke runner `run_spock_smoke.py`), Stage 2 (`stage2-corvette/` including `scsi_corvette.c`, `86box-corvette.patch`, and reproducible VM/acceptance/fault-injection runners under `stage2-corvette/vm/`), Stage 3 (`stage3-release/build-test-iso.sh` & `build-test-floppy.sh`), and self-contained host regression tests (`unit-test/run-tests.sh` covering protocol, real `corv_mca.c`, real `scsi_corvette.c`, and combined driver/emulator integration).
- `refs/` — Upstream reference clones/snapshots (ignored by git):
  - `refs/netbsd-src/` — NetBSD-current source tree (`NetBSD/src`)
  - `refs/86Box/` — 86Box emulator source (`86Box/86Box`)
  - `refs/ibmmca.c` — Linux `drivers/scsi/ibmmca.c` protocol reference

## Verification & Console Outputs

### 1. Self-Contained Host Regression Suites (`./harness/unit-test/run-tests.sh`)

Compiles and executes the wire-protocol suite and the **actual production** `driver/corv_mca.c` and `harness/stage2-corvette/scsi_corvette.c` code with `-Wall -Wextra -Werror` (`CC="${CC:-cc}"`, verified **67/67 PASS** clean under GCC, Clang, and ASan/UBSan; zero external `refs/` required):

```text
$ ./harness/unit-test/run-tests.sh
==> [1/4] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=cc]
ALL 13 CORVETTE SAFETY, CONCURRENCY & PROTOCOL TESTS PASSED.
==> [2/4] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=cc]
[PASS] T1 (C1): Failed HW reset takes adapter offline, retains DMA, bcr=0
[PASS] T2 (C1b): Post-reset REMOVE_LDN failure takes adapter offline (bcr=0)
[PASS] T3 (C2a): CMD_ERR during abort escalates to reset without premature unload
[PASS] T4 (C2b/Spock): Late ABORT ack blocks LDN reuse until IMM_OK drains
[PASS] T5 (C2c): Stray IMM_OK on busy SCB LDN ignored; request stays active
[PASS] T6 (H3): Mid-ASSIGN hardware reset discards stale allocation via reset_gen
[PASS] T7: Oversized 16B CDB rejected; SCSI_CHECK->XS_BUSY; dev_err=0x10->XS_SELTIMEOUT
[PASS] T8: Production callout drain blocks reuse & short-xfer resid=256 preserved
[PASS] T9 (F2): 18-device LRU eviction (Corvette: 18 SET / 0 REMOVE; Spock: 18 SET / 3 REMOVE)
[PASS] T10a (R1): Polled failed reset isolated via MCA POS2 -> offline, DMA unloaded, done
[PASS] T10b (R1): Unisolated polled reset failure retains DMA and halts via explicit panic
[PASS] T11 (R2/Spock): Missing delayed ABORT ack escalates via bounded timer and recovers LDN
[PASS] T12 (R2/Spock): HW_FAIL during ldn_abort_ack_pending escalates to HBA reset
[PASS] T13: LDN reused during polled scsipi_done() leaves new request untouched
[PASS] T14 (R6): ASSIGN timeout resets/offlines HBA; stale IMM_OK cannot validate next mapping
[PASS] T15 (R9): Offline adapter returns 0 on shared IRQ with 0xFF bus without touching registers
[PASS] T16 (Spock): Draining timeout callout with early IMM_OK leaves no spurious reset or timer
[PASS] T17 (Spock): Draining timeout callout with missing ACK arms bounded timer and escalates
[PASS] T18 (R14/F1): Truncated/invalid vs Rev 0x77 (luns=32,puns=30,0x0077) & Spock 18B verified
[PASS] T19: CORV_CMD_NO_SYNC/NO_DISCONNECT flags & SET_XFER_MODE verified
[PASS] T20: pmf corv_shutdown() drains I/O, disables BCR DMA/IRQ, and offlines HBA
[PASS] T21 (F1/F4): Separate Mode (2 ch, 16 tgt, Bus 1 bit 28, id=15/6) & Combined Mode (1 ch, 8 tgt)
[PASS] T22 (F2): Corvette LRU eviction overwrites idle LDN directly under active load (0 REMOVE_ALL)
[PASS] T23 (F5): Corvette IM_ABORT racing SCB_OK releases LDN in 1 IRQ without spurious reset
[PASS] T24 (F6): HW Reset 0x3F accepted (non-reset 0x3F rejected); odd CDB rejected cleanly
ALL 25 PRODUCTION DRIVER REGRESSION TESTS PASSED.
==> [3/4] Production 86Box emulator regression suite (scsi_corvette.c) [CC=cc]
[PASS] E1 (H1a): READ CAPACITY (8B) -> READ(10) (512B) transfers full 512B (resid=0)
[PASS] E2 (H2): 64 KB S/G BUSY reports payload residual=65536 (not 136)
[PASS] E3 (H1b): Short DATA OUT (256B < 512B) rejected without phase1 commit
[PASS] E4 (F5): Pending 0x10 + IM_ABORT emits 1 IRQ only (0xA0 silently dropped)
[PASS] E5 (R3): Short DATA OUT without SUPPRESS_SHORT rejected without phase1 commit
[PASS] E6: Busy LDN rejects second SCB with SEQ_ERR (0xF0) and preserves pending cmd
[PASS] E7 (R7): POS2 disable & BCR DMA=0 halt pending DMA with zero guest RAM writes
[PASS] E8 (R8a): SET_LDN against active write rejected; original target 4 preserved
[PASS] E9 (F2): REMOVE_ALL rejected (0xCF) while busy, wipes 0..14 when idle; direct overwrite OK
[PASS] E10 (R15): Three-LDN FIFO interrupt delivery serves LDN 2 on EOI #2 (zero starvation)
[PASS] E11 (F5): Queued LDN 1 completion (0x11) preserved & late ABORT silently dropped
[PASS] E12 (F1): GET_POS_INFO returns exact Rev 0x77 constants (conn=0x0077, luns=32, puns=30)
[PASS] E13 (F3): 18-seg S/G rejected (ISR 0xE0, no TSB); 17-seg S/G succeeds
[PASS] E14 (F4): Dual-bus ASSIGN bit 28 isolates Bus 0 (0x77) vs Bus 1 (0xBB) target 4
[PASS] E15 (F6): 0x241F rejects CDB>12, odd CDB len, and Group 2 cdb_len=0 (ISR 0xE0, no TSB)
ALL 15 PRODUCTION EMULATOR REGRESSION TESTS PASSED.
==> [4/4] Combined production driver <-> emulator integration suite [CC=cc]
[PASS] I1: Full corv_mca_attach() on live scsi_corvette.c (id=7/7, 2 buses, 16 targets, irq=14, mca32)
[PASS] I2: Polled READ CAPACITY(10) via dynamic ASSIGN (256 sectors x 512B)
[PASS] I3: Interrupt-driven 4 KB WRITE(10) + READ(10) round-trip verified
[PASS] I4: Wide target 11 (pun[3]=1) + LUN 3 WRITE/READ round-trip verified
[PASS] I5 (R17): 65,536-byte >16MB page-distinct 17-seg S/G DMA + disk verify passed
[PASS] I6: Live emulator CHECK CONDITION -> driver XS_BUSY + SCSI_CHECK (resid=512)
[PASS] I7: Concurrent 2-byte write serialized by driver; zero erratum traps
[PASS] I8: Live timeout -> ABORT -> IMM_OK recovery leaves adapter healthy
[PASS] I9 (R12): Round-robin LDN completion serves target 11 in 1 tick(s) under LDN 0 load
[PASS] I10 (F5): Queued write + late ABORT drains in 2 IRQs (0xA1 dropped) & LDN 1 immediately reusable
[PASS] I11 (F4): Dual-bus Bus 0 (0x11) vs Bus 1 (0x22) target 4 zero-aliasing verified
[PASS] I12 (F2): Live Corvette LRU eviction under active load succeeds (direct overwrite)
[PASS] I13 (F6): Odd CDB length (7B) rejected with XS_DRIVER_STUFFUP
[PASS] I14 (F1/F4): Independent Bus 1 host ID (6) & Combined Mode (1 ch, 8 tgt) verified
ALL 14 COMBINED DRIVER-EMULATOR INTEGRATION TESTS PASSED.
==> ALL 4 HOST TEST SUITES PASSED.
```

### 2. NetBSD-current (`i386`) Kernel Compilation & Linked Symbols (`GENERIC_CORVETTE`)

```text
$ i486--netbsdelf-nm build/obj-i386/sys/arch/i386/compile/GENERIC_CORVETTE/netbsd | rg "corv_"
c03bd29e t corv_assign_ldn.isra.0
c13dac54 r corv_attrs
c178bf80 D corv_cd
c13d8acc r corv_cfattachinit
c03be41c t corv_intr
c03bceee t corv_intr_locked.part.0
c03bcd46 t corv_issue_cmd
c03bd31f t corv_mca_attach
c1719e20 D corv_mca_ca
c03bcd00 t corv_mca_match
c03bcd27 t corv_minphys
c03bd1f3 t corv_poll_hba.constprop.0
c03bdbb1 t corv_scsipi_request
c03bcde6 t corv_timeout
```

### 3. Self-Booting Live ISO & Bootable PS/2 Floppies (`build-test-iso.sh` / `build-test-floppy.sh`)

- **ISO (`harness/stage3-release/build-test-iso.sh`)**: Defaults to `CORV_KERNEL=PS2_CORVETTE` (override with `CORV_KERNEL=GENERIC_CORVETTE`), packages the patched `/boot` (`getextmemx.c` `INT 15h AH=0xC7` fix), includes a Model 95 `userconf disable fdc` boot menu entry, and byte-verifies both `/netbsd` and `/boot` inside the ISO.
- **Single-Disk PS/2 Floppies (`harness/stage3-release/build-test-floppy.sh`)**: Packages `bootxx_ustarfs`, patched `/boot`, `boot.cfg` (VGA, Model 95 `disable fdc`, async `-vc`, Serial com0), and gzip-9 `PS2_CORVETTE` into a single bootable `ustarfs` image — `FLOPPY_KB=1440` (default, stripped: `1,339,392 / 1,474,560` bytes, `135 KB` free, live-boot verified in `qemu-system-i386`) or `FLOPPY_KB=2880` (full DDB symbols: `1,533,952 / 2,949,120` bytes, `1.4 MB` free), with byte-for-byte archive verification.

```text
$ qemu-system-i386 -m 128 -nographic -cdrom build/netbsd-corvette-i386.iso -boot d
[   1.0000000] BIOS CFG: Model-SubM-Rev: fc-00-01, 0x4074<EBDA,KBDINT,RTC,IC2,KBDF#
[   1.0000000] Copyright (c) 1996, 1997, 1998, 1999, 2000, 2001, 2002, 2003,
[   1.0000000]     2004, 2005, 2006, 2007, 2008, 2009, 2010, 2011, 2012, 2013,
[   1.0000000]     2014, 2015, 2016, 2017, 2018, 2019, 2020, 2021, 2022, 2023,
[   1.0000000]     2024, 2025, 2026
[   1.0000000]     The NetBSD Foundation, Inc.  All rights reserved.
[   1.0000000] Copyright (c) 1982, 1986, 1989, 1991, 1993
[   1.0000000]     The Regents of the University of California.  All rights reserved.

[   1.0000000] NetBSD 11.99.11 (GENERIC_CORVETTE) #1: Mon Dec 14 18:37:26 UTC 2026
[   1.0000000] 	antigravity@devbox:/home/antigravity/corvette-netbsd/build/obj-i386/sys/arch/i386/compile/GENERIC_CORVETTE
[   1.0000000] total memory = 127 MB
[   1.0000000] avail memory = 99 MB
[   1.0000000] timecounter: Timecounters tick every 10.000 msec
[   1.0000000] Kernelized RAIDframe activated
[   1.0000000] timecounter: Timecounter "i8254" frequency 1193182 Hz quality 100
[   1.0000040] mainbus0 (root)
```

### 4. Stage 1 Spock (`0x8EFF`) & Stage 2 Corvette (`0x8EFC`) Full-System 86Box Validation

- **Stage 1 Spock Live Smoke Boot (`harness/stage1-spock/run_spock_smoke.py`)**: Boots `PS2_CORVETTE` against upstream 86Box `scsi_spock.c` (`scsicard_1 = spock`, MCA ID `0x8EFF`), verifying `corv0` Spock attachment, conservative `24-bit bounce-safe DMA`, `8 targets` narrow exposure, root mount on `sd0a`, live `sysctl -w hw.corv0.nosync=1` toggle, 512 KB R/W verification, and clean `dmesg` (`=== STAGE 1 SPOCK (0x8EFF) SMOKE BOOT: PASS ===`).
- **Stage 2 Hardened Acceptance (`harness/stage2-corvette/vm/run_stage2_acceptance.py`)**: Executed inside patched Stage 2 86Box (`ibmps2_m80_type3`, i486DX-25, 32 MB RAM, `scsicard_1 = corvette` at MCA slot 3 / I/O `0x3540` / IRQ 14 / SCSI ID 7) running `NetBSD 11.99.11 (PS2_CORVETTE)` with native unblocked `INT 15h AH=0xC7` and three SCSI disks on `corv0`: target 0 (`sd0`, 128 MB live NetBSD rootfs), target 4 (`sd1`, 64 MB disposable disk), and Wide target 11 (`sd2`, 64 MB disposable disk).
- **Stage 2 Live-Kernel Fault Injection & PMF Shutdown (`harness/stage2-corvette/vm/run_fault_inject.py`)**: Boots `PS2_CORVETTE` with `CORV_FAULT_INJECT=1`, injecting live one-shot `SCSI_BUSY`, `CHECK CONDITION` (`REQUEST SENSE`), and a real 60-second `corv_timeout()` + `IM_ABORT_IMM_CMD` hang mid-I/O on target 4, verifying byte-for-byte 1 MB write+readback integrity, clean read-only `fsck_ffs -fn`, and clean `halt` quiesce via `pmf_device_register1()` (`corv_shutdown()`).

| Stage | Acceptance Criteria | Result |
| :--- | :--- | :--- |
| **S1 — Spock Smoke** | Upstream 86Box `spock` (`0x8EFF`) attaches as `corv0`, selects 24-bit DMA, mounts `sd0a`, toggles `hw.corv0.nosync`, R/W verified | **PASS** |
| **S2.1 — Build** | Patched 86Box (with FIFO IRQ queue & Rev `0x77` dual-bus `corvette`) builds cleanly and is selectable | **PASS** |
| **S2.2 — MCA Configuration** | POS2 enabled, I/O `0x3540`, adapter ID `0x8EFC`, host IDs `7/7`, IRQ 14 | **PASS** |
| **S2.3 — Kernel Attachment** | `corv0`, validated Rev `0x77` 32-bit zero-copy DMA (`mca32_bus_dma_tag`, `17 S/G`), dual-bus `scsibus0` + `scsibus1`, `sd0`/`sd1`/`sd2` detected with native `INT 15h AH=0xC7` | **PASS** |
| **S2.4 — Read Verification** | Exact disk geometry/capacity (`disklabel`), repeatable 4 MB raw `dd \| sha256` and `/netbsd` hashes match identically | **PASS** |
| **S2.5 — Filesystem Creation** | Disposable target 4 (`sd1`) & Wide target 11 (`sd2`) labeled (`disklabel -R`), formatted (`newfs -O 2`), mounted cleanly | **PASS** |
| **S2.6 — Sustained I/O & Erratum** | Mixed 64 KB S/G (`3.93 MB/s`), 512 B (`510 KB/s`), 4 MB copy (`3.35 MB/s`), and **15 genuine 1-, 2-, and 3-byte `SCIOCCOMMAND` DATA OUT writes** (`corv_shortwrite`) concurrently with 64 KB `dd` confirmed serialized (`active=0`) in `86box.log` with zero erratum traps | **PASS** |
| **S2.7 — Multi-Target Stress** | Concurrent background R/W workers across targets 0, 4, and Wide target 11 (`CONCURRENT_RC=0/0`, strict negative `dmesg` error check `CORV_DMESG_CLEAN_OK`, zero starvation/timeouts) | **PASS** |
| **S2.8 — Persistence** | Full cold power-cycle of 86Box, fresh NetBSD boot, **forced read-only `fsck_ffs -fn` (NO WRITE)** clean (`0.0% fragmentation`, zero repairs) on both `sd1a` & `sd2a`, remount, all `cmp`/`cksum`/`sha256` match | **PASS** |
| **S2.9 — Live Faults & Shutdown** | Live-kernel `SCSI_BUSY`, `CHECK CONDITION`, 60s `corv_timeout()` + `IM_ABORT_IMM_CMD` recovery mid-I/O, 1 MB R/W `cmp`, `fsck_ffs -fn` clean, and clean `pmf corv_shutdown()` `halt` (`scsibus1` + `scsibus0` detached) | **PASS** |

Live NetBSD 11.99.11 hardened Stage 2 acceptance capture (`run_stage2_acceptance.py`):

```text
[   1.0000000] NetBSD 11.99.11 (PS2_CORVETTE) #4: Tue Dec 15 10:08:27 UTC 2026
[   1.0000000] total memory = 32380 KB
[   1.0000000] avail memory = 28564 KB
[   1.0000030] corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7: IBM SCSI-2 Fast/Wide (Corvette)
[   1.0000030] corv0: GET_POS_INFO: id=0x8efc irq=14 pos4b=0x08 puns=30 luns=32 ldns=16 cap=0x0001 conn=0x0077 (32-bit) bus=2 id=7/7
[   1.0000030] corv0: 32-bit zero-copy DMA (17 S/G segments)
[   1.0000030] scsibus0 at corv0 channel 0: 16 targets, 8 luns per target
[   1.0000030] scsibus1 at corv0 channel 1: 16 targets, 8 luns per target
[   3.0101331] sd0 at scsibus0 target 0 lun 0: <86Box, 86B_HD01, 3.50> disk fixed
[   3.0610566] sd1 at scsibus0 target 4 lun 0: <86Box, 86B_HD02, 3.50> disk fixed
[   3.1312479] sd2 at scsibus0 target 11 lun 0: <86Box, 86B_HD03, 3.50> disk fixed
[   4.3620360] root on sd0a dumps on sd0b

# /usr/local/bin/corv_shortwrite /dev/rsd1d 5  (concurrent with dd if=/dev/rsd2d)
CORV_SHORTWRITE_OK dev=/dev/rsd1d lengths=1,2,3
[PASS] 86box.log verified genuine serialized 1-, 2-, and 3-byte SCSI DATA OUT (0 traps)

# (After full cold power-cycle) fsck_ffs -fn /dev/rsd1a && fsck_ffs -fn /dev/rsd2a
** /dev/rsd1a (NO WRITE)
** File system is already clean
28 files, 23875 used, 37620 free (4 frags, 4702 blocks, 0.0% fragmentation)
** /dev/rsd2a (NO WRITE)
** File system is already clean
20 files, 13702 used, 47793 free (1 frags, 5974 blocks, 0.0% fragmentation)
STAGE2_HARDENED_ACCEPTANCE_PASS
CORV_DMESG_CLEAN_OK
=== STAGE 2 HARDENED ACCEPTANCE SUITE: ALL CHECKS PASSED ===
```

> **Upstream NetBSD PS/2 Bootloader Fix (`INT 15h AH=0xC7`) — Applied & Verified**: During Stage 2 bring-up on the emulated IBM PS/2 Model 80 Type 3, we independently hit and traced the same 23-year-old NetBSD `/boot` stack-buffer overflow (`bufps2` = 64 bytes vs IBM's 66/68-byte `INT 15h AH=0xC7` memory-map table in `getextmemx.c`, clobbering saved `%ebx` / `marks[]` so `startprog()` jumps to `0x00000000`) that Dave W. Plummer independently diagnosed on a physical IBM PS/2 Model 95. The fix (`__pad[38]` -> 72 bytes, zero-init, plus `dta[0] <= 15 * 1024` / `dta[1]` bounds checks guarding against unconfigured-NVRAM `0x3fffc0` wraparound) is now included in [`driver/netbsd-mca-tree.patch`](driver/netbsd-mca-tree.patch), staged by `build-test-iso.sh` and `build-test-floppy.sh`, and verified end-to-end in Stage 2 86Box (`STAGE2_HARDENED_ACCEPTANCE_PASS` with native unblocked `INT 15h AH=0xC7`). See [`docs/PS2_BOOT_INT15_C7_BUG.md`](docs/PS2_BOOT_INT15_C7_BUG.md) for the full trace and real-hardware Stage 3 notes (`fdc0` IRQ 6 and SCSI synchronous transfer).

## Roadmap

1. **Stage 1 (Spock Bring-Up)** — *Completed*: Live 86Box smoke boot (`harness/stage1-spock/run_spock_smoke.py`) against upstream `scsi_spock.c` (`0x8EFF`) validating 24-bit bounce-safe DMA, `hw.corv0.*` sysctls, dynamic LDN `ASSIGN`, and root-on-`sd0a` R/W.
2. **Stage 2 (Corvette Emulation & Hardened Full-System Validation)** — *Completed (`S2.1`–`S2.9` PASS)*: Patched 86Box with `scsi_corvette.c` (`0x8EFC`, Rev `0x77` `GET_POS_INFO` & extended POS, Dual-Bus Separate vs. Combined Mode, `ASSIGN` Bit 28 + `REMOVE_ALL`, 17-segment S/G DMA, erratum trap, round-robin LDN scheduling, FIFO completion queue, and opt-in fault injection) validating live NetBSD 11.99.11 boot with native `INT 15h AH=0xC7`, dual `scsibus0`/`scsibus1` attachment, root-on-Corvette, `newfs`, real concurrent 1/2/3-byte `SCIOCCOMMAND` erratum serialization, live `SCSI_BUSY`/`CHECK CONDITION`/`corv_timeout()` + `IM_ABORT_IMM_CMD` recovery, `pmf corv_shutdown()` halt, and cold-reboot forced read-only `fsck_ffs -fn` persistence.
3. **Stage 3 (Real Hardware Validation — `i386` PS/2)** — *Ready*: Boot the byte-verified `PS2_CORVETTE` ISO (`build-test-iso.sh`) or single-disk 1.44 MB / 2.88 MB `ustarfs` floppy (`build-test-floppy.sh`, with patched `/boot`, `hw.corvN.*` sysctls, and Model 95 `userconf disable fdc` boot menu entry) on physical IBM PS/2 Model 90/95 and PC Server 500 hardware (starting with read-only media before writable disk tests).
4. **Stage 4 (RS/6000 Porting Milestone)** — *Separate Milestone*: Wire-format endianness (`htole*`/`le*toh`) is in place, but NetBSD's `rs6000` port still lists machine-independent MCA `bus_dma(9)` support as outstanding before RS/6000 7012 hardware bring-up can proceed.

