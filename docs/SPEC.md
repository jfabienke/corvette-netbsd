# IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (`0x8EFC`) — Architecture & Programming Specification

## 1. Overview & Variants

The IBM **"Corvette"** is the internal and community codename for the **IBM PS/2 SCSI-2 Fast/Wide Adapter/A** (MCA Adapter ID `0x8EFC`, configured via `@8EFC.ADF` + `C8EFC.ADF`). It was IBM's flagship 32-bit Micro Channel Architecture (MCA) SCSI host bus adapter for late-era PS/2 systems, PC Servers, and RS/6000 workstations.

### Variants & Planar Integrations
- **Corvette (Single-Ended F/W)**: Dual-channel Single-Ended Fast/Wide adapter (e.g., FRU `92F0160`, RS/6000 FRU `11H3600`).
- **Corvette Turbo & Enhanced Corvette Turbo (Differential F/W)**: Officially the *IBM SCSI-2 Differential Fast/Wide Adapter/A* (e.g., Enhanced Micro Channel DE, FRU `52G3380` / `93H7896`). Keeps the internal bus Single-Ended while converting the external bus to High-Voltage Differential (HVD) for up to 25 m external runs.
- **Integrated Planar Implementations**: Integrated onto the PS/2 Model `9585-K/N` (Type 2 planar) and RS/6000 I/O planars (`7012-380`, `390`, `39H`, `397`, `3AT`/`3BT`/`3CT`).

## 2. Hardware Architecture & Chipset

- **Host Bus Interface**: 32-bit MCA bus master supporting 40 MB/s Data Streaming (100 ns streaming cycles).
- **Dual Independent SCSI-2 Channels**: Two electrically isolated 16-bit Fast/Wide SCSI-2 buses (internal and external), each up to 20 MB/s (10 MB/s for 8-bit Narrow). Up to 15 target devices total; attaching an 8-bit narrow cable drops that port to a 7-device limit.
- **Onboard CPU & Flash Microcode**: Intel `80C186-20` executing firmware from two Intel `N28F001BX-T150` (128K×8 boot-block flash) chips (`U1`, `U2`). Software-flashable via DOS (`downnew.exe` / `downcorv.exe`: Rev 7.1 `REV71UPD.EXE`, Rev 7.7 `corv77.exe`, Rev C9 `corvC9.exe` for Enhanced DFW).
- **Zero Onboard Cache**: 0 KB controller cache with a 128-byte FIFO buffer (relying on 40 MB/s MCA Data Streaming and host OS caching).
- **Custom IBM ASICs**:
  - **"Malibu" (`61G2323`)**: 32-bit MCA bus interface ASIC.
  - **"Cutlass"**: SCSI-2 F/W protocol controller ASIC (two per card). SE revisions: `52G9307` → `61G2444` → `82G2645`. Differential ("Turbo") pairs internal `82G2645` (SE) with external `52G9707` (HVD).

## 3. Known Quirks & Hardware Errata

1. **System NVRAM & BIOS Requirements**: Requires 8 KB system NVRAM and newer ADF syntax (PS/2 `8590`/`8595`, `9576`/`9577`/`9585`/`9590`/`9595`, PC Server 500).
2. **"Malibu" (`61G2323`) Parity Checkstop Erratum**: Certain datecodes trigger SIO Bus 0/1 Parity Checkstops or hard hangs.
3. **Early "Cutlass" (`52G9307`) Scanner Quirk**: Minor flaw affecting certain SCSI scanners; resolved in `61G2444` / `82G2645`.
4. **1/2/3-Byte Concurrent Write Erratum**: Issuing writes of 1, 2, or 3 bytes can cause data corruption if any other SCSI devices are concurrently active on the adapter. **Driver mitigation required**: serialize or bounce-pad writes `< 4` bytes.
5. **Separate vs. Combined Bus Mode**: Separate internal/external ID spaces broke legacy OS enumeration (SCO Unix, Banyan VINES); later `@8EFC.ADF` (4/10/1995) added `Combined` mode in `pos[5]` bit 3.
6. **Peer-to-Peer Target Mode**: Presents adapter as a processor device unless disabled in `pos[5]` bit 7.

## 4. POS & Extended POS Configuration (`@8EFC.ADF`)

