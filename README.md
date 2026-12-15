# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — NetBSD Driver & 86Box Harness

Development workspace for a NetBSD-current (`i386`, endian-clean for `rs6000`) MCA SCSI driver targeting the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`) and IBM SCSI-2 Differential Fast/Wide Adapter/A ("Corvette Turbo"), alongside a two-stage 86Box emulation harness.

## Key Features (`corv_mca.c` & Stage 2 `scsi_corvette.c`)

Compared to minimal early bring-up prototypes (such as polled, read-only, single-target / 8-target / 1-LUN drivers like `ibmsc0`), `driver/corv_mca.c` and the Stage 2 86Box `harness/stage2-corvette/scsi_corvette.c` emulator already implement:

- **Interrupt-driven + polled I/O**: Shared `IST_LEVEL` MCA interrupts with `BSR_BUSY` synchronization and `IM_EOI` (`0xE0`), plus full `XS_CTL_POLL` polled completion for early boot / crash dumps.
- **True 32-bit zero-copy bus-master DMA**: Adds `mca32_bus_dma_tag` (zero bounce copies up to 4 GB on 32-bit MCA slots confirmed via `GET_POS_INFO`, with automatic 24-bit fallback on 16-bit slots / Spock) and 32 scatter-gather (`IM_POINTER_TO_LIST`) segments per LDN so even unaligned 64 KB `MAXPHYS` transfers map directly with zero copies.
- **Full read/write with erratum mitigation**: Full scatter-gather DMA read/write support with automatic serialization of 1-, 2-, and 3-byte writes to prevent the Corvette concurrent short-write hardware erratum (paired with an assertion trap in `scsi_corvette.c`).
- **Dynamic 15-LDN LRU mapping**: Maps up to 16 Wide targets × 8 LUNs on the verified primary channel (`channel 0`, with channel-1 intentionally deferred until dual-bus addressing is verified on real hardware) across the adapter's 15 target LDNs (`0x0–0xE`), issuing `IM_ASSIGN_IMM_CMD` (`0x040E`) with proper `REMOVE_LDN` (bit 23) eviction, Wide `pun[3]` (bit 27) encoding, and `sc_reset_gen` serialization across lock drops.
- **Safe timeout, abort & offline recovery**: Per-CCB `callout_t` timers with `ldn_draining` race protection, strict `IM_ABORT_IMM_CMD` (`0x040F`) event validation with a bounded delayed-ack timer (`ldn_abort_ack_pending`), per-command `ccb_seq` tokens protecting polled loops against LDN reuse, and `HW_RESET` + MCA `POS2` slot-isolation escalation (halting via explicit `panic()` if DMA isolation cannot be confirmed during `XS_CTL_POLL`).
- **Big-endian `rs6000` portability**: Strictly little-endian wire structures (`htole16`/`htole32`/`le16toh`/`le32toh`) across `corv_scb`, `corv_sge`, `corv_tsb`, and `corv_pos_info`, with a dedicated `GENERIC_CORVETTE_RS6000` kernel config.

## Workspace Layout

- `docs/` — Hardware architecture, SCB/register programming specification, errata, driver design (`SPEC.md`, `DRIVER_DESIGN.md`), and the upstream NetBSD PS/2 bootloader `INT 15h AH=0xC7` convergence note (`PS2_BOOT_INT15_C7_BUG.md`).
- `driver/` — NetBSD `sys/dev/mca/` driver sources (`corvreg.h`, `corv_mca.c`), `corv(4)` manpage, `PS2_CORVETTE` / `GENERIC_CORVETTE` / `GENERIC_CORVETTE_RS6000` configs, and `netbsd-mca-tree.patch` (including `mca32_bus_dma_tag`).
- `harness/` — Stage 1 (`stage1-spock/`), Stage 2 (`stage2-corvette/`), Stage 3 (`stage3-release/`), and self-contained host regression tests (`unit-test/run-tests.sh` covering protocol, real `corv_mca.c`, and real `scsi_corvette.c`).
- `refs/` — Upstream reference clones/snapshots (ignored by git):
  - `refs/netbsd-src/` — NetBSD-current source tree (`NetBSD/src`)
  - `refs/86Box/` — 86Box emulator source (`86Box/86Box`)
  - `refs/ibmmca.c` — Linux `drivers/scsi/ibmmca.c` protocol reference

## Verification & Console Outputs

### 1. Self-Contained Host Regression Suites (`./harness/unit-test/run-tests.sh`)

Compiles and executes the wire-protocol suite and the **actual production** `driver/corv_mca.c` and `harness/stage2-corvette/scsi_corvette.c` code with `-Wall -Wextra -Werror` (`CC="${CC:-cc}"`, verified clean under GCC, Clang, and ASan/UBSan; zero external `refs/` required):

```text
$ ./harness/unit-test/run-tests.sh
==> [1/4] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=cc]
ALL 12 CORVETTE SAFETY, CONCURRENCY & PROTOCOL TESTS PASSED.
==> [2/4] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=cc]
[PASS] T1 (C1): Failed HW reset takes adapter offline, retains DMA, bcr=0
[PASS] T2 (C1b): Post-reset REMOVE_LDN failure takes adapter offline (bcr=0)
[PASS] T3 (C2a): CMD_ERR during abort escalates to reset without premature unload
[PASS] T4 (C2b): Late ABORT ack blocks LDN reuse until IMM_OK drains
[PASS] T5 (C2c): Stray IMM_OK on busy SCB LDN ignored; request stays active
[PASS] T6 (H3): Mid-ASSIGN hardware reset discards stale allocation via reset_gen
[PASS] T7: Oversized 16B CDB rejected; SCSI_CHECK -> XS_BUSY (resid=128)
[PASS] T8: Production callout drain blocks reuse & short-xfer resid=256 preserved
[PASS] T9: Production corv_alloc_ldn() 18-device LRU eviction (18 SET, 3 REMOVE)
[PASS] T10a (R1): Polled failed reset isolated via MCA POS2 -> offline, DMA unloaded, done
[PASS] T10b (R1): Unisolated polled reset failure retains DMA and halts via explicit panic
[PASS] T11 (R2): Missing delayed ABORT ack escalates via bounded timer and recovers LDN
[PASS] T12 (R2): HW_FAIL during ldn_abort_ack_pending escalates to HBA reset
[PASS] T13: LDN reused during polled scsipi_done() leaves new request untouched
[PASS] T14 (R6): ASSIGN timeout resets/offlines HBA; stale IMM_OK cannot validate next mapping
[PASS] T15 (R9): Offline adapter returns 0 on shared IRQ with 0xFF bus without touching registers
[PASS] T16: Draining timeout callout with early IMM_OK leaves no spurious reset or timer
[PASS] T17: Draining timeout callout with missing ACK arms bounded timer and escalates
ALL 18 PRODUCTION DRIVER REGRESSION TESTS PASSED.
==> [3/4] Production 86Box emulator regression suite (scsi_corvette.c) [CC=cc]
[PASS] E1 (H1a): READ CAPACITY (8B) -> READ(10) (512B) transfers full 512B (resid=0)
[PASS] E2 (H2): 64 KB S/G BUSY reports payload residual=65536 (not 136)
[PASS] E3 (H1b): Short DATA OUT (256B < 512B) rejected without phase1 commit
[PASS] E4 (C2): Production emulator sequences pending 0x10 then delayed 0xA0
[PASS] E5 (R3): Short DATA OUT without SUPPRESS_SHORT rejected without phase1 commit
[PASS] E6: Busy LDN rejects second SCB with SEQ_ERR (0xF0) and preserves pending cmd
[PASS] E7 (R7): POS2 disable & BCR DMA=0 halt pending DMA with zero guest RAM writes
[PASS] E8 (R8a): SET_LDN against active write rejected; original target 4 preserved
[PASS] E9 (R8b): REMOVE_LDN against active cmd rejected; succeeds after completion
ALL 9 PRODUCTION EMULATOR REGRESSION TESTS PASSED.
==> [4/4] Combined production driver <-> emulator integration suite [CC=cc]
[PASS] I1: Full corv_mca_attach() on live scsi_corvette.c (id=7, 16 targets, irq=14, mca32_bus_dma_tag)
[PASS] I2: Polled READ CAPACITY(10) via dynamic ASSIGN (256 sectors x 512B)
[PASS] I3: Interrupt-driven 4 KB WRITE(10) + READ(10) round-trip verified
[PASS] I4: Wide target 11 (pun[3]=1) + LUN 3 WRITE/READ round-trip verified
[PASS] I5: Full 65,536-byte >16MB unaligned 17-seg S/G DMA WRITE+READ verified
[PASS] I6: Live emulator CHECK CONDITION -> driver XS_BUSY + SCSI_CHECK (resid=512)
[PASS] I7: Concurrent 2-byte write serialized by driver; zero erratum traps
[PASS] I8: Live timeout -> ABORT -> IMM_OK recovery leaves adapter healthy
[PASS] I9 (R12): Round-robin LDN completion serves target 11 in 1 tick(s) under LDN 0 load
ALL 9 COMBINED DRIVER-EMULATOR INTEGRATION TESTS PASSED.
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

