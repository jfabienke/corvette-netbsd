/*	$NetBSD$	*/

/*-
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (MCA ID 0x8EFC)
 * and compatible IBM MCA SCSI Subsystem Control Block (SCB) definitions.
 *
 * All multi-byte fields in DMA structures (SCB, SGE, TSB, POS info)
 * are little-endian on the wire; callers must use htole16/htole32 and
 * le16toh/le32toh for portability across i386 and rs6000.
 */

#ifndef _DEV_MCA_CORVREG_H_
#define _DEV_MCA_CORVREG_H_

#ifndef CORV_FREESTANDING_TYPES
#include <sys/types.h>
#endif

/*
 * MCA Product IDs
 */
#define CORV_MCA_ID_CORVETTE	0x8efc	/* IBM PS/2 SCSI-2 Fast/Wide (Corvette) */
#define CORV_MCA_ID_SPOCK_CACHE	0x8eff	/* IBM PS/2 SCSI w/ Cache (Spock) */
#define CORV_MCA_ID_SPOCK	0x8efe	/* IBM PS/2 SCSI Adapter (Tribble/Spock) */

/*
 * Host I/O Register Offsets (8-byte window, base 0x3540..0x3578)
 */
#define CORV_IO_BASE_MIN	0x3540
#define CORV_IO_STRIDE		0x0008
#define CORV_IO_SIZE		8

#define CORV_REG_CIR		0x00	/* 32-bit R/W: Command Interface Reg */
#define CORV_REG_ATTN		0x04	/*  8-bit W/O: Attention Reg */
#define CORV_REG_BCR		0x05	/*  8-bit R/W: Basic Control Reg */
#define CORV_REG_ISR		0x06	/*  8-bit R/O: Interrupt Status Reg */
#define CORV_REG_BSR		0x07	/*  8-bit R/O: Basic Status Reg */

/*
 * Attention Register (CORV_REG_ATTN)
 * Upper nibble = request type; lower nibble = LDN (0x0..0xE target, 0xF HBA)
 */
#define CORV_ATTN_IMM_CMD	0x10	/* Immediate command in CIR */
#define CORV_ATTN_SCB		0x30	/* Standard SCB physical addr in CIR */
#define CORV_ATTN_LONG_SCB	0x40	/* Long SCB physical addr in CIR */
#define CORV_ATTN_EOI		0xe0	/* End of Interrupt for LDN */

#define CORV_LDN_MAX		15	/* 0x0..0xE for targets */
#define CORV_LDN_HBA		0x0f	/* 0xF for host adapter */

/*
 * Basic Control Register (CORV_REG_BCR)
 */
#define CORV_BCR_HW_RESET	0x80	/* Hardware reset */
#define CORV_BCR_ENABLE_DMA	0x02	/* Enable bus-master DMA */
#define CORV_BCR_ENABLE_INTR	0x01	/* Enable host interrupts */

/*
 * Interrupt Status Register (CORV_REG_ISR)
 * Upper nibble = event code; lower nibble = LDN
 */
#define CORV_ISR_EVENT_MASK	0xf0
#define CORV_ISR_LDN_MASK	0x0f

#define CORV_ISR_RESET_OK	0x00	/* Hardware reset POST complete (0x0F) */
#define CORV_ISR_SCB_OK		0x10	/* SCB completed normally */
#define CORV_ISR_BUS_FAULT	0x30	/* POST complete w/ SCSI bus fault (0x3F) */
#define CORV_ISR_SCB_RETRY	0x50	/* SCB completed with retries */
#define CORV_ISR_SG_FULL	0x60	/* Loop scatter buffer full */
#define CORV_ISR_HW_FAIL	0x70	/* Adapter hardware failure */
#define CORV_ISR_IMM_OK		0xa0	/* Immediate command completed */
#define CORV_ISR_CMD_FAIL	0xc0	/* Command completed with failure */
#define CORV_ISR_CMD_ERR	0xe0	/* Command error */
#define CORV_ISR_SEQ_ERR	0xf0	/* Software sequencing error */

