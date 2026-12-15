# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — NetBSD Driver & 86Box Harness

Development workspace for a NetBSD-current (`i386`, endian-clean for `rs6000`) MCA SCSI host bus adapter driver (`corv(4)`) targeting the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`) and IBM SCSI-2 Differential Fast/Wide Adapter/A ("Corvette Turbo"), alongside a clean-room Rev `0x77` microcode specification and a two-stage 86Box emulation harness.

| Area | Status | Notes |
| :--- | :--- | :--- |
| **Driver Architecture** | Mature | Interrupt-driven (`IST_LEVEL`) + polled (`XS_CTL_POLL`), 15 openings, dynamic 15-LDN LRU allocator |
| **DMA & Errata** | Verified | 32-bit zero-copy `mca32_bus_dma_tag` (17 S/G segments, 24-bit fallback) + 1/2/3-byte write erratum barrier |
| **Firmware Ground Truth** | Clean-room Rev `0x77` | Exact `GET_POS_INFO`, `REMOVE_ALL` / `ASSIGN` Bit 28, single-IRQ `ABORT`/`RESET`, `0x3F → 0x0F` POST drain |
| **Fault Containment** | 4-Tier + HBA Resync | `ABORT` → Device Reset → Soft Adapter Reset → Hardware Reset → MCA `POS2` slot isolation (`F7`–`F10` resolved) |
| **Observability** | Built-In | 9 `evcnt(9)` counters, VPD1 + rev banner, `SCB 0x07` HBA TSB readback, `hw.corvN.*` sysctls, live `SCB 0x2A` `ldn_audit` |
| **Dual-Bus Emulation** | Host + Live VM (`96/96`) | Both `scsibus0` (Internal) and `scsibus1` (External) verified in 86Box with cold-reboot read-only `fsck_ffs -fn` |
| **Physical Hardware** | **Testers Wanted** | Seeking IBM PS/2 Model 90/95, 8590/8595, 9576/9577, 9585, and PC Server 500 owners with `0x8EFC` HBAs |

---

## Call for Hardware Testers (IBM PS/2 & `0x8EFC` Corvette Owners Wanted!)

`corv(4)` has passed **96/96** host-side protocol, production-driver, production-emulator, and combined integration tests (under GCC, Clang, and ASan/UBSan) as well as full-system NetBSD 11.99.11 Stage 1 Spock (`0x8EFF`) and Stage 2 dual-bus Corvette (`0x8EFC`) validation in 86Box. **We now need testers who own real Micro Channel hardware and an IBM Corvette HBA to help qualify Stage 3 on physical silicon.**

### Hardware Configurations Needed
- **Systems**: IBM PS/2 **Model 90 / 95** (`8590`, `8595`, `9590`, `9595`), **Model 76 / 77** (`9576`, `9577`), **Model 85** (`9585-K/N` integrated Type 2 planar Corvette), **PC Server 500**, or any 32-bit MCA PS/2 supporting `@8EFC.ADF` (8 KB NVRAM). *(Regression logs from IBM "Spock" `0x8EFF`/`0x8EFE` owners on Model 80/90/95 are also welcome!)*
- **Adapters (`MCA ID 0x8EFC`)**:
  - Single-Ended **IBM PS/2 SCSI-2 Fast/Wide Adapter/A** ("Corvette", e.g., FRU `92F0160`)
  - High-Voltage Differential **IBM SCSI-2 Differential Fast/Wide Adapter/A** ("Corvette Turbo" / Enhanced DE, e.g., FRU `52G3380`)
  - Any microcode revision (`Rev 7.1`, `Rev 7.7` / `0x077`, `Rev C9`, or earlier) and either `@8EFC.ADF` bus mode (**`Separate`** factory default or **`Combined`**)
- **Targets**: Physical 8-bit Narrow or 16-bit Wide SCSI-2 hard drives, SCSI CD-ROMs, tape/removable drives, external enclosures, or solid-state SCSI emulators (ZuluSCSI / BlueSCSI).

### Safe Hardware Test Protocol
1. **Boot Read-Only First (Zero Risk to Existing Disks)**:
   - Build (or request via GitHub Issues) the single-disk **1.44 MB** (`build-test-floppy.sh`) or **2.88 MB ED** (`FLOPPY_KB=2880 build-test-floppy.sh`, retains full DDB symbols) boot floppy or bootable CD-ROM ISO (`build-test-iso.sh`). Both already contain the patched NetBSD `/boot` (`INT 15h AH=0xC7` stack-overflow fix).
   - Disconnect irreplaceable disks or hardware write-protect your target media. On **PS/2 Model 95**, pick the boot menu entry with **`userconf disable fdc`** (avoids the NetBSD ISA `fdc0` level-triggered IRQ 6 probe hang) or **`Serial com0 9600`** to log over null-modem serial.
2. **Collect One-Shot Telemetry**:
   - At the shell prompt, capture serial output or screen photos of:
     ```sh
     dmesg | grep -E 'mca0|corv0|scsibus|sd|cd|st'
     sysctl hw.corv0
     vmstat -e | grep corv0
     dd if=/dev/rsd0d of=/dev/null bs=65536 count=64
     ```
   - `corv0` automatically decodes firmware revision, Extended POS, DMA pacing, Flash VPD1, slot width (`32-bit zero-copy` vs `24-bit bounce-safe`), and live hardware-to-driver LDN table parity (`hw.corv0.ldn_audit`).
3. **Writable Qualification (Disposable / Sacrificial Media Only!)**:
   - Only after read-only verification succeeds — and **strictly on a spare disk or disposable ZuluSCSI SD image clone** — test `newfs`, large file copies + `sha256`, clean shutdown (`halt`, exercising `corv_shutdown()`), cold power-cycle, and forced read-only `fsck_ffs -fn`.
   - *ZuluSCSI RP2040 tip*: If an RP2040 target stalls during `10 MB/s` Fast synchronous writes (`dev_err=0x01 cmd_err=0x24`), run `sysctl -w hw.corv0.nosync=1` to clear Corvette's cached SDTR state live from NetBSD without pulling the SD card or editing `zuluscsi.ini`.
4. **How to Report Results**:
   - Open an issue on [**`jfabienke/corvette-netbsd` Issues**](https://github.com/jfabienke/corvette-netbsd/issues) with your PS/2 model, CPU/RAM complex, Corvette FRU & firmware revision, `@8EFC.ADF` configuration (`Separate` vs `Combined`), attached SCSI targets, and serial log or CRT/LCD photos.

---

## Key Features (`corv_mca.c` & Stage 2 `scsi_corvette.c`)

- **Interrupt-driven + polled I/O**: Shared `IST_LEVEL` MCA interrupts with `BSR_BUSY` / `0xFF` floating-bus guards and `IM_EOI` (`0xE0`), plus full `XS_CTL_POLL` polled completion for early boot and crash dumps.
- **True 32-bit zero-copy bus-master DMA**: Adds `mca32_bus_dma_tag` (zero bounce copies up to 4 GB on 32-bit MCA slots confirmed only after validating adapter ID, `pos_2`, `connector_size` sentinel `0x0077` vs `0x1077`, and Rev `0x77` header bounds in `GET_POS_INFO`, with conservative 24-bit fallback whenever slot capability is uncertain or on 16-bit slots / Spock) and `17` scatter-gather (`IM_POINTER_TO_LIST`) segments per LDN (matching Rev `0x77`'s exact `0x88`-byte hardware limit while mapping unaligned 64 KB `MAXPHYS` transfers in a single SCB with zero copies).
- **Full `scsipi(9)` pass-through & erratum mitigation**: Supports all SCSI-2 device classes (`sd` fixed/removable disks, `cd` CD-ROMs, `st` tape, `ss` scanners, `scsictl`) via `0x241F` Long SCB with automatic `sc_erratum_barrier` serialization of 1-, 2-, and 3-byte `DATA OUT` transfers to prevent the Corvette concurrent short-write hardware erratum.
- **Dynamic 15-LDN LRU mapping & true Dual-Bus Separate/Combined Mode**: Maps up to **2 independent 16-target Wide channels × 8 LUNs** (`scsibus0` internal + `scsibus1` external with independent Bus 0/1 host SCSI IDs and `ASSIGN` Bit 28 `0x10000000` bus routing in `@8EFC.ADF`'s factory-default Separate Mode when `pos_4b & 0x08`, or 1 channel × 8 targets in Combined Mode) across the adapter's 15 target LDNs (`0x0–0xE`), issuing a single `REMOVE_ALL` (`Bit 23 = 1`) on Corvette attach/reset and direct idle-LDN overwrite (`CORV_ASSIGN_SET`) during LRU eviction so active I/O never hits `0xCF`.
- **Safe 4-tier timeout escalation, HBA resynchronization & PMF shutdown**:
  ```text
  Command timeout
      └── Phase 1: IM_ABORT (0x040F)           [halts single LDN DMA, preserves all peers]
            └── Phase 2: Device Reset (0x0400) [resets single target LDN, preserves peers]
                  └── Phase 3: Soft Adapter Reset (0x0400 on LDN 0xF -> 0xAF)
                        └── Phase 4: BCR Hardware Reset (0x0F / transient 0x3F->0x0F drain)
                              └── Terminal: MCA POS2 Slot Isolation (retains DMA if unisolated)
  ```
  Retains caller `bus_dmamap_t` ownership until hardware DMA quiescence is proven, resynchronizes the HBA (`corv_hba_reset_locked()`) if any submitted `LDN 0xF` control command times out so a stale `0xAF` can never validate a rejected mapping, restores user `pacing`/`fw_timeout` across hardware resets, preserves original SCSI status (`SCSI_CHECK` → `XS_BUSY`) when a completed SCB races `IM_ABORT`, and registers a `pmf_device_register1()` shutdown hook (`corv_shutdown()`).
- **Hardware telemetry, `evcnt(9)`, `sysctl` & live LDN-map audit**: Attaches 9 `evcnt(9)` hardware health counters visible via `vmstat -e` (`dma_retries`, `dma_errors`, `scsi_parity`, `fw_timeouts`, `aborts`, `dev_resets`, `soft_resets`, `hw_resets`, `ldn_evictions`), decodes microcode revision (`rev 0x077`), Extended POS config, DMA pacing, and Flash VPD1 on attach, performs `SCB 0x07` HBA TSB readback on rejected immediate commands under `sc_debug`, supports `cf_flags` (`0x01`/`0x02`/`0x04`) & `ADAPTER_REQ_SET_XFER_MODE`, and exposes live `hw.corvN.{debug,nosync,nodisconnect,pacing,fw_timeout,ldn_audit}` sysctls.
- **Big-endian wire-format portability (`rs6000` groundwork)**: Strictly little-endian wire structures (`htole16`/`htole32`/`le16toh`/`le32toh`) across `corv_scb`, `corv_sge`, `corv_tsb`, and `corv_pos_info`, alongside a draft `GENERIC_CORVETTE_RS6000` config (pending machine-independent MCA `bus_dma(9)` support in NetBSD's `rs6000` port).

### Comparison with `davepl/Corvette` (`ibmsc`)

Dave W. Plummer independently brought up NetBSD 11.1 on a physical 64 MiB IBM PS/2 Model 95 using his experimental [`davepl/Corvette`](https://github.com/davepl/Corvette) (`ibmsc`) driver, confirming three real-machine PS/2 Model 95 boot behaviors (`getextmemx.c` `INT 15h AH=0xC7` stack overflow, `fdc0` IRQ 6 hang, and RP2040 ZuluSCSI `10 MB/s` Fast-sync write errors `SCB 0x1c82, status 00/0c, error 01/24` — decoded by our Rev `0x77` TSB table as `CORV_DEV_ERR_BUS_RESET` + `CORV_CMD_ERR_BUS_HUNG`). The two implementations target different scopes:

| Capability | `davepl/Corvette` (`ibmsc`) | `corv(4)` (`driver/corv_mca.c`) |
| :--- | :--- | :--- |
| **Adapters** | Corvette `0x8EFC` only | Corvette `0x8EFC` + Spock `0x8EFF` / `0x8EFE` |
| **Execution & Openings** | Polled only (`SCSIPI_ADAPT_POLL_ONLY`, IRQ masked), `1` opening | Interrupt-driven (`IST_LEVEL` + `IM_EOI`) + `XS_CTL_POLL`, `15` openings |
| **DMA Path** | Single `< 16 MiB` bounce buffer (`65,024 B`); CPU `memcpy` on all I/O; 64 KiB split into 2 SCBs | **32-bit zero-copy DMA** (`mca32_bus_dma_tag` up to 4 GB) + **17-entry hardware S/G** (single SCB, zero `memcpy`) |
| **Bus Mode (`@8EFC.ADF`)** | Combined Mode only (1 bus, IDs `0..7`, `LUN 0`); **fails attach in factory-default Separate Mode** | **Both Separate Mode** (`scsibus0` + `scsibus1`, 16 Wide IDs × 8 LUNs each, `ASSIGN` Bit 28) **and Combined Mode** |
| **Device & CDB Support** | 512-byte fixed disks only (hides CD-ROMs/removable media; blocks `MODE SELECT` & `SCIOCCOMMAND`) | Full `scsipi(9)` CDB pass-through (`sd`, `cd`, `st`, `ss`, `scsictl`) with 1/2/3-byte write erratum serialization |
| **Sync Quirk Control** | Requires offline `zuluscsi.ini` `MaxSyncSpeed = 0` edit | Live NetBSD control via `sysctl hw.corv0.nosync=1` (`0x0040` + `0x040C` SDTR cache clear) & `cf_flags` |
| **Timeout Recovery** | Quarantines adapter offline until power-off (`dead = true`, `BCR = 0`) | 4-tier escalation (`ABORT` → Device Reset → Soft Reset → HW Reset → `POS2` isolation) |
| **Telemetry & Audit** | Error hex dump on failure | 9 `evcnt(9)` counters, VPD1/rev decode, `SCB 0x07` TSB readback, `SCB 0x2A` live `ldn_audit`, `pmf` shutdown |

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

Compiles and executes the wire-protocol suite and the **actual production** `driver/corv_mca.c` and `harness/stage2-corvette/scsi_corvette.c` code with `-Wall -Wextra -Werror` (`CC="${CC:-cc}"`, verified **96/96 PASS** clean under GCC, Clang, and ASan/UBSan; zero external `refs/` required):

```text
$ ./harness/unit-test/run-tests.sh
==> [1/4] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=cc]
ALL 13 CORVETTE SAFETY, CONCURRENCY & PROTOCOL TESTS PASSED.
==> [2/4] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=cc]
[PASS] T1..T24 (reset/DMA/abort/callout/LRU/POS2/R1-R14/F1-F6/cf_flags/PMF)
[PASS] T25..T33 (Tiers 1-3: TSB/4-tier/nosync/sc_stats/VPD1/SCB-0x07/pacing/fw_timeout/ldn_audit)
[PASS] T34..T37 (C1/H2/H3/M2: HBA timeouts, nosync/SET_XFER_MODE, CMD_FAIL abort, reset restore)
[PASS] T38 (F7/F8/F10): Transient 0x3F->0x0F POST drain, Spock CMD_FAIL abort & F10 pacing->ASSIGN verified
ALL 39 PRODUCTION DRIVER REGRESSION TESTS PASSED.
==> [3/4] Production 86Box emulator regression suite (scsi_corvette.c) [CC=cc]
[PASS] E1..E19 (H1-H2/R3-R16/F1-F6/dual-bus/FIFO/17-SG/CDB/Tiers 1-3)
[PASS] E20..E22 (H4a-c: late CMD_RESET/SCB drop, 64-bit S/G & 16-bit DMA limits, EOI/0xF0/ASSIGN guards)
[PASS] E23 (F7): Transient 0x3F -> 0x0F POST FIFO sequence verified across EOI
ALL 23 PRODUCTION EMULATOR REGRESSION TESTS PASSED.
==> [4/4] Combined production driver <-> emulator integration suite [CC=cc]
[PASS] I1..I18 (attach/64KB-17SG/Wide/erratum/RR/dual-bus/LRU/abort-race/Tiers 1-3)
[PASS] I19..I20 (H2/H3a/H4a: post-HW-reset pacing/timeout restore, CHECK CONDITION & CMD_RESET races)
[PASS] I21 (F7/F9): Transient 0x3F->0x0F POST recovery stays online + dual-bus R/W + LDN audit=0
ALL 21 COMBINED DRIVER-EMULATOR INTEGRATION TESTS PASSED.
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
- **Single-Disk PS/2 Floppies (`harness/stage3-release/build-test-floppy.sh`)**: Packages `bootxx_ustarfs`, freshly built patched `/boot`, `boot.cfg` (VGA, Model 95 `disable fdc`, single-user + DDB `-sv`, Serial com0), and gzip-9 `PS2_CORVETTE` into a single bootable `ustarfs` image — `FLOPPY_KB=1440` (default, stripped) or `FLOPPY_KB=2880` (full DDB symbols), with byte-for-byte archive verification.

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
- **Stage 2 Hardened Acceptance (`harness/stage2-corvette/vm/run_stage2_acceptance.py`)**: Executed inside patched Stage 2 86Box (`ibmps2_m80_type3`, i486DX-25, 32 MB RAM, `scsicard_1 = corvette` at MCA slot 3 / I/O `0x3540` / IRQ 14 / SCSI ID 7) running `NetBSD 11.99.11 (PS2_CORVETTE)` with native unblocked `INT 15h AH=0xC7` and **four SCSI disks across both Corvette buses**: `scsibus0` target 0 (`sd0`, 128 MB live NetBSD rootfs), `scsibus0` target 4 (`sd1`, 64 MB disposable disk), `scsibus0` Wide target 11 (`sd2`, 64 MB disposable disk), and **External Bus 1 `scsibus1` target 4** (`sd3`, 64 MB disposable disk verifying overlapping target-ID non-aliasing and live `hw.corv0.ldn_audit = 0`).
- **Stage 2 Live-Kernel Fault Injection & PMF Shutdown (`harness/stage2-corvette/vm/run_fault_inject.py`)**: Boots `PS2_CORVETTE` with `CORV_FAULT_INJECT=1`, injecting live one-shot `SCSI_BUSY`, `CHECK CONDITION` (`REQUEST SENSE`), and a real 60-second `corv_timeout()` + `IM_ABORT_IMM_CMD` hang mid-I/O on target 4, verifying byte-for-byte 1 MB write+readback integrity, clean read-only `fsck_ffs -fn`, and clean `halt` quiesce via `pmf_device_register1()` (`corv_shutdown()`).