### 3. Self-Booting Live ISO Serial-Console Smoke Test (`netbsd-corvette-i386.iso`)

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

### 4. Stage 2 Full-System 86Box Validation (`S2.1`–`S2.8` ALL PASS)

Executed end-to-end inside a patched Stage 2 86Box (`ibmps2_m80_type3`, i486DX-25, 32 MB RAM, `scsicard_1 = corvette` at MCA slot 3 / I/O `0x3540` / IRQ 14 / SCSI ID 7) running `NetBSD 11.99.11 (PS2_CORVETTE)` (`driver/PS2_CORVETTE`, 3.0 MB lean PS/2 MCA kernel) with three SCSI disks on `corv0`: target 0 (`sd0`, 128 MB live NetBSD rootfs), target 4 (`sd1`, 64 MB disposable disk), and Wide target 11 (`sd2`, 64 MB disposable disk).

| Stage | Acceptance Criteria | Result |
| :--- | :--- | :--- |
| **S2.1 — Build** | Patched 86Box builds cleanly (`[1233/1233]`) and `corvette` is selectable | **PASS** |
| **S2.2 — MCA Configuration** | POS2 enabled, I/O `0x3540`, adapter ID `0x8EFC`, host ID 7, IRQ 14 | **PASS** |
| **S2.3 — Kernel Attachment** | `corv0`, 32-bit zero-copy DMA (`mca32_bus_dma_tag`), `scsibus0`, `sd0`/`sd1`/`sd2` detected | **PASS** |
| **S2.4 — Read Verification** | Exact disk geometry/capacity (`disklabel`), repeatable 4 MB raw `dd \| sha256` and `/netbsd` hashes match identically | **PASS** |
| **S2.5 — Filesystem Creation** | Disposable target 4 (`sd1`) & Wide target 11 (`sd2`) labeled (`disklabel -R`), formatted (`newfs -O 2`), mounted cleanly | **PASS** |
| **S2.6 — Sustained I/O** | Mixed 64 KB S/G (`3.91 MB/s`), 512 B (`510 KB/s`), 4 MB copy (`3.35 MB/s`), and 1/2/3-byte writes match byte-for-byte (`cmp`/`sha256`); zero erratum traps | **PASS** |
| **S2.7 — Multi-Target Stress** | Concurrent background R/W workers across targets 0, 4, and Wide target 11 (`CONCURRENT_RC=0/0`, `NO_CORV_ERRORS` in `dmesg`, zero starvation/timeouts) | **PASS** |
| **S2.8 — Persistence** | Full cold power-cycle of 86Box, fresh NetBSD boot, `fsck_ffs -fy` clean (`0.0% fragmentation`) on both `sd1a` (26 files) & `sd2a` (19 files), remount, all `cksum` & `sha256` match | **PASS** |