/*
 * Basic Status Register (CORV_REG_BSR)
 */
#define CORV_BSR_CMD_FULL	0x08	/* Command interface register full */
#define CORV_BSR_CMD_EMPTY	0x04	/* Command interface register empty */
#define CORV_BSR_INTR_REQ	0x02	/* Interrupt pending */
#define CORV_BSR_BUSY		0x01	/* Adapter busy */

/*
 * Immediate Commands (low 16 bits of CIR)
 */
#define CORV_IMM_RESET		0x0400	/* Reset adapter or device */
#define CORV_IMM_FEATURE_CTRL	0x040c	/* Feature control */
#define CORV_IMM_DMA_PACING	0x040d	/* DMA pacing control */
#define CORV_IMM_ASSIGN		0x040e	/* Assign (bus, pun, lun) -> LDN */
#define CORV_IMM_ABORT		0x040f	/* Abort command on LDN */
#define CORV_IMM_FORMAT_PREP	0x0417	/* Format prepare */

#define CORV_ASSIGN_SET		0	/* Bit 23 = 0: assign/overwrite LDN */
#define CORV_ASSIGN_REMOVE	1	/* Bit 23 = 1: Corvette = REMOVE ALL LDNs 0..14 (0xCF if any busy); Spock = remove single LDN */

/*
 * FEATURE CONTROL (0x040C) upper-16-bit parameter fields
 */
#define CORV_FEAT_TIMEOUT_MASK	0x1fff	/* Bits 28:16: watchdog timeout (s) */
#define CORV_FEAT_RATE_SHIFT	13	/* Bits 31:29: ext sync rate index */
#define CORV_FEAT_DEFAULT_TIMEOUT 45	/* Default 45s adapter timeout */

/*
 * SCB Command Words (little-endian)
 */
#define CORV_CMD_NO_SYNC	0x0040	/* Disable synchronous negotiation */
#define CORV_CMD_NO_DISCONNECT	0x0080	/* Disable disconnect */

#define CORV_CMD_READ_DATA	0x1c01
#define CORV_CMD_WRITE_DATA	0x1c02
#define CORV_CMD_READ_VERIFY	0x1c03
#define CORV_CMD_WRITE_VERIFY	0x1c04
#define CORV_CMD_GET_COMPLETE	0x1c07
#define CORV_CMD_REQUEST_SENSE	0x1c08
#define CORV_CMD_READ_CAPACITY	0x1c09
#define CORV_CMD_GET_POS_INFO	0x1c0a
#define CORV_CMD_INQUIRY	0x1c0b
#define CORV_CMD_FORMAT_UNIT	0x1c16
#define CORV_CMD_REASSIGN_BLK	0x1c18
#define CORV_CMD_SET_MAX_LBA	0x1c1a	/* Undocumented ref-part fencing */
#define CORV_CMD_OTHER_SCSI	0x241f	/* Send raw SCSI CDB (Long SCB) */
#define CORV_CMD_GET_LDN_MAP	0x1c2a	/* Get LDN Assignment Map (32 B) */

/*
 * GET LDN ASSIGNMENT MAP (0x1C2A) 16-entry LE uint16_t bitfields
 */
#define CORV_LDNMAP_ASSIGNED	0x8000	/* Entry is assigned */
#define CORV_LDNMAP_TARGET	0x4000	/* Target mode (0 = Initiator) */
#define CORV_LDNMAP_LUN4	0x1000	/* Extended LUN bit 4 */
#define CORV_LDNMAP_BUS1	0x0100	/* 1 = Bus 1 (External), 0 = Bus 0 */
#define CORV_LDNMAP_LUN_MASK	0x00f0	/* SCSI LUN bits 3:0 */
#define CORV_LDNMAP_LUN_SHIFT	4
#define CORV_LDNMAP_PUN_MASK	0x000f	/* SCSI PUN (Target ID) bits 3:0 */