| Stage | Acceptance Criteria | Result |
| :--- | :--- | :--- |
| **S1 — Spock Smoke** | Upstream 86Box `spock` (`0x8EFF`) attaches as `corv0`, selects 24-bit DMA, mounts `sd0a`, toggles `hw.corv0.nosync`, R/W verified | **PASS** |
| **S2.1 — Build** | Patched 86Box (with FIFO IRQ queue & Rev `0x77` dual-bus `corvette`) builds cleanly and is selectable | **PASS** |
| **S2.2 — MCA Configuration** | POS2 enabled, I/O `0x3540`, adapter ID `0x8EFC`, host IDs `7/7`, IRQ 14 | **PASS** |
| **S2.3 — Kernel Attachment** | `corv0`, decoded Rev `0x077` / VPD1 / config banner, 32-bit zero-copy DMA (`mca32_bus_dma_tag`, `17 S/G`), dual-bus `scsibus0` (`sd0`/`sd1`/`sd2`) + `scsibus1` (`sd3` at `1:04`) detected with native `INT 15h AH=0xC7` | **PASS** |
| **S2.4 — Read Verification** | Exact disk geometry/capacity (`disklabel`), repeatable 4 MB raw `dd \| sha256` and `/netbsd` hashes match identically | **PASS** |
| **S2.5 — Filesystem Creation** | Disposable `scsibus0` target 4 (`sd1`), Wide target 11 (`sd2`), and `scsibus1` target 4 (`sd3`) labeled (`disklabel -R`), formatted (`newfs -O 2`), mounted cleanly | **PASS** |
| **S2.6 — Sustained I/O & Erratum** | Mixed 64 KB S/G (`3.93 MB/s`), 512 B (`510 KB/s`), 4 MB copy (`3.35 MB/s`), and **15 genuine 1-, 2-, and 3-byte `SCIOCCOMMAND` DATA OUT writes** (`corv_shortwrite`) concurrently with 64 KB `dd` across `scsibus0` & `scsibus1` confirmed serialized (`active=0`) in `86box.log` with zero erratum traps | **PASS** |
| **S2.7 — Multi-Target & Dual-Bus** | Concurrent R/W across `scsibus0` targets 0, 4, 11 and `scsibus1` target 4 (`0:04` vs `1:04` non-aliasing verified, `hw.corv0.ldn_audit = 0`, strict negative `dmesg` error check `CORV_DMESG_CLEAN_OK`) | **PASS** |
| **S2.8 — Persistence** | Full cold power-cycle of 86Box, fresh NetBSD boot, **forced read-only `fsck_ffs -fn` (NO WRITE)** clean (`0.0% fragmentation`, zero repairs) on `sd1a`, `sd2a`, and `sd3a`, remount, all `cmp`/`cksum`/`sha256` match | **PASS** |
| **S2.9 — Live Faults & Shutdown** | Live-kernel `SCSI_BUSY`, `CHECK CONDITION`, 60s `corv_timeout()` + `IM_ABORT_IMM_CMD` recovery mid-I/O, 1 MB R/W `cmp`, `fsck_ffs -fn` clean, and clean `pmf corv_shutdown()` `halt` (`scsibus1` + `scsibus0` detached) | **PASS** |