From `refs/ardent-tool/@8EFC.ADF` (`NumBytes 6`, MCA `POS2`..`POS7` mapped as `pos[0]`..`pos[5]` in ADF syntax):

| ADF POS Byte | MCA POS Reg | Bits | Field | Values |
| :--- | :--- | :--- | :--- | :--- |
| `pos[0]` | `POS2` | `3:1` | I/O Base Address | `000`=`0x3540`, `001`=`0x3548`, ..., `111`=`0x3578` |
| `pos[1]` | `POS3` | `3:0` | DMA Arbitration Level | `0x1`, `0x3`, `0x5`–`0xE` (default `0xC`) |
| `pos[1]` | `POS3` | `7:5` | SCSI Adapter ID (low/dup) | `0`–`7` (mirrors `pos[2]` bits `6:3`) |
| `pos[2]` | `POS4` | `6:3` | SCSI Adapter ID | `0`–`7` (default `7`) |
| `pos[2]` | `POS4` | `2` | Move Mode Support | `1`=Enabled, `0`=Disabled |
| `pos[3]` | `POS5` | `3` | Wait State Support | `0`=Disabled, `1`=Enabled |
| `pos[3]` | `POS5` | `2` | Data Parity Exception Handling | `1`=Enabled, `0`=Disabled |
| `pos[3]` | `POS5` | `1` | Selected Feedback Return Exception | `1`=Enabled, `0`=Ignored |
| `pos[3]` | `POS5` | `0` | 100ns Streaming Data Transfer | `1`=Enabled, `0`=Disabled |
| `pos[5]` | `POS7` (ext) | `7` | Target Mode | `0`=Enabled, `1`=Disabled |
| `pos[5]` | `POS7` (ext) | `6` | SCSI Disconnect | `0`=Enabled, `1`=Disabled |
| `pos[5]` | `POS7` (ext) | `3` | Internal/External Bus Mode | `1`=Separate, `0`=Combined |
| `pos[5]` | `POS7` (ext) | `2` | Fast SCSI - External | `0`=Disabled, `1`=Enabled |
| `pos[5]` | `POS7` (ext) | `1` | Wide SCSI Messages - External | `0`=Enabled, `1`=Disabled |
| `pos[5]` | `POS7` (ext) | `0` | Wide SCSI Messages - Internal | `0`=Enabled, `1`=Disabled |

Fixed interrupt resource in `@8EFC.ADF`: `IRQ 14` (`0x0E`); Corvette can also report `IRQ 11` (`0x0B`) via `IM_GET_POS_INFO`.

## 5. Host I/O Register Map

8-byte I/O window at `0x3540 + (idx * 8)` (`idx` = 0..7):

| Offset | Size | Access | Register | Description |
| :--- | :--- | :--- | :--- | :--- |
| `+0..+3` | 32-bit | R/W | Command Interface (`CIR`) | 32-bit physical address of SCB in host RAM, or 32-bit Immediate Command word (little-endian). |
| `+4` | 8-bit | W/O | Attention (`ATTN`) | Upper nibble = request type; lower nibble = LDN (`0x0`–`0xE` target, `0xF` HBA). |
| `+5` | 8-bit | R/W | Basic Control (`BCR`) | Bit 7: `HW_RESET` (`0x80`); Bit 1: `ENABLE_DMA` (`0x02`); Bit 0: `ENABLE_INTR` (`0x01`). |
| `+6` | 8-bit | R/O | Interrupt Status (`ISR`) | Upper nibble = event code; lower nibble = LDN (`0x0`–`0xF`). |
| `+7` | 8-bit | R/O | Basic Status (`BSR`) | Bit 3: `CMD_FULL` (`0x08`); Bit 2: `CMD_EMPTY` (`0x04`); Bit 1: `INTR_REQ` (`0x02`); Bit 0: `BUSY` (`0x01`). |

### Attention Register Request Codes (Upper Nibble)
- `0x10` — `IM_IMM_CMD` (Immediate Command)
- `0x30` — `IM_SCB` (Standard 32-byte SCB)
- `0x40` — `IM_LONG_SCB` (Long 48-byte SCB, used for `Send Other SCSI Command` `0x241F` / extended CDB)
- `0xE0` — `IM_EOI` (End of Interrupt for LDN in lower nibble)