/*
 * SCB Enable Word Flags (little-endian)
 */
#define CORV_ENA_READ_CTRL	0x8000	/* 1 = data-in (read), 0 = data-out */
#define CORV_ENA_TSB_ON_ERR	0x4000	/* Report TSB only on error */
#define CORV_ENA_RETRY		0x2000	/* Retry enable */
#define CORV_ENA_SG_LIST	0x1000	/* sys_buf_adr points to S/G list */
#define CORV_ENA_SUPPRESS_SHORT	0x0400	/* Suppress short-transfer exception */
#define CORV_ENA_BYPASS_BUF	0x0200	/* Bypass onboard buffer/cache */
#define CORV_ENA_CHAIN_OK	0x0001	/* Chain next SCB on no error */

/*
 * POS Register Bitfields (@8EFC.ADF & Linux ibmmca.c)
 */
#define CORV_POS2_ENABLE	0x01	/* Bit 0 -> adapter enabled */
#define CORV_POS2_IO_MASK	0x0e	/* Bits 3:1 -> I/O index 0..7 */
#define CORV_POS2_IO_SHIFT	1
#define CORV_POS3_ARB_MASK	0x0f	/* Bits 3:0 -> DMA arbitration level */
#define CORV_POS3_ID_HI_BIT	0x10	/* Bit 4 -> HBA SCSI ID bit 3 (F/W) */
#define CORV_POS3_ID_LO_MASK	0xe0	/* Bits 7:5 -> HBA SCSI ID bits 2:0 */
#define CORV_POS3_ID_LO_SHIFT	5
#define CORV_POS4_IRQ11		0x01	/* Bit 0 -> IRQ 11 (when POS6==0) */
#define CORV_POS4_ID_MASK	0x78	/* Bits 6:3 -> HBA SCSI ID */
#define CORV_POS4_ID_SHIFT	3
#define CORV_POS4_MOVE_MODE	0x04	/* Bit 2 -> Move Mode enable */
#define CORV_POS4B_SEPARATE_BUS	0x08	/* Extended POS4B bit 3: Separate/Wide */
#define CORV_POS4B_NOPARITY	0x80	/* Extended POS4B bit 7: Parity disabled */
#define CORV_POS5_STREAM_100NS	0x01	/* Bit 0 -> 100ns streaming data */
#define CORV_POS7_TARGET_DIS	0x80	/* Bit 7 -> 1 = Target Mode disabled */
#define CORV_POS7_DISCON_DIS	0x40	/* Bit 6 -> 1 = Disconnect disabled */
#define CORV_POS7_BUS_SEPARATE	0x08	/* Bit 3 -> 1 = Separate, 0 = Combined */
#define CORV_POS7_FAST_EXT	0x04	/* Bit 2 -> 1 = Fast SCSI External */
#define CORV_POS7_WIDE_EXT_DIS	0x02	/* Bit 1 -> 1 = Wide Ext disabled */
#define CORV_POS7_WIDE_INT_DIS	0x01	/* Bit 0 -> 1 = Wide Int disabled */

#define CORV_POS_INFO_LEN_FW	256	/* Full GET_POS_INFO buffer for F/W */
#define CORV_POS_INFO_LEN_STD	18	/* Standard GET_POS_INFO for Spock */

/*
 * Wire-level DMA structures (all fields little-endian)
 */
struct corv_sge {
	uint32_t	sge_addr;
	uint32_t	sge_len;
} __packed;

struct corv_scb {
	uint16_t	scb_cmd;
	uint16_t	scb_enable;
	union {
		uint32_t	lba;
		uint32_t	cdb_len;	/* Low byte: 6, 10, or 12 */
	} scb_u1;
	uint32_t	scb_buf_addr;
	uint32_t	scb_buf_len;
	uint32_t	scb_tsb_addr;
	uint32_t	scb_chain_addr;
	union {
		struct {
			uint16_t	count;
			uint16_t	length;
		} blk;
		uint8_t		cdb[12];
	} scb_u2;
} __packed;

