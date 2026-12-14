# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — NetBSD Driver & 86Box Harness

Development workspace for a NetBSD-current (`i386`, endian-clean for `rs6000`) MCA SCSI driver targeting the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`) and IBM SCSI-2 Differential Fast/Wide Adapter/A ("Corvette Turbo"), alongside a two-stage 86Box emulation harness.

## Key Features (`corv_mca.c` & Stage 2 `scsi_corvette.c`)

Compared to minimal early bring-up prototypes (such as polled, read-only, single-target / 8-target / 1-LUN drivers like `ibmsc0`), `driver/corv_mca.c` and the Stage 2 86Box `harness/stage2-corvette/scsi_corvette.c` emulator already implement:

- **Interrupt-driven + polled I/O**: Shared `IST_LEVEL` MCA interrupts with `BSR_BUSY` synchronization and `IM_EOI` (`0xE0`), plus full `XS_CTL_POLL` polled completion for early boot / crash dumps.
- **True 32-bit zero-copy bus-master DMA**: Adds `mca32_bus_dma_tag` (zero bounce copies up to 4 GB on 32-bit MCA slots confirmed via `GET_POS_INFO`, with automatic 24-bit fallback on 16-bit slots / Spock) and 32 scatter-gather (`IM_POINTER_TO_LIST`) segments per LDN so even unaligned 64 KB `MAXPHYS` transfers map directly with zero copies.
- **Full read/write with erratum mitigation**: Full scatter-gather DMA read/write support with automatic serialization of 1-, 2-, and 3-byte writes to prevent the Corvette concurrent short-write hardware erratum (paired with an assertion trap in `scsi_corvette.c`).
- **Dynamic 15-LDN LRU mapping**: Maps up to 16-target Wide / Dual-Bus (`Separate` vs. `Combined` via `GET_POS_INFO` / extended `POS4B`) × 8 LUNs across the adapter's 15 target LDNs (`0x0–0xE`), issuing `IM_ASSIGN_IMM_CMD` (`0x040E`) with proper `REMOVE_LDN` (bit 23) eviction and Wide `pun[3]` (bit 27) encoding.
- **Per-CCB timeout & abort recovery**: `callout_t` per-command timers with `IM_ABORT_IMM_CMD` (`0x040F`) recovery and clean DMA/LDN teardown.
- **Big-endian `rs6000` portability**: Strictly little-endian wire structures (`htole16`/`htole32`/`le16toh`/`le32toh`) across `corv_scb`, `corv_sge`, `corv_tsb`, and `corv_pos_info`, with a dedicated `GENERIC_CORVETTE_RS6000` kernel config.

## Workspace Layout

- `docs/` — Hardware architecture, SCB/register programming specification, errata, and driver design (`SPEC.md`, `DRIVER_DESIGN.md`).
- `driver/` — NetBSD `sys/dev/mca/` driver sources (`corvreg.h`, `corv_mca.c`), `corv(4)` manpage, `GENERIC_CORVETTE` / `GENERIC_CORVETTE_RS6000` configs, and `netbsd-mca-tree.patch` (including `mca32_bus_dma_tag`).
- `harness/` — Stage 1 (`stage1-spock/`), Stage 2 (`stage2-corvette/`), Stage 3 (`stage3-release/`), and host-side protocol tests (`unit-test/test_corv_protocol.c`).
- `refs/` — Upstream reference clones/snapshots (ignored by git):
  - `refs/netbsd-src/` — NetBSD-current source tree (`NetBSD/src`)
  - `refs/86Box/` — 86Box emulator source (`86Box/86Box`)
  - `refs/ibmmca.c` — Linux `drivers/scsi/ibmmca.c` protocol reference

## Verification & Console Outputs

### 1. Corvette Wire-Protocol & Erratum Test Suite (`harness/unit-test/test_corv_protocol.c`)

```text
$ gcc -Wall -Wextra -Werror -O2 harness/unit-test/test_corv_protocol.c -o build/test_corv_protocol && ./build/test_corv_protocol
[PASS]  1. Wire-format struct sizes (SGE=8, SCB=36, TSB=26, POS=26)
[PASS]  2. Hardware reset & post-reset 0x0F interrupt drain
[PASS]  3. GET_POS_INFO (id=0x8efc, pos4b=0x08, puns=16, bus=1)
[PASS]  4. Wide ASSIGN (targets 0..15, bit 27 pun[3], bit 23 clean)
[PASS]  5. Self-ID (target 7) & oversized CDB (16B READ(16)) rejected
[PASS]  6. Full 65,536-byte unaligned 17-seg zero-copy S/G DMA
[PASS]  7. Short-transfer residual preserved (resid=4096 bytes)
[PASS]  8. 18-device dynamic LRU eviction across 15 LDNs (REMOVE->SET)
[PASS]  9. Async 1/2/3-byte concurrent write erratum trap & serialization
[PASS] 10. Timeout ABORT ack & HW_RESET DMA-quiesce escalation
[PASS] 11. Stale callout drain lock prevents reused-CCB abort race
[PASS] 12. SCSI_CHECK (0x02) maps to XS_BUSY for NetBSD REQUEST SENSE
ALL 12 CORVETTE SAFETY, CONCURRENCY & PROTOCOL TESTS PASSED.
scsi_corvette.c syntax check PASSED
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

## Roadmap

1. **Stage 1 (Spock Bring-Up)**: Match both Spock (`0x8EFF`/`0x8EFE`) and Corvette (`0x8EFC`) in `mca_match()` and validate `bus_dma(9)`, shared `IST_LEVEL` interrupts, dynamic LDN `ASSIGN`, and `scsipi(9)` against 86Box's `src/scsi/scsi_spock.c`.
2. **Stage 2 (Corvette Emulation)**: Fork `scsi_spock.c` into `scsi_corvette.c` with `0x8EFC` extended POS subaddressing (`@8EFC.ADF`), 15-device Wide/Dual-Bus target space, `IM_GET_POS_INFO` (`0x1C0A`), `IM_LONG_SCB` (`0x40`), and erratum fault injection.
3. **Stage 3 (Real Hardware Validation)**: Produce a bootable NetBSD/i386 image with `options SCSIDEBUG` diagnostic logging for community testing on PS/2 Model 90/95 and RS/6000 7012 hardware.
