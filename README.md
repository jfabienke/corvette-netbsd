# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — NetBSD Driver & 86Box Harness

Development workspace for a NetBSD-current (`i386`, endian-clean for `rs6000`) MCA SCSI driver targeting the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`) and IBM SCSI-2 Differential Fast/Wide Adapter/A ("Corvette Turbo"), alongside a two-stage 86Box emulation harness.

## Workspace Layout

- `docs/` — Hardware architecture, SCB/register programming specification, errata, and development plan (`SPEC.md`).
- `driver/` — NetBSD `sys/dev/mca/` driver sources, register/SCB headers, and `mcadevs` patches.
- `harness/` — 86Box configuration, Stage 1 (Spock `0x8EFF`) and Stage 2 (Corvette `0x8EFC` fork) emulation configs and scripts.
- `refs/` — Upstream reference clones/snapshots (ignored by git):
  - `refs/netbsd-src/` — NetBSD-current source tree (`NetBSD/src`)
  - `refs/86Box/` — 86Box emulator source (`86Box/86Box`)
  - `refs/ibmmca.c` — Linux `drivers/scsi/ibmmca.c` protocol reference

## Roadmap

1. **Stage 1 (Spock Bring-Up)**: Match both Spock (`0x8EFF`/`0x8EFE`) and Corvette (`0x8EFC`) in `mca_match()` and validate `bus_dma(9)`, shared `IST_LEVEL` interrupts, dynamic LDN `ASSIGN`, and `scsipi(9)` against 86Box's `src/scsi/scsi_spock.c`.
2. **Stage 2 (Corvette Emulation)**: Fork `scsi_spock.c` into `scsi_corvette.c` with `0x8EFC` extended POS subaddressing (`@8EFC.ADF`), 15-device Wide/Dual-Bus target space, `IM_GET_POS_INFO` (`0x1D`), `IM_LONG_SCB` (`0x40`), and erratum fault injection.
3. **Stage 3 (Real Hardware Validation)**: Produce a bootable NetBSD/i386 image with `options SCSIDEBUG` diagnostic logging for community testing on PS/2 Model 90/95 and RS/6000 7012 hardware.
