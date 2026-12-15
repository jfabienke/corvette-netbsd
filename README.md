# IBM Corvette — NetBSD SCSI Driver

*Bringing IBM's flagship Micro Channel SCSI adapter back to life.*

The IBM SCSI-2 Fast/Wide Adapter/A, affectionately known as the **Corvette**, represents the pinnacle of IBM's Micro Channel SCSI adapter engineering. Designed for high-end IBM PS/2 workstations and servers, it combined 32-bit bus-master DMA, Fast/Wide SCSI, intelligent command processing and dual-bus capabilities in an adapter remarkably sophisticated for its era.

This project brings the Corvette to modern NetBSD with a native, clean-room-developed kernel driver, `corv(4)`, supporting both the Corvette family and its earlier predecessor, the IBM **Spock**.

But this is more than a driver.

Developed without access to physical PS/2 hardware, the project encompasses firmware reverse engineering, hardware architecture reconstruction, a dedicated 86Box device emulator, kernel integration, automated verification and bootable media for real-hardware testing.

The ambition is to make these remarkable pieces of IBM engineering usable again, while preserving their technical knowledge in an open, documented and reproducible form.

## Key Features

- **Native NetBSD integration** — A fully integrated `mca(4)` and `scsipi(9)` host bus adapter driver supporting disks, CD-ROMs, tape drives, scanners and arbitrary SCSI command pass-through.
- **32-bit bus-master DMA** — Zero-copy scatter-gather DMA across the full 4 GiB address space, with conservative 24-bit fallback for legacy Micro Channel slots.
- **True dual-bus Wide SCSI** — Independent internal and external SCSI buses, supporting up to 30 targets and eight LUNs per target.
- **Concurrent command processing** — Up to 15 outstanding commands, dynamic logical device allocation, shared interrupts and polled operation.
- **Hardware erratum mitigation** — Explicit protection against the Corvette's concurrent short-write data corruption defect.
- **Robust fault containment** — Progressive recovery from command aborts and device resets through adapter resets and electrical slot isolation, with DMA ownership preserved until hardware quiescence.
- **Runtime diagnostics and tuning** — Native kernel event counters, firmware and VPD identification, adapter error reporting, live configuration and hardware-state auditing.
- **Endian-clean architecture** — Explicit wire-format byte ordering, laying the groundwork for future big-endian IBM RS/6000 support.

## Supported Hardware

| IBM adapter | MCA ID | Status |
|---|---|---|
| SCSI-2 Fast/Wide Adapter/A — Corvette | `0x8EFC` | Implemented |
| SCSI-2 Fast/Wide Differential Adapter/A — Corvette Turbo | `0x8EFC` | Implemented |
| Integrated Corvette system-board controllers | `0x8EFC` | Implemented |
| SCSI Adapter/A — Spock family | `0x8EFF`, `0x8EFE` | Implemented |

## Beyond the Driver

The repository contains an entire development and verification ecosystem:

- **[Hardware architecture specification](docs/SPEC.md)** — A reconstruction of the adapter architecture, registers, command interface and DMA protocol.
- **[Clean-room firmware specification](docs/FIRMWARE_REV77_SPEC.md)** — A detailed analysis of the adapter's Intel 80C186-based Rev `0x77` microcode, including previously undocumented behavior and hardware errata.
- **[86Box Corvette emulation](harness/stage2-corvette/)** — A dedicated device model implementing dual SCSI buses, asynchronous command execution, DMA constraints, interrupt behavior and programmable fault injection.
- **[NetBSD PS/2 bootloader repair](docs/PS2_BOOT_INT15_C7_BUG.md)** — The discovery and correction of a 23-year-old stack-buffer overflow that prevented affected IBM PS/2 systems from booting NetBSD.
- **[Automated verification](harness/unit-test/)** — 96 deterministic tests against production driver and emulator code, complemented by full-system NetBSD testing, fault injection and filesystem integrity verification.
- **[Hardware test media](harness/stage3-release/)** — Bootable CD-ROM images and 1.44 MB and 2.88 MB floppy images for physical IBM PS/2 systems.

## From Emulation to Real Hardware

The driver has undergone extensive automated testing under GCC, Clang, AddressSanitizer and UndefinedBehaviorSanitizer, as well as end-to-end testing with NetBSD 11.99.11 running inside 86Box.

Physical hardware validation is the next frontier.

If you own an IBM PS/2 Model 90, Model 95, PC Server 500 or another Micro Channel system equipped with a Corvette or Spock adapter, your participation would be particularly valuable.

Test media, diagnostic facilities and technical documentation are provided to make real-hardware testing as accessible and reproducible as possible.

**Three decades later, there is still more to discover about Micro Channel.**

---

## Hardware Testing Quick-Start