Live NetBSD 11.99.11 Stage 2 86Box serial console capture (S2.3 / S2.7 / S2.8):

```text
[   1.0000000] NetBSD 11.99.11 (PS2_CORVETTE) #0: Mon Dec 14 22:01:43 UTC 2026
[   1.0000000] total memory = 32380 KB
[   1.0000000] avail memory = 28564 KB
[   1.0000030] mca0 at mainbus0
[   1.0000030] mca0 slot 1: product 0x71d0 not configured
[   1.0000030] edc0 at mca0: slot 2 irq 14 drq 3: IBM ESDI Fixed Disk Controller
[   1.0000030] corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7: IBM SCSI-2 Fast/Wide (Corvette)
[   1.0000030] corv0: GET_POS_INFO: id=0x8efc irq=14 pos4b=0x08 puns=16 luns=8 ldns=15 buses=1 conn=32-bit
[   1.0000030] corv0: 32-bit zero-copy DMA (32 S/G segments)
[   1.0000030] scsibus0 at corv0: 16 targets, 8 luns per target
[   1.0115972] scsibus0: waiting 2 seconds for devices to settle...
[   3.0209311] sd0 at scsibus0 target 0 lun 0: <86Box, 86B_HD01, 3.50> disk fixed
[   3.0509357] sd0: 128 MB, 512 cyl, 16 head, 32 sec, 512 bytes/sect x 262144 sectors
[   3.1013781] sd1 at scsibus0 target 4 lun 0: <86Box, 86B_HD02, 3.50> disk fixed
[   3.1309671] sd1: 65536 KB, 256 cyl, 16 head, 32 sec, 512 bytes/sect x 131072 sectors
[   3.1909688] sd2 at scsibus0 target 11 lun 0: <86Box, 86B_HD03, 3.50> disk fixed
[   3.2209559] sd2: 65536 KB, 256 cyl, 16 head, 32 sec, 512 bytes/sect x 131072 sectors
[   3.3409342] boot device: sd0
[   3.3513878] root on sd0a dumps on sd0b
[   3.3909400] root file system type: ffs

# fsck_ffs -fy /dev/rsd1a && fsck_ffs -fy /dev/rsd2a ...
** /dev/rsd1a
** File system is already clean
26 files, 20842 used, 40653 free (5 frags, 5081 blocks, 0.0% fragmentation)
** /dev/rsd2a
** File system is already clean
19 files, 10670 used, 50825 free (1 frags, 6353 blocks, 0.0% fragmentation)
S28_COLD_BOOT_PERSISTENCE_PASS
# RC_S28_PERSIST=0
=== 86box.log erratum/error check ===
No erratum/error entries in 86box.log
```