/*
 * TSB Status Flags (tsb_retry_count upper bits) & Error Codes (Rev 0x77)
 */
#define CORV_TSB_FLAG_PHASE_ERR	0x1000	/* SCSI bus phase error */
#define CORV_TSB_FLAG_ERR_LOG	0x4000	/* Error recorded in flash errlog */

#define CORV_DEV_ERR_BUS_RESET	0x01	/* SCSI bus reset */
#define CORV_DEV_ERR_PARITY	0x02	/* SCSI bus parity error */
#define CORV_DEV_ERR_TERM0	0x04	/* Bus 0 termination power fault */
#define CORV_DEV_ERR_TERM1	0x05	/* Bus 1 termination power fault */
#define CORV_DEV_ERR_DIFF0	0x06	/* Bus 0 differential sense fault */
#define CORV_DEV_ERR_DIFF1	0x07	/* Bus 1 differential sense fault */
#define CORV_DEV_ERR_SELTIMEOUT	0x10	/* Target selection timeout */
#define CORV_DEV_ERR_BUS_FREE	0x11	/* Unexpected SCSI bus free */
#define CORV_DEV_ERR_PHASE	0x13	/* Unexpected SCSI bus phase */
#define CORV_DEV_ERR_UNDERRUN	0x20	/* Data underrun */

#define CORV_CMD_ERR_ABORTED	0x04	/* Command aborted */
#define CORV_CMD_ERR_UNASSIGNED	0x0a	/* Unassigned LDN */
#define CORV_CMD_ERR_DMA_0	0x20	/* MCA host-bus DMA error (0) */
#define CORV_CMD_ERR_TIMEOUT	0x21	/* Adapter command watchdog timeout */
#define CORV_CMD_ERR_DMA_2	0x22	/* MCA host-bus DMA error (2) */
#define CORV_CMD_ERR_BUS_HUNG	0x24	/* SCSI bus hung */

struct corv_tsb {
	uint16_t	tsb_end_status;
	uint16_t	tsb_retry_count;
	uint32_t	tsb_residual;
	uint32_t	tsb_sge_addr;
	uint16_t	tsb_status_len;
	uint8_t		tsb_dev_status;		/* SCSI status byte */
	uint8_t		tsb_cmd_status;
	uint8_t		tsb_dev_error;
	uint8_t		tsb_cmd_error;
	uint16_t	tsb_reserved2;
	uint16_t	tsb_reserved3;
	uint32_t	tsb_last_scb_addr;
} __packed;

struct corv_pos_info {
	uint16_t	pos_id;
	uint8_t		pos_3a;
	uint8_t		pos_2;
	uint8_t		int_level;
	uint8_t		pos_4a;
	uint16_t	connector_size;
	uint8_t		num_luns;
	uint8_t		num_puns;
	uint8_t		pacing_factor;
	uint8_t		num_ldns;
	uint8_t		eoi_off;
	uint8_t		max_busy;
	uint16_t	cache_stat;
	uint16_t	retry_stat;
	uint8_t		pos_4b;
	uint8_t		pos_3b;
	uint8_t		pos_6;
	uint8_t		pos_5;
	uint16_t	max_overlap;
	uint16_t	num_bus;
} __packed;

/*
 * Userland telemetry snapshot exposed via read-only sysctl hw.corvN.telemetry
 * (CTLTYPE_STRUCT). Field ordering places all 64-bit counters first so offsets
 * and total size (440 bytes) are identical across 32-bit i386 and 64-bit hosts
 * without unaligned __packed accesses.
 */
#define CORV_TELEMETRY_VERSION		1U

