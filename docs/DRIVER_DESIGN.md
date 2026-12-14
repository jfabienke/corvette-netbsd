# NetBSD-current Driver Design — IBM "Corvette" (`corv` / `ibmmca`)

## 1. Target & Scope

- **OS**: NetBSD-current (`sys/dev/mca/`)
- **Primary Architecture**: `i386` (PS/2 Model 90/95, PC Server 500)
- **Secondary Architecture**: `rs6000` (big-endian PowerPC MCA — all DMA structures strictly little-endian via `htole16`/`htole32`/`le16toh`/`le32toh`)
- **Matched MCA IDs**:
  - `0x8EFC` (`MCA_PRODUCT_IBM_SCSI2_FW`): IBM PS/2 SCSI-2 Fast/Wide Adapter/A ("Corvette" / "Corvette Turbo")
  - `0x8EFF` / `0x8EFE` (Stage 1 bring-up only, gated or supported for 86Box `scsi_spock.c` validation)

## 2. Core Architectural Requirements

### 2.1 Dynamic LDN Allocation (`0x0`–`0xE`)
- Hardware provides only 15 target LDNs (`0x0`–`0xE`; `0xF` is reserved for the HBA).
- Dual-channel Wide Corvette can address up to 30 targets × multiple LUNs.
- Maintain a 15-entry LDN table (`sc_ldn[15]`) tracking `(bus, target, lun, active_ccb, last_used_tick)`.
- On `scsipi_request`:
  1. Look up `(bus, target, lun)` in `sc_ldn[]`.
  2. If mapped and idle, reuse LDN.
  3. If unmapped, allocate a free LDN or evict the least-recently-used **idle** LDN (de-assigning if required, then issuing `IM_ASSIGN_IMM_CMD` `0x040E`).
  4. If all 15 LDNs are actively busy, return `XS_RESOURCE_SHORTAGE` (or defer in `scsipi` queue) until an interrupt frees an LDN.

### 2.2 Dual-Channel vs. Combined Attachment
- During `attach()`, read extended POS (`pos[5]` bit 3) and/or issue `IM_GET_POS_INFO` (`0x1C0A`) to determine:
  - `num_bus` (1 in Combined mode or Spock; 2 in Separate mode on Corvette)
  - `num_puns` (8 for Narrow / Spock; 16 for Wide Corvette)
  - `adapter_id` (HBA SCSI ID, default 7)
- Attach one `scsipi_channel` per active bus (`chan_channel = 0`, and `chan_channel = 1` when Separate mode is active).

### 2.3 Level-Triggered Shared Interrupts (`IST_LEVEL`)
- Register ISR via `mca_intr_establish(mc, irq, IPL_BIO, corv_intr, sc)`.
- In `corv_intr()`:
  1. Read `Basic Status (+7)`. If `(bsr & IM_INTR_REQUEST) == 0`, return `0` (not our interrupt).
  2. Read `Interrupt Status (+6)` → extract `event = isr & 0xF0`, `ldn = isr & 0x0F`.
  3. Process completion / error (sync DMA maps, inspect `im_tsb`, call `scsipi_done(xs)`).
  4. **Always** write `IM_EOI | ldn` to `Attention (+4)` before returning `1`.

### 2.4 32-Bit DMA & Endianness
- Use `bus_dmamap_create()` with `BUS_DMA_ALLOCNOW` for:
  - Control pool (SCB + TSB + S/G list arrays) allocated via `bus_dmamem_alloc` / `bus_dmamem_map`.
  - Per-CCB data `bus_dmamap_t` (supporting up to 16+ S/G segments via `IM_POINTER_TO_LIST`).
- Always `bus_dmamap_sync()` (`PREWRITE`/`PREREAD` before submission, `POSTWRITE`/`POSTREAD` on completion).
- Convert every multi-byte field in `im_scb`, `im_sge`, `im_tsb`, and `im_pos_info` with `htole*`/`le*toh`.

### 2.5 1/2/3-Byte Concurrent Write Erratum Mitigation
- If a write transfer (`XS_CTL_DATA_OUT`) has `0 < xs->datalen < 4`:
  - Either **serialize** it (wait until `sc_active_count == 0` and hold off new submissions until it completes), or
  - **Bounce-pad** when safe (for raw SCSI commands where length is encoded in CDB, serialization is strictly safer than altering transfer length).
- **Decision**: Serialize all `XS_CTL_DATA_OUT` transfers with `datalen < 4` via a `sc_erratum_barrier` flag so no other SCB is active concurrently.

## 3. Two-Stage 86Box Verification Plan

1. **Stage 1 (Spock `0x8EFF`)**:
   - Boot NetBSD/i386 in 86Box (PS/2 Model 80 + ESDI root disk + emulated Spock `0x8EFF` + dummy SCSI disk/CD-ROM) with serial console (`com0`).
   - Validate `mca_match`, `mca_attach`, `IM_GET_POS_INFO`, `IM_ASSIGN_IMM_CMD`, `IM_OTHER_SCSI_CMD_CMD` (`0x241F` / `IM_LONG_SCB`), `bus_dma(9)`, and `scsipi(9)` probe/I/O.
2. **Stage 2 (Corvette `0x8EFC` Fork)**:
   - Fork `refs/86Box/src/scsi/scsi_spock.c` → `scsi_corvette.c`.
   - Implement `0x8EFC` extended POS subaddressing, 16-target Wide / Dual-Bus mode, `IM_GET_POS_INFO`, `IM_LONG_SCB`, and fault-injection hooks (including an assertion trap for the 1/2/3-byte concurrent-write erratum).
   - Run `newfs`, `fsck`, and sustained I/O stress tests.
3. **Stage 3 (Real Hardware)**:
   - Enable one-shot `options SCSIDEBUG` diagnostic dump (raw POS bytes, `GET_POS_INFO`, SCB/TSB on failure) and package bootable NetBSD/i386 image for PS/2 Model 90/95 & RS/6000 7012 community testing.