1. **Boot Read-Only First (Zero Risk to Existing Disks)**:
   - Build (or request via [GitHub Issues](https://github.com/jfabienke/corvette-netbsd/issues)) a single-disk **1.44 MB** (`./harness/stage3-release/build-test-floppy.sh`) or **2.88 MB ED** (`FLOPPY_KB=2880 ./harness/stage3-release/build-test-floppy.sh`, retains full DDB symbols) boot floppy or bootable CD-ROM ISO (`./harness/stage3-release/build-test-iso.sh`). All media include the patched NetBSD `/boot` (`INT 15h AH=0xC7` fix).
   - Disconnect irreplaceable disks or hardware write-protect target media. On **PS/2 Model 95**, select the boot menu entry with **`userconf disable fdc`** (avoids the NetBSD ISA `fdc0` level-triggered IRQ 6 probe hang) or **`Serial com0 9600`** for null-modem logging.
2. **Collect Live or One-Shot Telemetry**:
   ```sh
   corvstat -a          # live 80x24 console dashboard (or corvstat -1 -a for snapshot)
   dmesg | grep -E 'mca0|corv0|scsibus|sd|cd|st'
   sysctl hw.corv0
   vmstat -e | grep corv0
   dd if=/dev/rsd0d of=/dev/null bs=65536 count=64
   ```
3. **Writable Qualification (Disposable / Sacrificial Media Only)**:
   - Only after clean read-only verification — and **strictly on a spare disk or disposable ZuluSCSI SD clone** — test `newfs`, large file copies + `sha256`, clean `halt`, cold power-cycle, and forced read-only `fsck_ffs -fn`.
   - *ZuluSCSI RP2040 tip*: If an RP2040 target stalls during `10 MB/s` Fast synchronous writes (`dev_err=0x01 cmd_err=0x24`), press `s` inside `corvstat` or run `sysctl -w hw.corv0.nosync=1` to clear Corvette's cached SDTR state live from NetBSD without editing `zuluscsi.ini`.
4. **Report Results**: Open an issue on [**`jfabienke/corvette-netbsd` Issues**](https://github.com/jfabienke/corvette-netbsd/issues) with your PS/2 model, CPU/RAM complex, Corvette FRU & firmware revision, `@8EFC.ADF` bus mode (`Separate` vs `Combined`), attached SCSI targets, and `corvstat -1 -a` / serial log or screen photos.

---

## Technical Reference & Verification

### 4-Tier Recovery Hierarchy

```text
Command timeout
    └── Phase 1: IM_ABORT (0x040F)           [halts single LDN DMA, preserves all peers]
          └── Phase 2: Device Reset (0x0400) [resets single target LDN, preserves peers]
                └── Phase 3: Soft Adapter Reset (0x0400 on LDN 0xF -> 0xAF)
                      └── Phase 4: BCR Hardware Reset (0x0F / transient 0x3F->0x0F drain)
                            └── Terminal: MCA POS2 Slot Isolation (retains DMA if unisolated)
```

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
| **Telemetry & Audit** | Error hex dump on failure | `corvstat(8)` live 80×24 console monitor, `hw.corv0.telemetry`, 9 `evcnt(9)` counters, VPD1/rev decode, `SCB 0x07` TSB readback, `SCB 0x2A` live `ldn_audit`, `pmf` shutdown |

### 1. Self-Contained Host Regression Suites (`./harness/unit-test/run-tests.sh`)

Compiles and executes the wire-protocol suite, the **actual production** `driver/corv_mca.c` and `harness/stage2-corvette/scsi_corvette.c` code, and `tools/corvstat/corvstat.c` with `-Wall -Wextra -Werror` (`CC="${CC:-cc}"`, verified **99/99 PASS** clean under GCC, Clang, and ASan/UBSan; zero external `refs/` required):

<p align="center">
  <img src="docs/assets/console-host-tests.svg" alt="Green-on-black CRT console showing all 5 host test suites (99/99 checks) passing" width="100%">
</p>

<details>
<summary>Plain-text console transcript</summary>

```text
$ ./harness/unit-test/run-tests.sh
==> [1/5] Wire-protocol & erratum suite (test_corv_protocol.c) [CC=cc]
ALL 13 CORVETTE SAFETY, CONCURRENCY & PROTOCOL TESTS PASSED.
==> [2/5] Production NetBSD driver regression suite (driver/corv_mca.c) [CC=cc]
[PASS] T1..T24 (reset/DMA/abort/callout/LRU/POS2/R1-R14/F1-F6/cf_flags/PMF)
[PASS] T25..T38 (Tiers 1-3, C1/H2/H3/M2, F7/F8/F10 POST 0x3F->0x0F & pacing->ASSIGN)
[PASS] T39: corv_fill_telemetry_locked() 440B ABI, LRU ranks, sample invalidation & fault-TSB latch
ALL 40 PRODUCTION DRIVER REGRESSION TESTS PASSED.
==> [3/5] Production 86Box emulator regression suite (scsi_corvette.c) [CC=cc]
[PASS] E1..E23 (H1-H4/R3-R16/F1-F7/dual-bus/FIFO/17-SG/CDB/Tiers 1-3/POST 0x3F->0x0F)
ALL 23 PRODUCTION EMULATOR REGRESSION TESTS PASSED.
==> [4/5] Combined production driver <-> emulator integration suite [CC=cc]
[PASS] I1..I21 (attach/64KB-17SG/Wide/erratum/RR/dual-bus/LRU/abort-race/Tiers 1-3/F7-F9)
[PASS] I22: End-to-end corv_telemetry + corvstat 80x24 frame verified (dual-bus/17-SG/0x1C2A parity)
ALL 22 COMBINED DRIVER-EMULATOR INTEGRATION TESTS PASSED.
==> [5/5] corvstat(8) console monitor build & 80x24 layout check [CC=cc]
[PASS] corvstat(8) compiled cleanly & verified <= 79x23 80-col console geometry
==> ALL 5 HOST TEST SUITES PASSED.
```

</details>

### 2. NetBSD-current (`i386`) Kernel Compilation & Linked Symbols (`GENERIC_CORVETTE`)

<p align="center">
  <img src="docs/assets/console-kernel-symbols.svg" alt="Green-on-black CRT console showing linked corv_ symbols in NetBSD GENERIC_CORVETTE kernel" width="100%">
</p>

<details>
<summary>Plain-text console transcript</summary>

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

</details>

### 3. Stage 1 Spock (`0x8EFF`) & Stage 2 Corvette (`0x8EFC`) Full-System 86Box Validation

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

<p align="center">
  <img src="docs/assets/console-stage2-boot.svg" alt="NetBSD 11.99.11 PS2_CORVETTE green-on-black CRT boot and Stage 2 acceptance console output" width="100%">
</p>

<details>
<summary>Plain-text console transcript</summary>

```text
[   1.0000000] NetBSD 11.99.11 (PS2_CORVETTE) #9: Tue Dec 15 12:34:14 UTC 2026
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
[   3.3416634] sd3 at scsibus1 target 4 lun 0: <86Box, 86B_HD04, 3.50> disk fixed
[   3.5867609] root on sd0a dumps on sd0b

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

</details>

### 4. Live 80×24 Console Telemetry Monitor ([`tools/corvstat/`](tools/corvstat/))

Bundled onto the Stage 3 test ISO (`/usr/sbin/corvstat`, standalone 32 KB static NetBSD/i386 binary with zero shared-library dependencies), `corvstat(8)` polls the passive `hw.corvN.telemetry` snapshot to display live dual-bus `MB/s` and `IOPS`, active openings, 1–17 S/G descriptor counts, short-write erratum serializations, all nine `evcnt(9)` counters, the latched fault TSB, and the 15-slot `SCB 0x1C2A` hardware-vs-driver LDN parity matrix on an 80×24 VGA or serial console:

<p align="center">
  <img src="docs/assets/console-corvstat.svg" alt="Green-on-black CRT console showing corvstat(8) live dual-bus telemetry and 15-LDN hardware parity matrix" width="100%">
</p>

<details>
<summary>Plain-text console transcript</summary>

```text
# /usr/sbin/corvstat -a
corv0 [MCA 0x8efc Rev 0x077] slot 3 io 0x3540 irq 14 | ONLINE 32b Zero-Copy
VPD: VPD1 IBM SCSI-2 F/W CORVETTE REV77 | Separate 2-Bus (IDs 7/7)
Sysctl  : pacing=100%  fw_timo=45s  nosync=0  nodiscon=0  debug=1  gen=0
------------------------------------------------------------------------------
scsibus0 (Int):   3.4 MB/s    56 IOPS | R:   19.6 MiB  W:    6.3 MiB
scsibus1 (Ext):   0.0 MB/s     0 IOPS | R:    5.0 MiB  W:    2.9 MiB
Openings:  4/15 [####...........] | ShortW(<4B): 15  LRU: 97.3% (22 ev)
S/G Segs: [1]:384  [2-4]:507  [5-12]:171  [13-16]:311  [17 MAX]:6
Health  : retries=0  dma_err=0  scsi_parity=0  fw_timeouts=0
Recovery: aborts=0   dev_rst=0  soft_rst=0     hw_rst=0
Last TSB: ldn=6 evt=0x10 end=0x0000 dev=0x00 cmd=0x00 tr=0x0000 OK
------------------------------------------------------------------------------
15-LDN Matrix (bus:tgt.lun vs SCB 0x1C2A): audit=0 (100% HW/SW parity)
 0 b1:13.0  [810d OK ] |  5 b0:11.0* [800b OK ] |  a b1:06.0  [8106 OK ]
 1 b1:12.0  [810c OK ] |  6 b0:04.0* [8004 OK ] |  b b1:08.0  [8108 OK ]
 2 b1:14.0  [810e OK ] |  7 b1:04.0* [8104 OK ] |  c b1:10.0  [810a OK ]
 3 b1:15.0  [810f OK ] |  8 b1:04.1  [8114 OK ] |  d b1:09.0  [8109 OK ]
 4 b0:00.0* [8000 OK ] |  9 b1:05.0  [8105 OK ] |  e b1:11.0  [810b OK ]
------------------------------------------------------------------------------
Keys: [q]uit [a]udit-0x2A [s]ync-toggle [+/-]pacing [d]ebug [r]efresh
```

</details>