#define CORV_TFLAG_IS_CORVETTE		0x0001U
#define CORV_TFLAG_IS_32BIT_DMA		0x0002U
#define CORV_TFLAG_SEPARATE_BUS		0x0004U
#define CORV_TFLAG_OFFLINE		0x0008U
#define CORV_TFLAG_RESETTING		0x0010U
#define CORV_TFLAG_NOSYNC		0x0020U
#define CORV_TFLAG_NODISCON		0x0040U
#define CORV_TFLAG_DEBUG		0x0080U
#define CORV_TFLAG_ERRATUM_BARRIER	0x0100U
#define CORV_TFLAG_AUDIT_VALID		0x0200U
#define CORV_TFLAG_LAST_TSB_VALID	0x0400U
#define CORV_TFLAG_LAST_TSB_FAULT	0x0800U

#define CORV_SG_BUCKETS			5U	/* 1, 2-4, 5-12, 13-16, 17 */

#define CORV_LDNT_MAPPED		0x01U
#define CORV_LDNT_BUSY			0x02U
#define CORV_LDNT_ABORTING		0x04U
#define CORV_LDNT_NOSYNC		0x08U
#define CORV_LDNT_HW_SAMPLED		0x10U

struct corv_ldn_telemetry {
	uint16_t	clt_hw_word;	/* Last SCB 0x1C2A 16-bit entry */
	uint8_t		clt_flags;	/* CORV_LDNT_* */
	uint8_t		clt_bus;
	uint8_t		clt_target;
	uint8_t		clt_lun;
	uint8_t		clt_lru_rank;	/* 1 = MRU .. 15 = LRU, 0 = unmapped */
	uint8_t		clt_pad;
};

struct corv_telemetry {
	/* 23 x uint64_t = 184 bytes */
	uint64_t	ct_bus_cmds[2];
	uint64_t	ct_bus_read_bytes[2];
	uint64_t	ct_bus_write_bytes[2];
	uint64_t	ct_sg_hist[CORV_SG_BUCKETS];
	uint64_t	ct_short_writes;
	uint64_t	ct_lru_hits;
	uint64_t	ct_lru_misses;
	uint64_t	ct_dma_retries;
	uint64_t	ct_dma_errors;
	uint64_t	ct_scsi_parity;
	uint64_t	ct_fw_timeouts;
	uint64_t	ct_aborts;
	uint64_t	ct_dev_resets;
	uint64_t	ct_soft_resets;
	uint64_t	ct_hw_resets;
	uint64_t	ct_ldn_evictions;

	/* 6 x uint32_t = 24 bytes (offset 184..207) */
	uint32_t	ct_version;
	uint32_t	ct_flags;
	uint32_t	ct_iobase;
	uint32_t	ct_reset_gen;
	uint32_t	ct_active_count;
	uint32_t	ct_audit_mismatches;

	/* 16 bytes of 16-bit / 8-bit identity & config (offset 208..223) */
	uint16_t	ct_mca_id;
	uint16_t	ct_fw_rev;
	uint16_t	ct_fw_timeout;
	uint8_t		ct_slot;	/* 1-based MCA slot number */
	uint8_t		ct_irq;
	uint8_t		ct_pacing;
	uint8_t		ct_pos4b;
	uint8_t		ct_nbus;
	uint8_t		ct_ntargets;
	uint8_t		ct_adapter_id[2];
	uint8_t		ct_last_tsb_ldn;
	uint8_t		ct_last_tsb_event;

	/* 26-byte TSB + 6-byte pad = 32 bytes (offset 224..255) */
	struct corv_tsb	ct_last_tsb;
	uint8_t		ct_tsb_pad[6];

	/* Printable VPD1 summary = 64 bytes (offset 256..319) */
	char		ct_vpd[64];

	/* 15 x 8-byte LDN entries = 120 bytes (offset 320..439) */
	struct corv_ldn_telemetry ct_ldn[CORV_LDN_MAX];
};

#endif /* _DEV_MCA_CORVREG_H_ */