Live NetBSD 11.99.11 hardened Stage 2 acceptance capture (`run_stage2_acceptance.py`):

```text
[   1.0000000] NetBSD 11.99.11 (PS2_CORVETTE) #9: Tue Dec 15 12:34:00 UTC 2026
[   1.0000000] total memory = 32380 KB
[   1.0000000] avail memory = 28552 KB
[   1.0000030] corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7: IBM SCSI-2 Fast/Wide (Corvette)
[   1.0000030] corv0: rev 0x077, separate bus, int:wide ext:wide ext-5MB/s, pacing 100%
[   1.0000030] corv0: VPD: VPD1 IBM SCSI-2 F/W CORVETTE REV77
[   1.0000030] corv0: GET_POS_INFO: id=0x8efc irq=14 pos4b=0x08 puns=30 luns=32 ldns=16 cap=0x0001 conn=0x0077 (32-bit) bus=2 id=7/7
[   1.0000030] corv0: 32-bit zero-copy DMA (17 S/G segments)
[   1.0000030] scsibus0 at corv0 channel 0: 16 targets, 8 luns per target
[   1.0000030] scsibus1 at corv0 channel 1: 16 targets, 8 luns per target
[   3.0209311] sd0 at scsibus0 target 0 lun 0: <86Box, 86B_HD01, 3.50> disk fixed
[   3.1115954] sd1 at scsibus0 target 4 lun 0: <86Box, 86B_HD02, 3.50> disk fixed
[   3.2109549] sd2 at scsibus0 target 11 lun 0: <86Box, 86B_HD03, 3.50> disk fixed
[   3.4501120] sd3 at scsibus1 target 4 lun 0: <86Box, 86B_HD04, 3.50> disk fixed
[   3.5113039] root on sd0a dumps on sd0b

# /usr/local/bin/corv_shortwrite /dev/rsd1d 5  (concurrent with dd on /dev/rsd2d & /dev/rsd3d)
CORV_SHORTWRITE_OK dev=/dev/rsd1d lengths=1,2,3
[PASS] 86box.log verified genuine serialized 1-, 2-, and 3-byte SCSI DATA OUT (0 traps)
hw.corv0.ldn_audit = 0

# (After full cold power-cycle) fsck_ffs -fn /dev/rsd1a && fsck_ffs -fn /dev/rsd2a && fsck_ffs -fn /dev/rsd3a
** /dev/rsd1a (NO WRITE) -> File system is already clean
** /dev/rsd2a (NO WRITE) -> File system is already clean
** /dev/rsd3a (NO WRITE) -> File system is already clean
hw.corv0.ldn_audit = 0
STAGE2_HARDENED_ACCEPTANCE_PASS
CORV_DMESG_CLEAN_OK
=== STAGE 2 HARDENED ACCEPTANCE SUITE: ALL CHECKS PASSED ===
```

