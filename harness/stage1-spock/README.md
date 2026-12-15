# Stage 1 — 86Box Spock (`0x8EFF`) Bring-Up Harness

This harness boots a NetBSD/i386 `PS2_CORVETTE` (or `GENERIC_CORVETTE`) kernel on an emulated IBM PS/2 Model 80 Type 3 (`ibmps2_m80_type3`) with:
- **Boot disk**: MCA ESDI disk (`netbsd-esdi-boot.img`), isolating `/boot` from the `corv` driver under test.
- **Target HBA**: IBM PS/2 SCSI Adapter w/ Cache (`spock`, MCA ID `0x8EFF`), emulated by `refs/86Box/src/scsi/scsi_spock.c`.
- **Target Disks**: NetBSD SCSI root disk at ID 0 (`netbsd-corv-root.img`) and disposable test SCSI disk at ID 1 (`spock-target1.img`).
- **Console**: `com0` serial console (`serial1_device = automation` in `86box-spock.cfg`) driven by `run_spock_smoke.py`.

## Automated Smoke Test

Run the automated Stage 1 Spock smoke harness (uses `86box-spock.cfg`):

```sh
python3 harness/stage1-spock/run_spock_smoke.py
```

The script boots NetBSD/i386 in headless 86Box with `scsicard_1 = spock` and verifies:
- `corv0 at mca0 slot 3 iobase 0x3540 irq 14 scsi-id 7: IBM SCSI Adapter (Spock)` attaches cleanly
- Conservative `24-bit bounce-safe DMA (17 S/G segments)` is selected (never 32-bit DMA)
- `scsibus0 at corv0: 8 targets, 8 luns per target` detects `sd0` (target 0) and `sd1` (target 1)
- `sysctl hw.corv0.*` controls (`debug`, `nosync`) work live at runtime
- 512 KB read/write verification on `sd1` matches byte-for-byte with zero `corv0` errors in `dmesg`

## Manual Setup

1. Place the official 86Box ROM set in `refs/86Box/roms/` (specifically PS/2 Model 80 BIOS and Spock `92F2244.U68` / `92F2245.U69` ROMs).
2. Use `86box-spock.cfg` (automated headless config) or `86box.cfg` (interactive reference template) to boot and inspect `corv0` / `scsibus0` / `sd*`.