> **Upstream NetBSD PS/2 Bootloader Fix (`INT 15h AH=0xC7`) — Applied & Verified**: During Stage 2 bring-up on the emulated IBM PS/2 Model 80 Type 3, we independently hit and traced the same 23-year-old NetBSD `/boot` stack-buffer overflow (`bufps2` = 64 bytes vs IBM's 66/68-byte `INT 15h AH=0xC7` memory-map table in `getextmemx.c`, clobbering saved `%ebx` / `marks[]` so `startprog()` jumps to `0x00000000`) that Dave W. Plummer independently diagnosed on a physical IBM PS/2 Model 95. The fix (`__pad[38]` -> 72 bytes, zero-init, plus `dta[0] <= 15 * 1024` / `dta[1]` bounds checks guarding against unconfigured-NVRAM `0x3fffc0` wraparound) is now included in [`driver/netbsd-mca-tree.patch`](driver/netbsd-mca-tree.patch), staged by `build-test-iso.sh`, and verified end-to-end in Stage 2 86Box (`S28_COLD_BOOT_PERSISTENCE_PASS` with native unblocked `INT 15h AH=0xC7`). See [`docs/PS2_BOOT_INT15_C7_BUG.md`](docs/PS2_BOOT_INT15_C7_BUG.md) for the full trace and real-hardware Stage 3 notes (`fdc0` IRQ 6 and SCSI synchronous transfer).

## Roadmap

1. **Stage 1 (Spock Bring-Up)** — *Completed*: Match both Spock (`0x8EFF`/`0x8EFE`) and Corvette (`0x8EFC`) in `mca_match()` and validate `bus_dma(9)`, shared `IST_LEVEL` interrupts, dynamic LDN `ASSIGN`, and `scsipi(9)`.
2. **Stage 2 (Corvette Emulation & Full-System Validation)** — *Completed (`S2.1`–`S2.8` PASS)*: Patched 86Box with `scsi_corvette.c` (`0x8EFC`, extended POS, 16-target Wide, `IM_GET_POS_INFO`, 32-segment S/G DMA, erratum trap, round-robin LDN scheduling) and validated live NetBSD 11.99.11 boot, root-on-Corvette, `newfs`, concurrent multi-target R/W stress (targets 0/4/11), and cold-reboot `fsck_ffs` persistence.
3. **Stage 3 (Real Hardware Validation)** — *Ready*: Boot `PS2_CORVETTE` / `netbsd-corvette-i386.iso` with `options SCSIDEBUG` diagnostic logging on physical IBM PS/2 Model 90/95 and RS/6000 7012 hardware (starting with read-only media before writable disk tests).