> **Upstream NetBSD PS/2 Bootloader Fix (`INT 15h AH=0xC7`) — Applied & Verified**: During Stage 2 bring-up on the emulated IBM PS/2 Model 80 Type 3, we independently hit and traced the same 23-year-old NetBSD `/boot` stack-buffer overflow (`bufps2` = 64 bytes vs IBM's 66/68-byte `INT 15h AH=0xC7` memory-map table in `getextmemx.c`, clobbering saved `%ebx` / `marks[]` so `startprog()` jumps to `0x00000000`) that Dave W. Plummer independently diagnosed on a physical IBM PS/2 Model 95. The fix (`__pad[38]` -> 72 bytes, zero-init, plus `dta[0] <= 15 * 1024` / `dta[1]` bounds checks guarding against unconfigured-NVRAM `0x3fffc0` wraparound) is now included in [`driver/netbsd-mca-tree.patch`](driver/netbsd-mca-tree.patch), staged by `build-test-iso.sh` and `build-test-floppy.sh`, and verified end-to-end in Stage 2 86Box (`STAGE2_HARDENED_ACCEPTANCE_PASS` with native unblocked `INT 15h AH=0xC7`). See [`docs/PS2_BOOT_INT15_C7_BUG.md`](docs/PS2_BOOT_INT15_C7_BUG.md) for the full trace and real-hardware Stage 3 notes (`fdc0` IRQ 6 and SCSI synchronous transfer).

## Roadmap

1. **Stage 1 (Spock Bring-Up)** — *Completed*: Live 86Box smoke boot (`harness/stage1-spock/run_spock_smoke.py`) against upstream `scsi_spock.c` (`0x8EFF`) validating 24-bit bounce-safe DMA, `hw.corv0.*` sysctls, dynamic LDN `ASSIGN`, and root-on-`sd0a` R/W.
2. **Stage 2 (Corvette Emulation & Hardened Full-System Validation)** — *Completed (`S2.1`–`S2.9` PASS)*: Patched 86Box with `scsi_corvette.c` (`0x8EFC`, Rev `0x77` `GET_POS_INFO` & extended POS, Dual-Bus Separate vs. Combined Mode, `ASSIGN` Bit 28 + `REMOVE_ALL`, 17-segment S/G DMA, erratum trap, round-robin LDN scheduling, FIFO completion queue, and opt-in fault injection) validating live NetBSD 11.99.11 boot with native `INT 15h AH=0xC7`, dual `scsibus0`/`scsibus1` attachment, root-on-Corvette, `newfs`, real concurrent 1/2/3-byte `SCIOCCOMMAND` erratum serialization, live `SCSI_BUSY`/`CHECK CONDITION`/`corv_timeout()` + `IM_ABORT_IMM_CMD` recovery, `pmf corv_shutdown()` halt, and cold-reboot forced read-only `fsck_ffs -fn` persistence.
3. **Stage 3 (Real Hardware Validation — `i386` PS/2)** — *Ready — Testers Wanted*: Boot the byte-verified `PS2_CORVETTE` ISO (`build-test-iso.sh`) or single-disk 1.44 MB / 2.88 MB `ustarfs` floppy (`build-test-floppy.sh`, with patched `/boot`, `hw.corvN.*` sysctls, and Model 95 `userconf disable fdc` boot menu entry) on physical IBM PS/2 Model 90/95, 76/77, 85, and PC Server 500 hardware (see **Call for Hardware Testers** above; always start with read-only discovery before disposable writable media tests).
4. **Stage 4 (RS/6000 Porting Milestone)** — *Separate Milestone*: Wire-format endianness (`htole*`/`le*toh`) is in place, but NetBSD's `rs6000` port still lists machine-independent MCA `bus_dma(9)` support as outstanding before RS/6000 7012 hardware bring-up can proceed.

