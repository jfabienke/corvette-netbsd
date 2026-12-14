# Stage 2 — 86Box Corvette (`0x8EFC`) Emulation Harness

`scsi_corvette.c` and `scsi_corvette.h` implement an 86Box MCA SCSI device for the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`), forked from `refs/86Box/src/scsi/scsi_spock.c`.

## Implemented Corvette Deltas
- **MCA ID `0x8EFC`** (`POS0 = 0xFC`, `POS1 = 0x8E`) with extended POS (`pos_regs[2..7]` per `@8EFC.ADF`).
- **Dual-Bus vs. Combined Mode**: `pos_regs[7]` bit 3 (`CORV_POS7_BUS_SEPARATE`) switches between 2 independent 20 MB/s Fast/Wide buses and 1 combined bus.
- **15-LDN Dynamic Mapping**: Supports Corvette's 32-bit `IM_ASSIGN_IMM_CMD` (`0x040E`) encoding `(bus, target, lun) -> ldn`.
- **`IM_GET_POS_INFO` (`0x1C0A`)**: Returns the full 28-byte `corv_pos_info_t` block (`pos_id = 0x8EFC`, `num_puns = 16`, `num_ldns = 15`, `num_bus = 1|2`, `connector_size = 32`).
- **`IM_LONG_SCB` (`0x40`) + Scatter-Gather**: Dispatches `Send Other SCSI Command` (`0x241F`) with `ENABLE_PT` S/G lists to 86Box's `scsi_device_t`.
- **Erratum Trap & Fault Injection**:
  - `fault_erratum_trap` (enabled by default): Traps any 1-, 2-, or 3-byte write issued while another LDN is concurrently active, logging `CORVETTE ERRATUM TRAP` and raising `IRQ_TYPE_HW_FAILURE`.
  - `fault_check_cond` / `fault_busy`: Injects `SCSI_CHECK` (`0x02`) or `SCSI_BUSY` (`0x08`) via TSB.

## Integrating into `refs/86Box/`
1. Copy `scsi_corvette.c` to `refs/86Box/src/scsi/` and `scsi_corvette.h` to `refs/86Box/src/include/86box/`.
2. Add `scsi_corvette.c` to `refs/86Box/src/scsi/CMakeLists.txt` and register `&corvette_device` in `refs/86Box/src/scsi/scsi_card.c`.
3. Configure an 86Box PS/2 Model 80 / 90 with `scsicard_1 = corvette` and boot the `GENERIC_CORVETTE` NetBSD/i386 kernel.
