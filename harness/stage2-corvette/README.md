# Stage 2 — 86Box Corvette (`0x8EFC`) Emulation Harness

`scsi_corvette.c` and `scsi_corvette.h` implement an 86Box MCA SCSI device for the IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette", MCA ID `0x8EFC`), forked from `refs/86Box/src/scsi/scsi_spock.c`.

## Implemented Corvette Deltas
- **MCA ID `0x8EFC`** (`POS0 = 0xFC`, `POS1 = 0x8E`) with extended POS (`pos_regs[2..7]` per `@8EFC.ADF`) and full POS2 Card Enable (`bit 0`) DMA/timer/IRQ isolation.
- **Dual-Bus Separate & Combined Modes**: Exposes 2 independent Fast/Wide SCSI-2 buses (`bus_id[0]` internal 20 MB/s, `bus_id[1]` external 10 MB/s, up to 16 Wide targets/bus with independent Bus 0/1 host IDs in Separate Mode when `pos_4b & 0x08`, or 8 targets in Combined Mode).
- **15-LDN Dynamic Mapping (`0x040E`)**: Implements Rev `0x77` global `REMOVE_ALL` (`Bit 23 = 1`, rejected with `0xCF` if any LDN is active), direct idle-LDN `ASSIGN` overwrite (`Bit 23 = 0`), Wide `pun[3]` (`Bit 27`), and Dual-Bus `BUS` select (`Bit 28`), plus `SCB 0x2A` (`0x1C2A`) 32-byte live LDN map readback.
- **`IM_GET_POS_INFO` (`0x1C0A`) & Telemetry**: Returns the exact 256-byte Rev `0x77` `corv_pos_info_t` + `VPD1` block (`pos_id = 0x8EFC`, `connector_size = 0x0077` 32-bit / `0x1077` 16-bit with `< 16 MB` DMA enforcement, `num_luns = 32`, `num_puns = 30`, `num_ldns = 16`, `pacing_factor`, `num_bus = 0x0001`), `SCB 0x07` (`0x1C07`) HBA TSB readback, `0x040C` `FEATURE CONTROL`, and `0x040D` `DMA PACING`.
- **Async `IM_LONG_SCB` (`0x40`), Fair Scheduling & Bounded S/G DMA**: Round-robin timer-driven dispatch of `Send Other SCSI Command` (`0x241F`, max 17 S/G entries, `< 16 MB` 24-bit transfer limit, even/Group CDB checks), FIFO completion queue, Rev `0x77` single-IRQ `ABORT`/`RESET` drop-on-race, LDN-validated `EOI`, non-clobbering `0xF0` `SEQ_ERR`, and persistent `uint8_t irq_state` level-triggered PIC accounting.
- **Erratum Trap & Fault Injection**:
  - `fault_erratum_trap` (enabled by default): Traps any 1-, 2-, or 3-byte write issued while another LDN is concurrently active, logging `CORVETTE ERRATUM TRAP` and raising `IRQ_TYPE_HW_FAILURE`.
  - `fault_check_cond` / `fault_busy` / `fault_transient_post_3f` / `CORV_FAULT_INJECT=1`: Injects `SCSI_CHECK` (`0x02`), `SCSI_BUSY` (`0x08`), `0x3F → 0x0F` transient POST bus-fault sequences, and one-shot live timeout/abort hangs.

## Integrating into Upstream `86Box` (`refs/86Box/`)
1. Copy (or symlink) `scsi_corvette.c` to `src/scsi/scsi_corvette.c` and `scsi_corvette.h` to `src/include/86box/scsi_corvette.h` (matching `#include <86box/scsi_corvette.h>`).
2. Apply the tracked integration patch to register `scsi_corvette.c` in `src/scsi/CMakeLists.txt` and `&corvette_device` in `src/scsi/scsi.c`:
   ```bash
   git -C refs/86Box apply ../../harness/stage2-corvette/86box-corvette.patch
   ```
3. Run the automated hardened Stage 2 dual-bus acceptance (`scsibus0` targets 0, 4, 11 + External Bus 1 `scsibus1` target 4) and fault-injection suites (`python3 harness/stage2-corvette/vm/run_stage2_acceptance.py` and `python3 harness/stage2-corvette/vm/run_fault_inject.py`), or boot the verified `PS2_CORVETTE` ISO (`build/netbsd-corvette-ps2_corvette-i386.iso`).
