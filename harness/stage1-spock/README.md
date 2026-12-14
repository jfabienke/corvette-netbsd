# Stage 1 — 86Box Spock (`0x8EFF`) Bring-Up Harness

This harness boots a NetBSD/i386 `GENERIC_CORVETTE` kernel on an emulated IBM PS/2 Model 80 with:
- **Root filesystem**: MCA ESDI disk (`netbsd_root_esdi.vhd`), isolating the rootfs from the `corv` driver under test.
- **Target HBA**: IBM PS/2 SCSI Adapter w/ Cache (`spock`, MCA ID `0x8EFF`), emulated by `refs/86Box/src/scsi/scsi_spock.c`.
- **Target Disk**: Dummy SCSI disk at ID 0 (`corvette_test_scsi0.vhd`).
- **Console**: `com0` serial console (`serial1`) piped to host terminal for non-interactive log capture.

## Setup

1. Place the official 86Box ROM set in `refs/86Box/roms/` (specifically PS/2 Model 80 BIOS and Spock `92F2244.U68` / `92F2245.U69` ROMs).
2. Create empty disk images:
   ```sh
   truncate -s 256M netbsd_root_esdi.vhd
   truncate -s 64M corvette_test_scsi0.vhd
   ```
3. Boot the NetBSD/i386 `GENERIC_CORVETTE` kernel (`build/obj-i386/sys/arch/i386/compile/GENERIC_CORVETTE/netbsd`) and verify:
   - `corv0 at mca0 slot X` attaches and logs POS / `GET_POS_INFO`
   - `scsibus0 at corv0: 8 targets, 8 luns per target`
   - `sd0 at scsibus0 target 0 lun 0` probes cleanly via `IM_ASSIGN_IMM_CMD` + `IM_LONG_SCB`
   - `newfs /dev/rsd0a && fsck -fy /dev/rsd0a` passes with zero errors
