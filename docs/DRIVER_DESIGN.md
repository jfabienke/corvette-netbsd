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
  3. If unmapped, allocate a free LDN or evict the least-recently-used **idle** LDN:
     - On **Corvette (`0x8EFC`)**: `ASSIGN` Bit 23 (`0x00800000`) is a global **REMOVE ALL (`0..14`)** command that fails with `0xCF` if any LDN is active. Therefore, `REMOVE_ALL` is issued once on attach and post-reset while all LDNs are idle, and LRU eviction directly overwrites the chosen idle LDN via `CORV_ASSIGN_SET` (`Bit 23 = 0`) with no prior remove.
     - On **Spock (`0x8EFF`/`0x8EFE`)**: issue single-LDN `CORV_ASSIGN_REMOVE` before `CORV_ASSIGN_SET`.
  4. If all 15 LDNs are actively busy, return `XS_RESOURCE_SHORTAGE` (or defer in `scsipi` queue) until an interrupt frees an LDN.

### 2.2 Dual-Channel Separate Mode vs. Combined Mode
- During `attach()`, issue `IM_GET_POS_INFO` (`0x1C0A`, 256 bytes on Corvette, 18 bytes on Spock) and inspect the Rev 0x77 extended configuration byte `+0x12` (`pos_4b`):
  - **Separate Dual-Bus / 16-ID Mode** (`pos_4b != 0xFF && (pos_4b & 0x08)`): exposes **2 independent `scsipi_channel`s** (`chan_channel = 0` Internal, `chan_channel = 1` External via `ASSIGN` Bit 28 `0x10000000`), `16` targets/bus (`ASSIGN` Bit 27 = `pun[3]`), Bus 0 host ID from `pos_3a` (4-bit), and Bus 1 host ID from `pos_4a` bits `6:3`.
  - **Combined / Legacy Mode** (`pos_4b & 0x08 == 0`) or **Spock**: exposes **1 `scsipi_channel`** (`chan_channel = 0`) with `8` targets (`0..7`) and 3-bit host ID from `pos_3a`.
  - Note: on Rev 0x77, `GET_POS_INFO` reports `num_luns = 32` (`0x20`), `num_puns = 30` (`0x1E`), `num_ldns = 16` (`0x10`), and `num_bus = 0x0001` (Move Mode capability word, **not** bus count).

### 2.3 Level-Triggered Shared Interrupts (`IST_LEVEL`)
- Register ISR via `mca_intr_establish(mc, irq, IPL_BIO, corv_intr, sc)`.
- In `corv_intr()`:
  1. Read `Basic Status (+7)`. If `(bsr & IM_INTR_REQUEST) == 0`, return `0` (not our interrupt).
  2. Read `Interrupt Status (+6)` → extract `event = isr & 0xF0`, `ldn = isr & 0x0F`.
  3. Process completion / error (sync DMA maps, inspect `im_tsb`, call `scsipi_done(xs)`).
  4. **Always** write `IM_EOI | ldn` to `Attention (+4)` before returning `1`.

### 2.4 True 32-Bit Zero-Copy DMA & Endianness
- NetBSD/i386's default `mca_bus_dma_tag` bounces transfers above 16 MB for legacy 16-bit (24-bit address) MCA cards. We add a 32-bit `mca32_bus_dma_tag` (`_bounce_thresh = 0` on standard i386, `4 GB` under PAE) in `sys/arch/i386/mca/mca_machdep.c`.
- During `corv_mca_attach()`, once `IM_GET_POS_INFO` confirms a **32-bit MCA slot** (`(connector_size & 0xF000) == 0`, e.g. Rev 0x77 `0x0077` vs 16-bit `0x1077`) on a Corvette (`0x8EFC`), all 15 per-LDN data `ccb_dmamap`s bind to `mca32_bus_dma_tag` for **zero-copy DMA** across the full 32-bit physical address space (falling back to 24-bit bounce-safe `ma->ma_dmat` on 16-bit slots or Spock).
- Pre-allocate `CORV_MAX_SG = 17` scatter-gather entries per LDN (matching Corvette Rev 0x77's hard 17-entry / `<= 0x88`-byte Legacy Long SCB limit, while remaining 100% zero-copy for unaligned 64 KB `MAXPHYS` transfers = 16 pages + 1) via `IM_POINTER_TO_LIST`.
- Control pool (SCB + TSB + S/G lists + 256-byte `pos_buf`) is allocated via `bus_dmamem_alloc` / `bus_dmamem_map(..., BUS_DMA_COHERENT)`.
- Always `bus_dmamap_sync()` (`PREWRITE`/`PREREAD` before submission, `POSTWRITE`/`POSTREAD` on completion) and convert every multi-byte field in `corv_scb`, `corv_sge`, `corv_tsb`, and `corv_pos_info` with `htole*`/`le*toh`.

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