### Interrupt Status Codes (Upper Nibble)
- `0x10` — `IM_SCB_CMD_COMPLETED`
- `0x50` — `IM_SCB_CMD_COMPLETED_WITH_RETRIES`
- `0x60` — `IM_LOOP_SCATTER_BUFFER_FULL`
- `0x70` — `IM_ADAPTER_HW_FAILURE`
- `0xA0` — `IM_IMMEDIATE_CMD_COMPLETED`
- `0xC0` — `IM_CMD_COMPLETED_WITH_FAILURE`
- `0xE0` — `IM_CMD_ERROR`
- `0xF0` — `IM_SOFTWARE_SEQUENCING_ERROR`

## 6. Wire-Level Data Structures (Little-Endian)

All multi-byte fields in host RAM are **little-endian** and must be accessed with `htole16`/`htole32`/`le16toh`/`le32toh` for `rs6000` (big-endian PowerPC) portability.

### Subsystem Control Block (`im_scb`)
- `uint16_t command` — Command word (e.g., `0x241F` Send Other SCSI, `0x1C0A` Get POS Info, `0x1C01` Read, `0x1C02` Write).
- `uint16_t enable` — Control flags (`0x8000` Read Control, `0x4000` Report TSB Only On Error, `0x2000` Retry Enable, `0x1000` Pointer To S/G List, `0x0400` Suppress Exception Short, `0x0200` Bypass Buffer, `0x0001` Chain On No Error).
- `uint32_t lba_or_cdblen` — LBA for block commands, or CDB length (`6`, `10`, `12`) in low byte for `0x241F`.
- `uint32_t sys_buf_adr` — Physical address of data buffer or S/G list.
- `uint32_t sys_buf_length` — Byte length of data buffer or S/G list (`n_sge * 8`).
- `uint32_t tsb_adr` — Physical address of 28-byte Termination Status Block (`im_tsb`).
- `uint32_t scb_chain_adr` — Optional chained SCB physical address (`0` if unchained).
- `union { struct { uint16_t count, length; } blk; uint8_t cdb[12]; }` — Block count/length or raw SCSI CDB.

### Scatter-Gather Element (`im_sge`, 8 bytes)
- `uint32_t address` — 32-bit physical address.
- `uint32_t byte_length` — Transfer length in bytes.

### Termination Status Block (`im_tsb`, 28 bytes)
- `uint16_t end_status`
- `uint16_t retry_count` (or reserved)
- `uint32_t residual_byte_count`
- `uint32_t sg_list_element_adr`
- `uint16_t status_length`
- `uint8_t dev_status` (SCSI status byte, e.g., `0x02` Check Condition)
- `uint8_t cmd_status`
- `uint8_t dev_error`
- `uint8_t cmd_error`
- `uint16_t reserved2`, `uint16_t reserved3`
- `uint32_t last_scb_adr`

### Immediate Commands
- `0x0400` (`IM_RESET_IMM_CMD`): Reset adapter (`LDN = 0xF`) or device (`LDN = 0x0..0xE`).
- `0x040E` (`IM_ASSIGN_IMM_CMD`): Map `(bus, pun, lun)` to `ldn` (`0x0..0xE`). On Corvette (`IBM_SCSI2_FW`), the upper 16 bits encode `pun`, `lun`, `bus`, and `remove` flag (verified against `refs/ibmmca.c`).
- `0x040F` (`IM_ABORT_IMM_CMD`): Abort active command on `ldn`.

## 7. Primary Reference Corpus (`refs/`)

- `refs/ardent-tool/@8EFC.ADF`, `@8EFC_1.ADF`, `C8EFC.ADF` — Official IBM POS configuration files.
- `refs/ardent-tool/SCSI-FW.html`, `SCSI-DFW.html`, `SCB_Commands.html` — Hardware & SCB command references.
- `refs/ibmmca.c` — Linux v3.4 `drivers/scsi/ibmmca.c` (explicit `IBM_SCSI2_FW` / `0x8EFC` support).
- `refs/86Box/src/scsi/scsi_spock.c` — 86Box Spock (`0x8EFF`) emulator (Stage 1 harness & Stage 2 fork base).
- `refs/netbsd-src/` — NetBSD-current source tree (`sys/dev/mca/`).
