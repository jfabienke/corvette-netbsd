/*	$NetBSD$	*/

/*-
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (MCA ID 0x8EFC)
 * and Stage 1 Spock (0x8EFF/0x8EFE) bring-up driver for NetBSD/mca.
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD$");

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/device.h>
#include <sys/kernel.h>
#include <sys/buf.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/endian.h>
#include <sys/intr.h>
#include <sys/mutex.h>
#ifdef _KERNEL
#include <sys/evcnt.h>
#include <sys/sysctl.h>
#endif

#include <dev/scsipi/scsi_all.h>
#include <dev/scsipi/scsipi_all.h>
#include <dev/scsipi/scsiconf.h>

#include <dev/mca/mcareg.h>
#include <dev/mca/mcavar.h>
#include <dev/mca/mcadevs.h>

#include <dev/mca/corvreg.h>

#define CORV_MAX_BUS		2	/* Bus 0 (Internal) + Bus 1 (External) */
#define CORV_MAX_SG		17	/* Rev 0x77 hard limit (<= 0x88 bytes) */
#define CORV_MAX_XFER		(64 * 1024)
#define CORV_CMD_TIMEOUT_US	500000
#define CORV_ABORT_TIMEOUT_MS	2000

/* Optional cf_flags (kernel config or userconf) */
#define CORV_FLAG_NOSYNC	0x01	/* Force CORV_CMD_NO_SYNC (async) */
#define CORV_FLAG_NODISCON	0x02	/* Force CORV_CMD_NO_DISCONNECT */
#define CORV_FLAG_DEBUG		0x04	/* Enable verbose POS/TSB logging */

struct corv_softc;

struct corv_ccb {
	struct corv_softc	*ccb_sc;
	struct scsipi_xfer	*ccb_xs;
	bus_dmamap_t		 ccb_dmamap;
	callout_t		 ccb_timeout;
	bool			 ccb_armed;
	int			 ccb_ldn;
	int			 ccb_flags;
	uint64_t		 ccb_seq;	/* Monotonic command token */
#define CORV_CCB_ACTIVE		0x01
#define CORV_CCB_SMALL_WRITE	0x02
#define CORV_CCB_ABORTING	0x04
#define CORV_CCB_DEV_RESETTING	0x08
};

struct corv_ldn {
	int			 ldn_bus;
	int			 ldn_target;
	int			 ldn_lun;
	bool			 ldn_mapped;
	bool			 ldn_busy;
	bool			 ldn_reserved;		/* Held across ASSIGN */
	bool			 ldn_draining;		/* Waiting for callout */
	bool			 ldn_abort_ack_pending;	/* Waiting for late ABORT */
	bool			 ldn_hw_sampled;	/* SCB 0x1C2A word valid */
	uint16_t		 ldn_hw_word;		/* Last SCB 0x1C2A word */
	uint64_t		 ldn_last_used;
	struct corv_ccb		*ldn_ccb;
};

struct corv_dma_pool {
	struct corv_scb		 scb[CORV_LDN_MAX + 1];
	struct corv_tsb		 tsb[CORV_LDN_MAX + 1];
	struct corv_sge		 sge[CORV_LDN_MAX][CORV_MAX_SG];
	union {
		struct corv_pos_info	 info;
		uint8_t			 raw[CORV_POS_INFO_LEN_FW];
	} pos_buf;
	uint16_t		 ldn_map[CORV_LDN_MAX + 1];
};

struct corv_stats {
	uint64_t		 dma_retries;
	uint64_t		 dma_errors;
	uint64_t		 scsi_parity;
	uint64_t		 fw_timeouts;
	uint64_t		 aborts;
	uint64_t		 dev_resets;
	uint64_t		 soft_resets;
	uint64_t		 hw_resets;
	uint64_t		 ldn_evictions;
	uint64_t		 bus_cmds[CORV_MAX_BUS];
	uint64_t		 bus_read_bytes[CORV_MAX_BUS];
	uint64_t		 bus_write_bytes[CORV_MAX_BUS];
	uint64_t		 sg_hist[CORV_SG_BUCKETS];
	uint64_t		 short_writes;
	uint64_t		 lru_hits;
	uint64_t		 lru_misses;
};

struct corv_softc {
	device_t		 sc_dev;
	bus_space_tag_t		 sc_iot;
	bus_space_handle_t	 sc_ioh;
	bus_dma_tag_t		 sc_dmat;	/* control pool DMA tag */
	bus_dma_tag_t		 sc_data_dmat;	/* 32-bit zero-copy data tag */
	mca_chipset_tag_t	 sc_mc;		/* MCA chipset for POS isolation */
	int			 sc_slot;	/* MCA slot number (0..7) */
	uint32_t		 sc_iobase;	/* Base I/O port (0x3540..0x3578) */
	void			*sc_ih;
	kmutex_t		 sc_lock;

	uint16_t		 sc_mca_id;
	uint16_t		 sc_fw_rev;	/* Microcode revision (conn[11:0]) */
	uint8_t			 sc_pacing;	/* DMA pacing factor (25..100%) */
	uint8_t			 sc_pos4b;	/* Extended config byte (+0x12) */
	char			 sc_vpd[64];	/* Printable VPD1 summary */
	bool			 sc_is_corvette;
	bool			 sc_is_32bit_slot;
	bool			 sc_separate_bus; /* POS4B bit 3: Separate/16-ID */
	bool			 sc_nosync;	/* Force CORV_CMD_NO_SYNC */
	bool			 sc_nodiscon;	/* Force CORV_CMD_NO_DISCONNECT */
	bool			 sc_debug;	/* Verbose POS/TSB logging */
	uint16_t		 sc_fw_timeout;	/* Firmware watchdog timeout (s) */
	uint8_t			 sc_ext_rate;	/* External bus sync rate index */
	uint16_t		 sc_target_nosync[CORV_MAX_BUS];
	int			 sc_nbus;
	int			 sc_ntargets;
	int			 sc_adapter_id[CORV_MAX_BUS];
	int			 sc_irq;
	struct corv_stats	 sc_stats;
	int			 sc_last_audit_mismatches;
	bool			 sc_last_audit_valid;
	struct corv_tsb		 sc_last_tsb;
	uint8_t			 sc_last_tsb_ldn;
	uint8_t			 sc_last_tsb_event;
	bool			 sc_last_tsb_valid;
	bool			 sc_last_tsb_fault;
#ifdef _KERNEL
	struct sysctllog	*sc_clog;
	struct evcnt		 sc_ev_dma_retries;
	struct evcnt		 sc_ev_dma_errors;
	struct evcnt		 sc_ev_scsi_parity;
	struct evcnt		 sc_ev_fw_timeouts;
	struct evcnt		 sc_ev_aborts;
	struct evcnt		 sc_ev_dev_resets;
	struct evcnt		 sc_ev_soft_resets;
	struct evcnt		 sc_ev_hw_resets;
	struct evcnt		 sc_ev_ldn_evictions;
#endif

	/* DMA control pool */
	bus_dmamap_t		 sc_pool_map;
	bus_dma_segment_t	 sc_pool_seg;
	struct corv_dma_pool	*sc_pool;
	bus_addr_t		 sc_pool_paddr;

	/* Dynamic LDN table (0..14) */
	struct corv_ldn		 sc_ldn[CORV_LDN_MAX];
	struct corv_ccb		 sc_ccbs[CORV_LDN_MAX];
	uint64_t		 sc_lru_clock;
	int			 sc_active_count;
	bool			 sc_erratum_barrier;
	bool			 sc_resetting;
	bool			 sc_offline;	/* Recovery failed; DMA halted */
	uint32_t		 sc_reset_gen;	/* Bumped on every HBA reset */
	uint64_t		 sc_cmd_seq;	/* Monotonic CCB token */

	/* HBA (LDN 0xF) serialized synchronous command completion state */
	bool			 sc_hba_busy;
	bool			 sc_hba_done;
	uint8_t			 sc_hba_event;
	bool			 sc_sync_clear_pending;
	bool			 sc_post_fault_pending;

	/* scsipi(9) state */
	struct scsipi_adapter	 sc_adapter;
	struct scsipi_channel	 sc_chan[CORV_MAX_BUS];
};

#ifdef _KERNEL
#define CORV_STAT_INC(sc, name) do {					\
	(sc)->sc_stats.name++;						\
	(sc)->sc_ev_##name.ev_count++;					\
} while (0)
#else
#define CORV_STAT_INC(sc, name) do {					\
	(sc)->sc_stats.name++;						\
} while (0)
#endif

static int	corv_mca_match(device_t, cfdata_t, void *);
static void	corv_mca_attach(device_t, device_t, void *);
static bool	corv_shutdown(device_t, int);
static int	corv_intr(void *);
static int	corv_intr_locked(struct corv_softc *, uint8_t *);
static void	corv_timeout(void *);
static void	corv_scsipi_request(struct scsipi_channel *,
		    scsipi_adapter_req_t, void *);
static void	corv_minphys(struct buf *);

static int	corv_wait_not_busy(struct corv_softc *, int);
static int	corv_wait_cmd_empty(struct corv_softc *, int);
static int	corv_issue_cmd(struct corv_softc *, uint32_t, uint8_t);
static int	corv_poll_hba(struct corv_softc *, int, uint8_t);
static int	corv_soft_adapter_reset_raw(struct corv_softc *);
static int	corv_hw_reset_raw(struct corv_softc *);
static void	corv_hba_reset_locked(struct corv_softc *, int);
static int	corv_get_pos_info(struct corv_softc *);
static int	corv_read_hba_tsb_locked(struct corv_softc *,
		    struct corv_tsb *);
static int	corv_feature_control_locked(struct corv_softc *, int,
		    uint16_t, uint8_t);
static int	corv_set_nosync_locked(struct corv_softc *, bool);
static int	corv_set_pacing_locked(struct corv_softc *, int);
static int	corv_set_fw_timeout_locked(struct corv_softc *, int);
static int	corv_audit_ldn_map_locked(struct corv_softc *, int *);
static void	corv_fill_telemetry_locked(const struct corv_softc *,
		    struct corv_telemetry *) __attribute__((unused));
static int	corv_assign_ldn(struct corv_softc *, int, int, int, int, int);
static int	corv_alloc_ldn(struct corv_softc *, int, int, int);

CFATTACH_DECL_NEW(corv_mca, sizeof(struct corv_softc),
    corv_mca_match, corv_mca_attach, NULL, NULL);

static inline uint8_t
corv_read_1(struct corv_softc *sc, bus_size_t reg)
{
	return bus_space_read_1(sc->sc_iot, sc->sc_ioh, reg);
}

static inline void
corv_write_1(struct corv_softc *sc, bus_size_t reg, uint8_t val)
{
	bus_space_write_1(sc->sc_iot, sc->sc_ioh, reg, val);
}

static inline void
corv_write_4(struct corv_softc *sc, bus_size_t reg, uint32_t val)
{
	bus_space_write_4(sc->sc_iot, sc->sc_ioh, reg, val);
}

static int
corv_mca_match(device_t parent, cfdata_t match, void *aux)
{
	struct mca_attach_args *ma = aux;

	switch (ma->ma_id) {
	case MCA_PRODUCT_IBM_SCSI2_FW:
	case MCA_PRODUCT_IBM_SCSI_CACHE:
	case MCA_PRODUCT_IBM_SCSI:
		return 1;
	default:
		return 0;
	}
}

static int
corv_wait_not_busy(struct corv_softc *sc, int timeout_us)
{
	while (timeout_us-- > 0) {
		if ((corv_read_1(sc, CORV_REG_BSR) & CORV_BSR_BUSY) == 0)
			return 0;
		delay(1);
	}
	return ETIMEDOUT;
}

static int
corv_wait_cmd_empty(struct corv_softc *sc, int timeout_us)
{
	while (timeout_us-- > 0) {
		uint8_t bsr = corv_read_1(sc, CORV_REG_BSR);
		if ((bsr & CORV_BSR_CMD_FULL) == 0 &&
		    (bsr & CORV_BSR_BUSY) == 0)
			return 0;
		delay(1);
	}
	return ETIMEDOUT;
}

static int
corv_issue_cmd(struct corv_softc *sc, uint32_t cir_val, uint8_t attn)
{
	int err;

	err = corv_wait_cmd_empty(sc, CORV_CMD_TIMEOUT_US);
	if (err != 0)
		return err;

	corv_write_4(sc, CORV_REG_CIR, cir_val);
	corv_write_1(sc, CORV_REG_ATTN, attn);
	return 0;
}

/*
 * Poll for a specific HBA-level (LDN 0xF) interrupt completion event.
 * Callers must serialize via sc->sc_hba_busy so concurrent target completions
 * dispatched through corv_intr_locked() cannot reenter HBA transactions.
 */
static int
corv_poll_hba(struct corv_softc *sc, int timeout_us, uint8_t expected_event)
{
	uint32_t start_gen = sc->sc_reset_gen;

	sc->sc_hba_done = false;
	sc->sc_hba_event = 0;

	while (timeout_us-- > 0) {
		(void)corv_intr_locked(sc, NULL);
		if (!sc->sc_resetting &&
		    (sc->sc_reset_gen != start_gen || sc->sc_offline))
			return ECANCELED;
		if (sc->sc_hba_done) {
			uint8_t ev = sc->sc_hba_event;
			sc->sc_hba_done = false;
			if (ev == expected_event)
				return 0;
			if (expected_event == CORV_ISR_RESET_OK &&
			    ev == CORV_ISR_BUS_FAULT) {
				sc->sc_post_fault_pending = true;
				aprint_error_dev(sc->sc_dev,
				    "POST completed with SCSI bus/termination "
				    "fault (ISR 0x3F); continuing\n");
				return 0;
			}
			if (expected_event == CORV_ISR_SCB_OK &&
			    ev == CORV_ISR_SCB_RETRY)
				return 0;
			return EIO;
		}
		delay(1);
	}
	return ETIMEDOUT;
}

/*
 * Perform a soft adapter reset (IM_RESET 0x0400 on LDN 0xF -> 0xAF).
 * On Corvette Rev 0x77, this halts all active MCA DMA, cancels all active
 * LDNs 0..14, and resets the SCSI buses without rebooting the 80C186.
 */
static int
corv_soft_adapter_reset_raw(struct corv_softc *sc)
{
	int err;

	sc->sc_post_fault_pending = false;
	err = corv_issue_cmd(sc, CORV_IMM_RESET,
	    CORV_ATTN_IMM_CMD | CORV_LDN_HBA);
	if (err != 0)
		return err;

	err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_IMM_OK);
	if (err == 0)
		CORV_STAT_INC(sc, soft_resets);
	return err;
}

/*
 * Perform low-level hardware reset and drain the post-reset 0x0F (or 0x3F
 * bus-fault warning, optionally followed by 0x0F if a transient bus fault
 * clears) interrupt. Leaves DMA enabled and host interrupts masked on
 * success; on failure, disables DMA and interrupts before returning.
 */
static int
corv_hw_reset_raw(struct corv_softc *sc)
{
	int err, settle;

	sc->sc_post_fault_pending = false;
	corv_write_1(sc, CORV_REG_BCR, CORV_BCR_HW_RESET);
	delay(50);
	corv_write_1(sc, CORV_REG_BCR, CORV_BCR_ENABLE_DMA);

	err = corv_wait_not_busy(sc, CORV_CMD_TIMEOUT_US);
	if (err == 0)
		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_RESET_OK);

	/*
	 * If POST reported 0x3F (bus/termination fault) and a transient fault
	 * already cleared into a queued 0x0F in the ISR FIFO, drain it now;
	 * if 0x0F arrives asynchronously later, sc_post_fault_pending will
	 * consume that single 0x0F in corv_intr_locked() without poisoning an
	 * in-flight LDN 0xF command.
	 */
	if (err == 0 && sc->sc_post_fault_pending) {
		for (settle = 0; settle < 100 && sc->sc_post_fault_pending;
		    settle++) {
			if ((corv_read_1(sc, CORV_REG_BSR) &
			    CORV_BSR_INTR_REQ) != 0)
				(void)corv_intr_locked(sc, NULL);
			if (sc->sc_post_fault_pending)
				delay(1);
		}
	}

	if (err != 0) {
		sc->sc_post_fault_pending = false;
		corv_write_1(sc, CORV_REG_BCR, 0);
	}
	return err;
}

/*
 * Cancel a CCB's callout safely from locked context. If the callout has
 * already fired and is racing for sc_lock, mark ldn_draining so the LDN
 * cannot be reused until corv_timeout() enters and clears ldn_draining.
 */
static void
corv_cancel_callout_locked(struct corv_softc *sc, struct corv_ccb *ccb)
{
	int ldn = ccb->ccb_ldn;

	if (!ccb->ccb_armed)
		return;

	if (callout_stop(&ccb->ccb_timeout)) {
		/* Expired/firing: defer LDN reuse until corv_timeout drains */
		sc->sc_ldn[ldn].ldn_draining = true;
	} else {
		ccb->ccb_armed = false;
	}
}

/*
 * Attempt MCA slot-level card disable via POS Register 2 bit 0 (Card Enable).
 * Returns true only if POS2 readback confirms bit 0 is cleared (bus-master
 * DMA and I/O decode electrically isolated from the Micro Channel bus).
 */
static bool
corv_mca_isolate_slot(struct corv_softc *sc)
{
	int pos2;

	if (sc->sc_slot < 0 || sc->sc_slot > 7)
		return false;

	pos2 = mca_conf_read(sc->sc_mc, sc->sc_slot, 2);
	mca_conf_write(sc->sc_mc, sc->sc_slot, 2, pos2 & ~CORV_POS2_ENABLE);
	pos2 = mca_conf_read(sc->sc_mc, sc->sc_slot, 2);
	return (pos2 & CORV_POS2_ENABLE) == 0;
}

/*
 * Escalation path when an LDN abort fails or times out: hard-reset the HBA
 * so all DMA ceases before unloading any in-flight DMA mappings or completing
 * transfers. If hardware reset fails, attempt MCA POS2 slot isolation:
 *  - If POS2 readback confirms slot disable, take the adapter offline and
 *    safely unload DMA & complete outstanding transfers with error.
 *  - If hardware isolation cannot be verified, take the adapter offline with
 *    BCR=0 and retain all outstanding DMA mappings so NetBSD cannot reuse
 *    memory the stuck adapter may still access.
 * Must be called with sc_lock held.
 */
static void
corv_hba_reset_locked(struct corv_softc *sc, int timedout_ldn)
{
	struct scsipi_xfer *done_xs[CORV_LDN_MAX];
	int done_err[CORV_LDN_MAX];
	int ndone = 0, i, err;
	bool remove_failed = false;
	bool isolated_offline = false;
	bool soft_ok = false;
	bool was_hba_busy;

	if (sc->sc_resetting || sc->sc_offline)
		return;
	was_hba_busy = sc->sc_hba_busy;
	sc->sc_resetting = true;
	sc->sc_hba_busy = true;
	sc->sc_reset_gen++;

	/*
	 * 1. Quiesce all adapter DMA BEFORE unloading any DMA mappings or
	 *    releasing buffers back to NetBSD.
	 *    On Corvette I/O escalations (timedout_ldn != CORV_LDN_HBA) when
	 *    LDN 0xF had no concurrent transaction in flight (!was_hba_busy),
	 *    try a soft adapter reset (IM_RESET on LDN 0xF -> 0xAF) first so
	 *    DMA halts and SCSI buses reset without rebooting the 80C186.
	 */
	if (sc->sc_is_corvette && timedout_ldn != CORV_LDN_HBA &&
	    !was_hba_busy) {
		aprint_error_dev(sc->sc_dev,
		    "escalating to soft adapter reset to quiesce DMA "
		    "(ldn %d)\n", timedout_ldn);
		if (corv_soft_adapter_reset_raw(sc) == 0) {
			soft_ok = true;
		} else {
			aprint_error_dev(sc->sc_dev,
			    "soft adapter reset failed; escalating to hardware "
			    "reset (ldn %d)\n", timedout_ldn);
		}
	} else {
		aprint_error_dev(sc->sc_dev,
		    "escalating to hardware reset to quiesce DMA (ldn %d)\n",
		    timedout_ldn);
	}

	if (!soft_ok) {
		CORV_STAT_INC(sc, hw_resets);
		err = corv_hw_reset_raw(sc);
		if (err != 0) {
			corv_write_1(sc, CORV_REG_BCR, 0);
			if (corv_mca_isolate_slot(sc)) {
				aprint_error_dev(sc->sc_dev,
				    "hardware reset failed (%d); isolated MCA "
				    "slot %d via POS2 and taking adapter "
				    "offline\n", err, sc->sc_slot + 1);
				isolated_offline = true;
			} else {
				aprint_error_dev(sc->sc_dev,
				    "hardware reset failed (%d) and MCA slot "
				    "isolation unconfirmed; taking adapter "
				    "offline and retaining DMA ownership\n",
				    err);
				for (i = 0; i < CORV_LDN_MAX; i++) {
					if ((sc->sc_ldn[i].ldn_busy &&
					     sc->sc_ldn[i].ldn_ccb != NULL) ||
					    sc->sc_ldn[i].ldn_abort_ack_pending)
						corv_cancel_callout_locked(sc,
						    &sc->sc_ccbs[i]);
					sc->sc_ldn[i].ldn_reserved = false;
					sc->sc_ldn[i].ldn_abort_ack_pending =
					    false;
				}
				sc->sc_offline = true;
				sc->sc_hba_busy = false;
				sc->sc_resetting = false;
				return;
			}
		}
	}

	/* 2. Hardware DMA is quiesced/isolated: tear down in-flight CCBs */
	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (sc->sc_ldn[i].ldn_busy && sc->sc_ldn[i].ldn_ccb != NULL) {
			struct corv_ccb *ccb = sc->sc_ldn[i].ldn_ccb;
			struct scsipi_xfer *xs = ccb->ccb_xs;

			corv_cancel_callout_locked(sc, ccb);

			if (xs->datalen > 0) {
				bus_dmamap_sync(sc->sc_data_dmat,
				    ccb->ccb_dmamap, 0,
				    ccb->ccb_dmamap->dm_mapsize,
				    (xs->xs_control & XS_CTL_DATA_IN) ?
				    BUS_DMASYNC_POSTREAD :
				    BUS_DMASYNC_POSTWRITE);
				bus_dmamap_unload(sc->sc_data_dmat,
				    ccb->ccb_dmamap);
			}

			done_xs[ndone] = xs;
			if (isolated_offline)
				done_err[ndone] = XS_DRIVER_STUFFUP;
			else
				done_err[ndone] = (i == timedout_ldn ||
				    (ccb->ccb_flags & CORV_CCB_ABORTING)) ?
				    XS_TIMEOUT : XS_RESET;
			ndone++;

			ccb->ccb_xs = NULL;
			ccb->ccb_flags = 0;
			ccb->ccb_seq = 0;
			sc->sc_ldn[i].ldn_busy = false;
			sc->sc_ldn[i].ldn_ccb = NULL;
		} else if (sc->sc_ldn[i].ldn_abort_ack_pending) {
			corv_cancel_callout_locked(sc, &sc->sc_ccbs[i]);
		}
		sc->sc_ldn[i].ldn_mapped = false;
		sc->sc_ldn[i].ldn_reserved = false;
		sc->sc_ldn[i].ldn_abort_ack_pending = false;
		sc->sc_ldn[i].ldn_hw_sampled = false;
		sc->sc_ldn[i].ldn_hw_word = 0;
	}

	sc->sc_active_count = 0;
	sc->sc_erratum_barrier = false;
	sc->sc_sync_clear_pending = false;
	sc->sc_last_audit_mismatches = 0;
	sc->sc_last_audit_valid = false;

	if (isolated_offline) {
		sc->sc_offline = true;
	} else {
		/*
		 * 3. Clear default LDNs (0..14); take offline if it fails.
		 *    On Corvette Rev 0x77, Bit 23 = 1 is a single global
		 *    REMOVE ALL (0..14); on Spock it removes one LDN at a time.
		 */
		if (sc->sc_is_corvette) {
			if (corv_assign_ldn(sc, 0, 0, 0, 0,
			    CORV_ASSIGN_REMOVE) != 0) {
				aprint_error_dev(sc->sc_dev,
				    "post-reset REMOVE_ALL LDNs failed; taking "
				    "adapter offline\n");
				remove_failed = true;
			}
		} else {
			for (i = 0; i < CORV_LDN_MAX; i++) {
				if (corv_assign_ldn(sc, i, 0, 0, 0,
				    CORV_ASSIGN_REMOVE) != 0) {
					aprint_error_dev(sc->sc_dev,
					    "post-reset REMOVE_LDN %d failed; "
					    "taking adapter offline\n", i);
					remove_failed = true;
					break;
				}
			}
		}

		/*
		 * Re-apply user-configured DMA pacing (0x040D) and firmware
		 * watchdog timeout (0x040C) after a full 80C186 BCR hardware
		 * reset so hardware and software sysctl state never diverge.
		 */
		if (!remove_failed && !soft_ok && sc->sc_is_corvette) {
			if (sc->sc_pacing != 100) {
				uint32_t pimm = CORV_IMM_DMA_PACING |
				    (((uint32_t)sc->sc_pacing) << 16);
				if (corv_issue_cmd(sc, pimm,
				    CORV_ATTN_IMM_CMD | CORV_LDN_HBA) != 0) {
					sc->sc_pacing = 100;
				} else {
					int perr = corv_poll_hba(sc,
					    CORV_CMD_TIMEOUT_US,
					    CORV_ISR_IMM_OK);
					if (perr == ETIMEDOUT)
						remove_failed = true;
					else if (perr != 0)
						sc->sc_pacing = 100;
				}
			}
			if (!remove_failed &&
			    sc->sc_fw_timeout != CORV_FEAT_DEFAULT_TIMEOUT) {
				uint32_t fimm = CORV_IMM_FEATURE_CTRL |
				    (((uint32_t)(sc->sc_fw_timeout &
				     CORV_FEAT_TIMEOUT_MASK)) << 16) |
				    (((uint32_t)(sc->sc_ext_rate & 0x07)) <<
				     (16 + CORV_FEAT_RATE_SHIFT));
				if (corv_issue_cmd(sc, fimm,
				    CORV_ATTN_IMM_CMD | CORV_LDN_HBA) != 0) {
					sc->sc_fw_timeout =
					    CORV_FEAT_DEFAULT_TIMEOUT;
				} else {
					int ferr = corv_poll_hba(sc,
					    CORV_CMD_TIMEOUT_US,
					    CORV_ISR_IMM_OK);
					if (ferr == ETIMEDOUT)
						remove_failed = true;
					else if (ferr != 0)
						sc->sc_fw_timeout =
						    CORV_FEAT_DEFAULT_TIMEOUT;
				}
			}
		}

		if (remove_failed) {
			corv_write_1(sc, CORV_REG_BCR, 0);
			(void)corv_mca_isolate_slot(sc);
			sc->sc_offline = true;
		} else {
			corv_write_1(sc, CORV_REG_BCR,
			    CORV_BCR_ENABLE_DMA | CORV_BCR_ENABLE_INTR);
		}
	}

	sc->sc_hba_busy = false;
	sc->sc_resetting = false;

	/* 4. Complete safely-quiesced transfers outside sc_lock */
	mutex_exit(&sc->sc_lock);
	for (i = 0; i < ndone; i++) {
		done_xs[i]->error = done_err[i];
		scsipi_done(done_xs[i]);
	}
	mutex_enter(&sc->sc_lock);
}

/*
 * Extract a printable ASCII summary from the 224-byte flash VPD1 block
 * (GET_POS_INFO offsets 0x20..0xFF), collapsing runs of non-printable/0x00/
 * 0xFF bytes into single spaces and trimming trailing spaces.
 */
static void
corv_extract_vpd(const uint8_t *raw, size_t start, size_t end,
    char *dst, size_t dstsz)
{
	size_t i, out = 0, nprint = 0;
	bool need_space = false;

	if (dstsz == 0)
		return;
	dst[0] = '\0';

	for (i = start; i < end && out + 1 < dstsz; i++) {
		uint8_t c = raw[i];
		if (c > 0x20 && c <= 0x7e) {
			if (need_space && out > 0) {
				if (out + 2 >= dstsz)
					break;
				dst[out++] = ' ';
			}
			dst[out++] = (char)c;
			nprint++;
			need_space = false;
		} else {
			if (out > 0)
				need_space = true;
		}
	}
	while (out > 0 && dst[out - 1] == ' ')
		out--;
	if (nprint < 4)
		out = 0;
	dst[out] = '\0';
}

/*
 * Query adapter configuration via IM_GET_POS_INFO (0x1C0A) on LDN 0xF.
 */
static int
corv_get_pos_info(struct corv_softc *sc)
{
	struct corv_scb *scb = &sc->sc_pool->scb[CORV_LDN_HBA];
	struct corv_pos_info *pi = &sc->sc_pool->pos_buf.info;
	uint32_t buflen = sc->sc_is_corvette ?
	    CORV_POS_INFO_LEN_FW : CORV_POS_INFO_LEN_STD;
	uint16_t pos_id, conn;
	bool header_ok;
	int err = EIO, retr;

	sc->sc_is_32bit_slot = false;

	for (retr = 0; retr < 3; retr++) {
		memset(scb, 0, sizeof(*scb));
		/*
		 * Prefill with 0xFF invalid sentinel so a truncated response
		 * (with CORV_ENA_SUPPRESS_SHORT set) can never leave
		 * connector_size == 0x0000 and falsely enable 32-bit DMA.
		 */
		memset(&sc->sc_pool->pos_buf, 0xff, sizeof(sc->sc_pool->pos_buf));

		scb->scb_cmd = htole16(CORV_CMD_GET_POS_INFO);
		scb->scb_enable = htole16(CORV_ENA_READ_CTRL |
		    CORV_ENA_TSB_ON_ERR | CORV_ENA_RETRY |
		    CORV_ENA_BYPASS_BUF | CORV_ENA_SUPPRESS_SHORT);
		scb->scb_buf_addr = htole32((uint32_t)(sc->sc_pool_paddr +
		    offsetof(struct corv_dma_pool, pos_buf)));
		scb->scb_buf_len = htole32(buflen);
		scb->scb_tsb_addr = htole32((uint32_t)(sc->sc_pool_paddr +
		    offsetof(struct corv_dma_pool, tsb[CORV_LDN_HBA])));

		bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0,
		    sizeof(*sc->sc_pool),
		    BUS_DMASYNC_PREWRITE | BUS_DMASYNC_PREREAD);

		err = corv_issue_cmd(sc,
		    (uint32_t)(sc->sc_pool_paddr +
		    offsetof(struct corv_dma_pool, scb[CORV_LDN_HBA])),
		    CORV_ATTN_SCB | CORV_LDN_HBA);
		if (err != 0) {
			/* Command never submitted; safe to retry */
			err = EBUSY;
			continue;
		}

		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_SCB_OK);
		/*
		 * Never retry on ETIMEDOUT after submission: the SCB may still
		 * be active in firmware and produce a delayed HBA completion.
		 */
		if (err == 0 || err == ECANCELED || err == ETIMEDOUT)
			break;
	}
	if (err != 0)
		return err;

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0, sizeof(*sc->sc_pool),
	    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);

	pos_id = le16toh(pi->pos_id);
	conn = le16toh(pi->connector_size);

	if (pos_id != sc->sc_mca_id) {
		aprint_error_dev(sc->sc_dev,
		    "GET_POS_INFO returned unexpected adapter id 0x%04x "
		    "(expected 0x%04x); retaining conservative 24-bit DMA\n",
		    pos_id, sc->sc_mca_id);
		return EIO;
	}

	/*
	 * Validate GET_POS_INFO header against sentinel 0xFF and known ranges:
	 *  - Corvette Rev 0x77 returns num_luns=32 (0x20), num_puns=30 (0x1E),
	 *    num_ldns=16 (0x10), connector_size=0x0077 (32-bit) / 0x1077
	 *    (16-bit), and num_bus=0x0001 (Move Mode capability word).
	 *  - Spock (0x8EFF/0x8EFE) returns an 18-byte header with num_luns<=8,
	 *    num_puns=7..8, num_ldns<=16 (pos_4b remains 0xFF).
	 */
	header_ok = (pi->pos_2 != 0xff && (pi->pos_2 & CORV_POS2_ENABLE) != 0 &&
	    conn != 0xffff &&
	    pi->num_luns > 0 && pi->num_luns <= 32 &&
	    pi->num_puns >= 7 && pi->num_puns <= 30 &&
	    pi->num_ldns > 0 && pi->num_ldns <= (CORV_LDN_MAX + 1));

	if (header_ok && (conn & 0xf000) == 0) {
		sc->sc_is_32bit_slot = true;
	} else if (!header_ok) {
		aprint_error_dev(sc->sc_dev,
		    "GET_POS_INFO incomplete (pos2=0x%02x conn=0x%04x luns=%u "
		    "puns=%u ldns=%u); retaining conservative 24-bit DMA\n",
		    pi->pos_2, conn, pi->num_luns, pi->num_puns, pi->num_ldns);
		return EIO;
	}

	sc->sc_fw_rev = (uint16_t)(conn & 0x0fff);
	sc->sc_pacing = (pi->pacing_factor >= 0x19 &&
	    pi->pacing_factor <= 0x64) ? pi->pacing_factor : 100;
	sc->sc_pos4b = pi->pos_4b;
	sc->sc_vpd[0] = '\0';

	if (pi->int_level == 11 || pi->int_level == 14)
		sc->sc_irq = pi->int_level;
	if (sc->sc_is_corvette) {
		/*
		 * Extended config byte +0x12 (pos_4b) bit 3 selects Separate
		 * Dual-Bus / 16-ID mode vs. Combined / 8-ID legacy mode.
		 * Require pos_4b != 0xFF before trusting extended fields.
		 */
		if (pi->pos_4b != 0xff)
			sc->sc_ext_rate =
			    (pi->pos_4b & CORV_POS7_FAST_EXT) ? 0 : 3;
		if (pi->pos_4b != 0xff &&
		    (pi->pos_4b & CORV_POS4B_SEPARATE_BUS)) {
			sc->sc_separate_bus = true;
			sc->sc_ntargets = 16;
			sc->sc_nbus = 2;
			sc->sc_adapter_id[0] =
			    ((pi->pos_3a & CORV_POS3_ID_LO_MASK) >>
			    CORV_POS3_ID_LO_SHIFT) |
			    ((pi->pos_3a & CORV_POS3_ID_HI_BIT) >> 1);
			sc->sc_adapter_id[1] = (pi->pos_4a != 0xff) ?
			    ((pi->pos_4a & CORV_POS4_ID_MASK) >>
			    CORV_POS4_ID_SHIFT) : sc->sc_adapter_id[0];
		} else {
			sc->sc_separate_bus = false;
			sc->sc_ntargets = 8;
			sc->sc_nbus = 1;
			if (pi->pos_4b != 0xff) {
				sc->sc_adapter_id[0] =
				    (pi->pos_3a & CORV_POS3_ID_LO_MASK) >>
				    CORV_POS3_ID_LO_SHIFT;
				sc->sc_adapter_id[1] = sc->sc_adapter_id[0];
			}
		}

		corv_extract_vpd(sc->sc_pool->pos_buf.raw, 0x20,
		    sizeof(sc->sc_pool->pos_buf.raw), sc->sc_vpd,
		    sizeof(sc->sc_vpd));

		if (sc->sc_pos4b != 0xff) {
			aprint_normal_dev(sc->sc_dev,
			    "rev 0x%03x, %s bus, int:%s ext:%s ext-%s%s%s, "
			    "pacing %u%%\n",
			    sc->sc_fw_rev,
			    sc->sc_separate_bus ? "separate" : "combined",
			    (sc->sc_pos4b & CORV_POS7_WIDE_INT_DIS) ?
			    "narrow" : "wide",
			    (sc->sc_pos4b & CORV_POS7_WIDE_EXT_DIS) ?
			    "narrow" : "wide",
			    (sc->sc_pos4b & CORV_POS7_FAST_EXT) ?
			    "fast-10MB/s" : "5MB/s",
			    (sc->sc_pos4b & CORV_POS7_DISCON_DIS) ?
			    " nodiscon" : "",
			    (sc->sc_pos4b & CORV_POS4B_NOPARITY) ?
			    " noparity" : "",
			    sc->sc_pacing);
		} else {
			aprint_normal_dev(sc->sc_dev,
			    "rev 0x%03x, %s bus, pacing %u%%\n",
			    sc->sc_fw_rev,
			    sc->sc_separate_bus ? "separate" : "combined",
			    sc->sc_pacing);
		}
		if (sc->sc_vpd[0] != '\0')
			aprint_normal_dev(sc->sc_dev, "VPD: %s\n", sc->sc_vpd);
	}

	if (sc->sc_debug) {
		aprint_normal_dev(sc->sc_dev,
		    "GET_POS_INFO: id=0x%04x irq=%u pos4b=0x%02x puns=%u luns=%u "
		    "ldns=%u cap=0x%04x conn=0x%04x (%u-bit) bus=%d id=%d/%d\n",
		    pos_id, pi->int_level, pi->pos_4b, pi->num_puns,
		    pi->num_luns, pi->num_ldns, le16toh(pi->num_bus), conn,
		    sc->sc_is_32bit_slot ? 32 : 16, sc->sc_nbus,
		    sc->sc_adapter_id[0], sc->sc_adapter_id[1]);
	}
	return 0;
}

/*
 * Read back the adapter-level (LDN 0xF) Termination Status Block via
 * Standard SCB GET COMPLETE STATUS (0x1C07) after an Immediate Command
 * rejection (0xCF / 0xEF). Caller must hold sc_lock and sc_hba_busy.
 */
static int
corv_read_hba_tsb_locked(struct corv_softc *sc, struct corv_tsb *out)
{
	struct corv_scb *scb = &sc->sc_pool->scb[CORV_LDN_HBA];
	struct corv_tsb *tsb = &sc->sc_pool->tsb[CORV_LDN_HBA];
	uint32_t tsb_paddr;
	int err;

	memset(scb, 0, sizeof(*scb));
	memset(tsb, 0, sizeof(*tsb));

	tsb_paddr = (uint32_t)(sc->sc_pool_paddr +
	    offsetof(struct corv_dma_pool, tsb[CORV_LDN_HBA]));

	scb->scb_cmd = htole16(CORV_CMD_GET_COMPLETE);
	scb->scb_enable = htole16(CORV_ENA_READ_CTRL);
	scb->scb_buf_addr = htole32(tsb_paddr);
	scb->scb_buf_len = htole32((uint32_t)sizeof(struct corv_tsb));
	scb->scb_tsb_addr = htole32(tsb_paddr);

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0, sizeof(*sc->sc_pool),
	    BUS_DMASYNC_PREWRITE | BUS_DMASYNC_PREREAD);

	err = corv_issue_cmd(sc,
	    (uint32_t)(sc->sc_pool_paddr +
	    offsetof(struct corv_dma_pool, scb[CORV_LDN_HBA])),
	    CORV_ATTN_SCB | CORV_LDN_HBA);
	if (err != 0)
		return EBUSY;

	err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_SCB_OK);
	if (err != 0)
		return err;

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0, sizeof(*sc->sc_pool),
	    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);

	if (out != NULL)
		*out = *tsb;
	return 0;
}

/*
 * Issue IM_ASSIGN_IMM_CMD (0x040E) to bind or remove (target, lun) -> ldn,
 * and synchronously wait for HBA completion. Caller must hold sc_hba_busy.
 *
 * Returns:
 *   0         - Confirmed CORV_ISR_IMM_OK completion
 *   EBUSY     - Pre-submission failure (CIR remained full; never submitted)
 *   EIO       - Adapter explicitly rejected command (completion consumed)
 *   ECANCELED - Concurrent HBA reset superseded this transaction
 *   ETIMEDOUT - Submitted command timed out without completion (indeterminate
 *               mapping state; caller must reset HBA before any further ASSIGN)
 *
 * Bit layout (IBM SCB spec / Corvette Rev 0x77):
 *   bits 15:0  = 0x040E (IM_ASSIGN_IMM_CMD)
 *   bits 19:16 = ldn (0..14)
 *   bits 22:20 = pun[2:0]
 *   bit  23    = operation (0 = SET_LDN, 1 = REMOVE_ALL on Corvette / REMOVE on Spock)
 *   bits 26:24 = lun[2:0]
 *   bit  27    = pun[3] (Corvette Separate/16-ID wide target bit 3)
 *   bit  28    = bus (Corvette: 0 = Bus 0 Internal, 1 = Bus 1 External)
 */
static int
corv_assign_ldn(struct corv_softc *sc, int ldn, int bus, int target, int lun,
    int op)
{
	uint32_t imm;
	int err = EBUSY, retr;

	KASSERT(bus >= 0 && bus < CORV_MAX_BUS);

	imm = CORV_IMM_ASSIGN;
	imm |= ((uint32_t)(ldn & 0x0f) << 16);
	imm |= ((uint32_t)(target & 0x07) << 20);
	imm |= ((uint32_t)(op & 0x01) << 23);
	imm |= ((uint32_t)(lun & 0x07) << 24);
	if (sc->sc_is_corvette) {
		if (sc->sc_separate_bus)
			imm |= ((uint32_t)(target & 0x08) << 24);
		imm |= ((uint32_t)(bus & 0x01) << 28);
	}

	for (retr = 0; retr < 3; retr++) {
		err = corv_issue_cmd(sc, imm,
		    CORV_ATTN_IMM_CMD | CORV_LDN_HBA);
		if (err != 0) {
			/* Command never submitted; safe to retry */
			err = EBUSY;
			continue;
		}
		/*
		 * Command has been submitted to LDN 0xF. Return exact polling
		 * outcome without retrying so a timed-out ASSIGN can never
		 * stack duplicate commands or let a stale 0xAF validate a
		 * later mapping.
		 */
		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_IMM_OK);
		if (err == EIO && sc->sc_debug && !sc->sc_offline &&
		    !sc->sc_resetting) {
			struct corv_tsb hba_tsb;
			int tsb_err = corv_read_hba_tsb_locked(sc, &hba_tsb);
			if (tsb_err == 0) {
				aprint_verbose_dev(sc->sc_dev,
				    "ASSIGN(ldn=%d bus=%d target=%d lun=%d "
				    "op=%d) rejected: end=0x%04x "
				    "dev_err=0x%02x cmd_err=0x%02x "
				    "trace=0x%04x\n",
				    ldn, bus, target, lun, op,
				    le16toh(hba_tsb.tsb_end_status),
				    hba_tsb.tsb_dev_error,
				    hba_tsb.tsb_cmd_error,
				    le16toh(hba_tsb.tsb_reserved2));
			} else if (tsb_err == ETIMEDOUT ||
			    tsb_err == ECANCELED) {
				return tsb_err;
			}
		}
		return err;
	}
	return err;
}

/*
 * Allocate (or reuse) an LDN for (bus, target, lun).
 * Serializes HBA ASSIGN transactions via sc_hba_busy, reserves the chosen
 * LDN across corv_poll_hba(), and validates sc_reset_gen across lock drops
 * so a concurrent hardware reset discards any stale allocation cleanly.
 * A post-submission ASSIGN/REMOVE timeout triggers a full HBA reset so a
 * delayed 0xAF can never validate a subsequent mapping.
 * Returns the allocated LDN with ldn_reserved = true on success, or -1.
 */
static int
corv_alloc_ldn(struct corv_softc *sc, int bus, int target, int lun)
{
	int i, lru_idx = -1, err;
	uint64_t lru_min = UINT64_MAX;
	uint32_t gen;

	if (sc->sc_offline || sc->sc_resetting)
		return -1;

	/* 1. Fast path: already mapped and idle */
	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (sc->sc_ldn[i].ldn_mapped &&
		    sc->sc_ldn[i].ldn_bus == bus &&
		    sc->sc_ldn[i].ldn_target == target &&
		    sc->sc_ldn[i].ldn_lun == lun) {
			if (sc->sc_ldn[i].ldn_busy ||
			    sc->sc_ldn[i].ldn_reserved ||
			    sc->sc_ldn[i].ldn_draining ||
			    sc->sc_ldn[i].ldn_abort_ack_pending)
				return -1;
			sc->sc_ldn[i].ldn_reserved = true;
			sc->sc_ldn[i].ldn_last_used = ++sc->sc_lru_clock;
			sc->sc_stats.lru_hits++;
			return i;
		}
	}

	/* Serialize HBA ASSIGN commands (non-reentrant) */
	if (sc->sc_hba_busy)
		return -1;

	/* 2. Find unmapped or LRU idle LDN */
	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (sc->sc_ldn[i].ldn_busy ||
		    sc->sc_ldn[i].ldn_reserved ||
		    sc->sc_ldn[i].ldn_draining ||
		    sc->sc_ldn[i].ldn_abort_ack_pending)
			continue;
		if (!sc->sc_ldn[i].ldn_mapped) {
			lru_idx = i;
			break;
		}
		if (sc->sc_ldn[i].ldn_last_used < lru_min) {
			lru_min = sc->sc_ldn[i].ldn_last_used;
			lru_idx = i;
		}
	}

	if (lru_idx < 0)
		return -1;

	/* Reserve HBA and candidate LDN BEFORE corv_poll_hba() can drop lock */
	bool was_mapped = sc->sc_ldn[lru_idx].ldn_mapped;
	gen = sc->sc_reset_gen;
	sc->sc_hba_busy = true;
	sc->sc_ldn[lru_idx].ldn_reserved = true;

	/*
	 * Evict prior mapping before reassigning:
	 *  - On Corvette (0x8EFC), Bit 23 is global REMOVE ALL (0..14) and
	 *    fails with 0xCF if any LDN is active; directly overwrite the idle
	 *    LRU LDN with CORV_ASSIGN_SET instead.
	 *  - On Spock (0x8EFF/0x8EFE), issue single-LDN CORV_ASSIGN_REMOVE
	 *    before CORV_ASSIGN_SET.
	 */
	if (sc->sc_ldn[lru_idx].ldn_mapped && !sc->sc_is_corvette) {
		err = corv_assign_ldn(sc, lru_idx, 0, 0, 0, CORV_ASSIGN_REMOVE);
		if (err != 0) {
			if (err == ETIMEDOUT && sc->sc_reset_gen == gen &&
			    !sc->sc_offline) {
				aprint_error_dev(sc->sc_dev,
				    "REMOVE_LDN %d timed out after submission; "
				    "resetting HBA to resynchronize mappings\n",
				    lru_idx);
				corv_hba_reset_locked(sc, CORV_LDN_HBA);
			} else if (sc->sc_reset_gen == gen) {
				sc->sc_ldn[lru_idx].ldn_reserved = false;
				sc->sc_hba_busy = false;
			}
			return -1;
		}
		if (sc->sc_reset_gen != gen || sc->sc_offline)
			return -1;
		sc->sc_ldn[lru_idx].ldn_mapped = false;
	}

	err = corv_assign_ldn(sc, lru_idx, bus, target, lun, CORV_ASSIGN_SET);
	if (err != 0) {
		if (err == ETIMEDOUT && sc->sc_reset_gen == gen &&
		    !sc->sc_offline) {
			aprint_error_dev(sc->sc_dev,
			    "SET_LDN %d (target %d lun %d) timed out after "
			    "submission; resetting HBA to resynchronize "
			    "mappings\n", lru_idx, target, lun);
			corv_hba_reset_locked(sc, CORV_LDN_HBA);
		} else if (sc->sc_reset_gen == gen) {
			sc->sc_ldn[lru_idx].ldn_reserved = false;
			sc->sc_hba_busy = false;
		}
		return -1;
	}

	if (sc->sc_reset_gen != gen || sc->sc_offline)
		return -1;

	if (was_mapped)
		CORV_STAT_INC(sc, ldn_evictions);
	sc->sc_stats.lru_misses++;
	sc->sc_ldn[lru_idx].ldn_bus = bus;
	sc->sc_ldn[lru_idx].ldn_target = target;
	sc->sc_ldn[lru_idx].ldn_lun = lun;
	sc->sc_ldn[lru_idx].ldn_mapped = true;
	sc->sc_ldn[lru_idx].ldn_hw_sampled = false;
	sc->sc_ldn[lru_idx].ldn_hw_word = 0;
	sc->sc_last_audit_valid = false;
	sc->sc_ldn[lru_idx].ldn_last_used = ++sc->sc_lru_clock;
	sc->sc_hba_busy = false;
	return lru_idx;
}

/*
 * Issue FEATURE CONTROL (0x040C) on LDN 0xF (global) or a target LDN.
 * On Corvette Rev 0x77, issuing on LDN 0xF updates timeout/ext_rate and clears
 * cached firmware sync-negotiated state across all LDNs 0..14.
 * Returns EBUSY on pre-submission failure and ETIMEDOUT strictly when a
 * submitted command timed out waiting for HBA completion.
 * Caller must hold sc_lock and (when ldn == CORV_LDN_HBA) sc_hba_busy.
 */
static int
corv_feature_control_locked(struct corv_softc *sc, int ldn, uint16_t timeout_s,
    uint8_t ext_rate)
{
	uint32_t imm;
	int err;

	imm = CORV_IMM_FEATURE_CTRL |
	    (((uint32_t)(timeout_s & CORV_FEAT_TIMEOUT_MASK)) << 16) |
	    (((uint32_t)(ext_rate & 0x07)) << (16 + CORV_FEAT_RATE_SHIFT));

	err = corv_issue_cmd(sc, imm,
	    CORV_ATTN_IMM_CMD | (uint8_t)(ldn & CORV_ISR_LDN_MASK));
	if (err != 0)
		return EBUSY;

	if (ldn == CORV_LDN_HBA) {
		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_IMM_OK);
		if (err == EIO && sc->sc_debug && !sc->sc_offline &&
		    !sc->sc_resetting) {
			struct corv_tsb hba_tsb;
			int tsb_err = corv_read_hba_tsb_locked(sc, &hba_tsb);
			if (tsb_err == 0) {
				aprint_verbose_dev(sc->sc_dev,
				    "FEATURE_CTRL(timeout=%u rate=%u) "
				    "rejected: end=0x%04x dev_err=0x%02x "
				    "cmd_err=0x%02x trace=0x%04x\n",
				    timeout_s, ext_rate,
				    le16toh(hba_tsb.tsb_end_status),
				    hba_tsb.tsb_dev_error,
				    hba_tsb.tsb_cmd_error,
				    le16toh(hba_tsb.tsb_reserved2));
			} else if (tsb_err == ETIMEDOUT ||
			    tsb_err == ECANCELED) {
				return tsb_err;
			}
		}
		return err;
	}
	return 0;
}

/*
 * Update global sc_nosync and, on Corvette, issue FEATURE CONTROL (0x040C) on
 * LDN 0xF to clear cached sync-negotiated flags on all LDNs so already-sync
 * targets renegotiate cleanly on subsequent commands.
 * Preserves existing sc_nosync if LDN 0xF is busy or rejects the command, and
 * resets the HBA if a submitted FEATURE CONTROL times out.
 * Caller must hold sc_lock.
 */
static int
corv_set_nosync_locked(struct corv_softc *sc, bool nosync)
{
	uint32_t gen;
	int err;

	if (sc->sc_offline || sc->sc_resetting)
		return EIO;
	if (!sc->sc_is_corvette) {
		sc->sc_nosync = nosync;
		return 0;
	}
	if (sc->sc_hba_busy)
		return EBUSY;

	gen = sc->sc_reset_gen;
	sc->sc_hba_busy = true;
	err = corv_feature_control_locked(sc, CORV_LDN_HBA,
	    sc->sc_fw_timeout, sc->sc_ext_rate);
	if (err == ETIMEDOUT && sc->sc_reset_gen == gen && !sc->sc_offline &&
	    !sc->sc_resetting) {
		aprint_error_dev(sc->sc_dev,
		    "FEATURE CONTROL sync renegotiation timed out after "
		    "submission; resetting HBA\n");
		corv_hba_reset_locked(sc, CORV_LDN_HBA);
	} else if (sc->sc_reset_gen == gen && !sc->sc_offline) {
		sc->sc_hba_busy = false;
	}

	if (err == 0 && (sc->sc_reset_gen != gen || sc->sc_offline))
		err = ECANCELED;
	if (err == 0) {
		sc->sc_nosync = nosync;
		sc->sc_sync_clear_pending = false;
	} else {
		aprint_error_dev(sc->sc_dev,
		    "FEATURE CONTROL sync renegotiation failed (%d)\n", err);
	}
	return err;
}

/*
 * Update MCA bus-master DMA pacing percentage (25..100%) via Immediate
 * Command CORV_IMM_DMA_PACING (0x040D) on LDN 0xF.
 * Caller must hold sc_lock.
 */
static int
corv_set_pacing_locked(struct corv_softc *sc, int pct)
{
	uint32_t imm, gen;
	int err;

	if (pct < 25 || pct > 100)
		return EINVAL;
	if (sc->sc_offline || sc->sc_resetting)
		return EIO;
	if (sc->sc_hba_busy)
		return EBUSY;

	gen = sc->sc_reset_gen;
	sc->sc_hba_busy = true;
	imm = CORV_IMM_DMA_PACING | (((uint32_t)(pct & 0xff)) << 16);
	if (corv_issue_cmd(sc, imm, CORV_ATTN_IMM_CMD | CORV_LDN_HBA) != 0) {
		err = EBUSY;
	} else {
		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_IMM_OK);
		if (err == EIO && sc->sc_debug && !sc->sc_offline &&
		    !sc->sc_resetting) {
			struct corv_tsb hba_tsb;
			int tsb_err = corv_read_hba_tsb_locked(sc, &hba_tsb);
			if (tsb_err == 0) {
				aprint_verbose_dev(sc->sc_dev,
				    "DMA_PACING(pct=%d) rejected: "
				    "end=0x%04x dev_err=0x%02x "
				    "cmd_err=0x%02x trace=0x%04x\n",
				    pct,
				    le16toh(hba_tsb.tsb_end_status),
				    hba_tsb.tsb_dev_error,
				    hba_tsb.tsb_cmd_error,
				    le16toh(hba_tsb.tsb_reserved2));
			} else if (tsb_err == ETIMEDOUT ||
			    tsb_err == ECANCELED) {
				err = tsb_err;
			}
		}
	}

	if (err == ETIMEDOUT && sc->sc_reset_gen == gen && !sc->sc_offline &&
	    !sc->sc_resetting) {
		aprint_error_dev(sc->sc_dev,
		    "DMA_PACING(%d) timed out after submission; resetting "
		    "HBA\n", pct);
		corv_hba_reset_locked(sc, CORV_LDN_HBA);
	} else if (sc->sc_reset_gen == gen && !sc->sc_offline) {
		sc->sc_hba_busy = false;
	}

	if (err == 0 && (sc->sc_reset_gen != gen || sc->sc_offline))
		err = ECANCELED;
	if (err == 0)
		sc->sc_pacing = (uint8_t)pct;
	return err;
}

/*
 * Update adapter firmware command watchdog timeout (0..8191s) via Immediate
 * Command CORV_IMM_FEATURE_CTRL (0x040C) on LDN 0xF.
 * Caller must hold sc_lock.
 */
static int
corv_set_fw_timeout_locked(struct corv_softc *sc, int timeout_s)
{
	uint32_t gen;
	int err;

	if (timeout_s < 0 || timeout_s > CORV_FEAT_TIMEOUT_MASK)
		return EINVAL;
	if (sc->sc_offline || sc->sc_resetting)
		return EIO;
	if (sc->sc_hba_busy)
		return EBUSY;

	gen = sc->sc_reset_gen;
	sc->sc_hba_busy = true;
	err = corv_feature_control_locked(sc, CORV_LDN_HBA,
	    (uint16_t)timeout_s, sc->sc_ext_rate);
	if (err == ETIMEDOUT && sc->sc_reset_gen == gen && !sc->sc_offline &&
	    !sc->sc_resetting) {
		aprint_error_dev(sc->sc_dev,
		    "FEATURE_CTRL(timeout=%d) timed out after submission; "
		    "resetting HBA\n", timeout_s);
		corv_hba_reset_locked(sc, CORV_LDN_HBA);
	} else if (sc->sc_reset_gen == gen && !sc->sc_offline) {
		sc->sc_hba_busy = false;
	}

	if (err == 0 && (sc->sc_reset_gen != gen || sc->sc_offline))
		err = ECANCELED;
	if (err == 0) {
		sc->sc_fw_timeout = (uint16_t)timeout_s;
		sc->sc_sync_clear_pending = false;
	}
	return err;
}

/*
 * Query live firmware LDN assignment table via Standard SCB 0x2A
 * (GET LDN ASSIGNMENT MAP, 0x1C2A, exact 32 bytes) on LDN 0xF and audit
 * parity against driver sc_ldn[0..14] state.
 * Caller must hold sc_lock.
 */
static int
corv_audit_ldn_map_locked(struct corv_softc *sc, int *mismatches_out)
{
	struct corv_scb *scb = &sc->sc_pool->scb[CORV_LDN_HBA];
	uint32_t gen;
	int err, i, mismatches = 0;

	if (!sc->sc_is_corvette)
		return EOPNOTSUPP;
	if (sc->sc_offline || sc->sc_resetting)
		return EIO;
	if (sc->sc_hba_busy)
		return EBUSY;

	gen = sc->sc_reset_gen;
	sc->sc_hba_busy = true;

	memset(scb, 0, sizeof(*scb));
	memset(sc->sc_pool->ldn_map, 0, sizeof(sc->sc_pool->ldn_map));

	scb->scb_cmd = htole16(CORV_CMD_GET_LDN_MAP);
	scb->scb_enable = htole16(CORV_ENA_READ_CTRL);
	scb->scb_buf_addr = htole32((uint32_t)(sc->sc_pool_paddr +
	    offsetof(struct corv_dma_pool, ldn_map)));
	scb->scb_buf_len = htole32((uint32_t)sizeof(sc->sc_pool->ldn_map));
	scb->scb_tsb_addr = htole32((uint32_t)(sc->sc_pool_paddr +
	    offsetof(struct corv_dma_pool, tsb[CORV_LDN_HBA])));

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0, sizeof(*sc->sc_pool),
	    BUS_DMASYNC_PREWRITE | BUS_DMASYNC_PREREAD);

	if (corv_issue_cmd(sc,
	    (uint32_t)(sc->sc_pool_paddr +
	    offsetof(struct corv_dma_pool, scb[CORV_LDN_HBA])),
	    CORV_ATTN_SCB | CORV_LDN_HBA) != 0) {
		err = EBUSY;
	} else {
		err = corv_poll_hba(sc, CORV_CMD_TIMEOUT_US, CORV_ISR_SCB_OK);
	}

	if (err == ETIMEDOUT && sc->sc_reset_gen == gen && !sc->sc_offline &&
	    !sc->sc_resetting) {
		aprint_error_dev(sc->sc_dev,
		    "GET_LDN_MAP timed out after submission; resetting HBA\n");
		corv_hba_reset_locked(sc, CORV_LDN_HBA);
		return ETIMEDOUT;
	}
	if (sc->sc_reset_gen == gen && !sc->sc_offline)
		sc->sc_hba_busy = false;
	if (err == 0 && (sc->sc_reset_gen != gen || sc->sc_offline))
		err = ECANCELED;
	if (err != 0)
		return err;

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0,
	    sizeof(*sc->sc_pool),
	    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);

	for (i = 0; i < CORV_LDN_MAX; i++) {
		uint16_t ent = le16toh(sc->sc_pool->ldn_map[i]);
		sc->sc_ldn[i].ldn_hw_word = ent;
		sc->sc_ldn[i].ldn_hw_sampled = true;
		if (!sc->sc_ldn[i].ldn_mapped) {
			if (ent != 0) {
				mismatches++;
				aprint_error_dev(sc->sc_dev,
				    "LDN audit mismatch ldn %d: driver "
				    "unmapped, hw=0x%04x\n", i, ent);
			}
		} else {
			int hw_bus = (ent & CORV_LDNMAP_BUS1) ? 1 : 0;
			int hw_pun = ent & CORV_LDNMAP_PUN_MASK;
			int hw_lun = (ent & CORV_LDNMAP_LUN_MASK) >>
			    CORV_LDNMAP_LUN_SHIFT;
			if ((ent & CORV_LDNMAP_ASSIGNED) == 0 ||
			    (ent & CORV_LDNMAP_TARGET) != 0 ||
			    hw_bus != sc->sc_ldn[i].ldn_bus ||
			    hw_pun != sc->sc_ldn[i].ldn_target ||
			    hw_lun != sc->sc_ldn[i].ldn_lun) {
				mismatches++;
				aprint_error_dev(sc->sc_dev,
				    "LDN audit mismatch ldn %d: driver "
				    "(bus=%d target=%d lun=%d), hw=0x%04x "
				    "(bus=%d target=%d lun=%d)\n",
				    i, sc->sc_ldn[i].ldn_bus,
				    sc->sc_ldn[i].ldn_target,
				    sc->sc_ldn[i].ldn_lun, ent,
				    hw_bus, hw_pun, hw_lun);
			}
		}
	}

	sc->sc_last_audit_mismatches = mismatches;
	sc->sc_last_audit_valid = true;

	if (mismatches_out != NULL)
		*mismatches_out = mismatches;
	return 0;
}

/*
 * Populate a passive 440-byte userland telemetry snapshot under sc_lock.
 * Does not issue any HBA I/O, so 1 Hz userland polling cannot perturb active
 * transfers or contend with recovery.
 */
static void
corv_fill_telemetry_locked(const struct corv_softc *sc,
    struct corv_telemetry *ct)
{
	int i, j;

	_Static_assert(sizeof(struct corv_ldn_telemetry) == 8,
	    "corv_ldn_telemetry must be 8 bytes");
	_Static_assert(sizeof(struct corv_telemetry) == 440,
	    "corv_telemetry must be 440 bytes");

	memset(ct, 0, sizeof(*ct));

	for (i = 0; i < CORV_MAX_BUS; i++) {
		ct->ct_bus_cmds[i] = sc->sc_stats.bus_cmds[i];
		ct->ct_bus_read_bytes[i] = sc->sc_stats.bus_read_bytes[i];
		ct->ct_bus_write_bytes[i] = sc->sc_stats.bus_write_bytes[i];
	}
	for (i = 0; i < (int)CORV_SG_BUCKETS; i++)
		ct->ct_sg_hist[i] = sc->sc_stats.sg_hist[i];

	ct->ct_short_writes = sc->sc_stats.short_writes;
	ct->ct_lru_hits = sc->sc_stats.lru_hits;
	ct->ct_lru_misses = sc->sc_stats.lru_misses;
	ct->ct_dma_retries = sc->sc_stats.dma_retries;
	ct->ct_dma_errors = sc->sc_stats.dma_errors;
	ct->ct_scsi_parity = sc->sc_stats.scsi_parity;
	ct->ct_fw_timeouts = sc->sc_stats.fw_timeouts;
	ct->ct_aborts = sc->sc_stats.aborts;
	ct->ct_dev_resets = sc->sc_stats.dev_resets;
	ct->ct_soft_resets = sc->sc_stats.soft_resets;
	ct->ct_hw_resets = sc->sc_stats.hw_resets;
	ct->ct_ldn_evictions = sc->sc_stats.ldn_evictions;

	ct->ct_version = CORV_TELEMETRY_VERSION;
	ct->ct_flags = 0;
	if (sc->sc_is_corvette)
		ct->ct_flags |= CORV_TFLAG_IS_CORVETTE;
	if (sc->sc_is_32bit_slot)
		ct->ct_flags |= CORV_TFLAG_IS_32BIT_DMA;
	if (sc->sc_separate_bus)
		ct->ct_flags |= CORV_TFLAG_SEPARATE_BUS;
	if (sc->sc_offline)
		ct->ct_flags |= CORV_TFLAG_OFFLINE;
	if (sc->sc_resetting)
		ct->ct_flags |= CORV_TFLAG_RESETTING;
	if (sc->sc_nosync)
		ct->ct_flags |= CORV_TFLAG_NOSYNC;
	if (sc->sc_nodiscon)
		ct->ct_flags |= CORV_TFLAG_NODISCON;
	if (sc->sc_debug)
		ct->ct_flags |= CORV_TFLAG_DEBUG;
	if (sc->sc_erratum_barrier)
		ct->ct_flags |= CORV_TFLAG_ERRATUM_BARRIER;
	if (sc->sc_last_audit_valid)
		ct->ct_flags |= CORV_TFLAG_AUDIT_VALID;
	if (sc->sc_last_tsb_valid)
		ct->ct_flags |= CORV_TFLAG_LAST_TSB_VALID;
	if (sc->sc_last_tsb_fault)
		ct->ct_flags |= CORV_TFLAG_LAST_TSB_FAULT;

	ct->ct_iobase = sc->sc_iobase;
	ct->ct_reset_gen = sc->sc_reset_gen;
	ct->ct_active_count = (sc->sc_active_count > 0) ?
	    (uint32_t)sc->sc_active_count : 0;
	ct->ct_audit_mismatches = (sc->sc_last_audit_mismatches > 0) ?
	    (uint32_t)sc->sc_last_audit_mismatches : 0;

	ct->ct_mca_id = sc->sc_mca_id;
	ct->ct_fw_rev = sc->sc_fw_rev;
	ct->ct_fw_timeout = sc->sc_fw_timeout;
	ct->ct_slot = (uint8_t)(sc->sc_slot + 1);
	ct->ct_irq = (uint8_t)sc->sc_irq;
	ct->ct_pacing = sc->sc_pacing;
	ct->ct_pos4b = sc->sc_pos4b;
	ct->ct_nbus = (uint8_t)sc->sc_nbus;
	ct->ct_ntargets = (uint8_t)sc->sc_ntargets;
	ct->ct_adapter_id[0] = (uint8_t)sc->sc_adapter_id[0];
	ct->ct_adapter_id[1] = (uint8_t)sc->sc_adapter_id[1];
	ct->ct_last_tsb_ldn = sc->sc_last_tsb_ldn;
	ct->ct_last_tsb_event = sc->sc_last_tsb_event;
	ct->ct_last_tsb = sc->sc_last_tsb;
	memcpy(ct->ct_vpd, sc->sc_vpd, sizeof(ct->ct_vpd));
	ct->ct_vpd[sizeof(ct->ct_vpd) - 1] = '\0';

	for (i = 0; i < CORV_LDN_MAX; i++) {
		const struct corv_ldn *l = &sc->sc_ldn[i];
		struct corv_ldn_telemetry *lt = &ct->ct_ldn[i];
		uint8_t f = 0;

		lt->clt_hw_word = l->ldn_hw_word;
		if (l->ldn_hw_sampled)
			f |= CORV_LDNT_HW_SAMPLED;
		if (l->ldn_mapped) {
			uint8_t rank = 1;
			f |= CORV_LDNT_MAPPED;
			lt->clt_bus = (uint8_t)l->ldn_bus;
			lt->clt_target = (uint8_t)l->ldn_target;
			lt->clt_lun = (uint8_t)l->ldn_lun;
			if (sc->sc_nosync ||
			    (l->ldn_bus >= 0 && l->ldn_bus < CORV_MAX_BUS &&
			     l->ldn_target >= 0 && l->ldn_target < 16 &&
			     (sc->sc_target_nosync[l->ldn_bus] &
			      (1U << l->ldn_target)) != 0))
				f |= CORV_LDNT_NOSYNC;
			for (j = 0; j < CORV_LDN_MAX; j++) {
				if (j != i && sc->sc_ldn[j].ldn_mapped &&
				    sc->sc_ldn[j].ldn_last_used >
				    l->ldn_last_used)
					rank++;
			}
			lt->clt_lru_rank = rank;
		}
		if (l->ldn_busy)
			f |= CORV_LDNT_BUSY;
		if (l->ldn_abort_ack_pending ||
		    (l->ldn_ccb != NULL &&
		     (l->ldn_ccb->ccb_flags & CORV_CCB_ABORTING) != 0))
			f |= CORV_LDNT_ABORTING;
		lt->clt_flags = f;
	}
}

#ifdef _KERNEL
static int
corv_sysctl_telemetry(SYSCTLFN_ARGS)
{
	struct sysctlnode node;
	struct corv_softc *sc;
	struct corv_telemetry ct;

	node = *rnode;
	sc = node.sysctl_data;

	mutex_enter(&sc->sc_lock);
	corv_fill_telemetry_locked(sc, &ct);
	mutex_exit(&sc->sc_lock);

	node.sysctl_data = &ct;
	node.sysctl_size = sizeof(ct);
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

static int
corv_sysctl_nosync(SYSCTLFN_ARGS)
{
	struct sysctlnode node;
	struct corv_softc *sc;
	bool val;
	int error;

	node = *rnode;
	sc = node.sysctl_data;

	mutex_enter(&sc->sc_lock);
	val = sc->sc_nosync;
	mutex_exit(&sc->sc_lock);

	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;

	mutex_enter(&sc->sc_lock);
	error = corv_set_nosync_locked(sc, val);
	mutex_exit(&sc->sc_lock);
	return error;
}

static int
corv_sysctl_pacing(SYSCTLFN_ARGS)
{
	struct sysctlnode node;
	struct corv_softc *sc;
	int val, error;

	node = *rnode;
	sc = node.sysctl_data;

	mutex_enter(&sc->sc_lock);
	val = sc->sc_pacing;
	mutex_exit(&sc->sc_lock);

	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;

	mutex_enter(&sc->sc_lock);
	error = corv_set_pacing_locked(sc, val);
	mutex_exit(&sc->sc_lock);
	return error;
}

static int
corv_sysctl_fw_timeout(SYSCTLFN_ARGS)
{
	struct sysctlnode node;
	struct corv_softc *sc;
	int val, error;

	node = *rnode;
	sc = node.sysctl_data;

	mutex_enter(&sc->sc_lock);
	val = sc->sc_fw_timeout;
	mutex_exit(&sc->sc_lock);

	node.sysctl_data = &val;
	error = sysctl_lookup(SYSCTLFN_CALL(&node));
	if (error || newp == NULL)
		return error;

	mutex_enter(&sc->sc_lock);
	error = corv_set_fw_timeout_locked(sc, val);
	mutex_exit(&sc->sc_lock);
	return error;
}

static int
corv_sysctl_ldn_audit(SYSCTLFN_ARGS)
{
	struct sysctlnode node;
	struct corv_softc *sc;
	int mismatches = 0, error;

	node = *rnode;
	sc = node.sysctl_data;

	mutex_enter(&sc->sc_lock);
	error = corv_audit_ldn_map_locked(sc, &mismatches);
	mutex_exit(&sc->sc_lock);
	if (error != 0)
		return error;

	node.sysctl_data = &mismatches;
	return sysctl_lookup(SYSCTLFN_CALL(&node));
}

static void
corv_sysctl_setup(struct corv_softc *sc)
{
	const struct sysctlnode *node = NULL;
	int root_num;

	if (sysctl_createv(&sc->sc_clog, 0, NULL, &node,
	    CTLFLAG_PERMANENT, CTLTYPE_NODE, device_xname(sc->sc_dev),
	    SYSCTL_DESCR("IBM Corvette MCA SCSI adapter controls"),
	    NULL, 0, NULL, 0, CTL_HW, CTL_CREATE, CTL_EOL) != 0)
		return;

	root_num = node->sysctl_num;
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READWRITE, CTLTYPE_BOOL, "debug",
	    SYSCTL_DESCR("Enable verbose POS/TSB diagnostic logging"),
	    NULL, 0, &sc->sc_debug, 0, CTL_HW, root_num, CTL_CREATE, CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READWRITE, CTLTYPE_BOOL, "nosync",
	    SYSCTL_DESCR("Force asynchronous SCSI transfers (CORV_CMD_NO_SYNC)"),
	    corv_sysctl_nosync, 0, (void *)sc, 0, CTL_HW, root_num, CTL_CREATE,
	    CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READWRITE, CTLTYPE_BOOL, "nodisconnect",
	    SYSCTL_DESCR("Disable SCSI disconnect (CORV_CMD_NO_DISCONNECT)"),
	    NULL, 0, &sc->sc_nodiscon, 0, CTL_HW, root_num, CTL_CREATE,
	    CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READWRITE, CTLTYPE_INT, "pacing",
	    SYSCTL_DESCR("MCA bus-master DMA pacing percentage (25-100)"),
	    corv_sysctl_pacing, 0, (void *)sc, 0, CTL_HW, root_num, CTL_CREATE,
	    CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READWRITE, CTLTYPE_INT, "fw_timeout",
	    SYSCTL_DESCR("Adapter firmware command watchdog timeout in seconds (0-8191)"),
	    corv_sysctl_fw_timeout, 0, (void *)sc, 0, CTL_HW, root_num,
	    CTL_CREATE, CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READONLY, CTLTYPE_INT, "ldn_audit",
	    SYSCTL_DESCR("Live hardware LDN map parity audit mismatch count (0 = parity)"),
	    corv_sysctl_ldn_audit, 0, (void *)sc, 0, CTL_HW, root_num,
	    CTL_CREATE, CTL_EOL);
	(void)sysctl_createv(&sc->sc_clog, 0, NULL, NULL,
	    CTLFLAG_READONLY, CTLTYPE_STRUCT, "telemetry",
	    SYSCTL_DESCR("Adapter telemetry snapshot (struct corv_telemetry)"),
	    corv_sysctl_telemetry, 0, (void *)sc,
	    sizeof(struct corv_telemetry),
	    CTL_HW, root_num, CTL_CREATE, CTL_EOL);
}
#endif

static bool
corv_shutdown(device_t self, int how)
{
	struct corv_softc *sc = device_private(self);
	int wait_ms, i;

	(void)how;
	mutex_enter(&sc->sc_lock);
	if (sc->sc_offline) {
		mutex_exit(&sc->sc_lock);
		return true;
	}

	/* Wait briefly for in-flight transfers to drain before halting DMA */
	for (wait_ms = 0; wait_ms < 500 && sc->sc_active_count > 0 &&
	    !sc->sc_offline; wait_ms++) {
		(void)corv_intr_locked(sc, NULL);
		delay(1000);
	}

	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (sc->sc_ccbs[i].ccb_armed) {
			(void)callout_stop(&sc->sc_ccbs[i].ccb_timeout);
			sc->sc_ccbs[i].ccb_armed = false;
		}
	}

	/*
	 * Disable bus-master DMA and adapter interrupts across reboot/halt;
	 * if in-flight commands failed to drain within 500 ms, pulse BCR
	 * hardware reset first so the 80C186/Cutlass halts SCSI bus activity.
	 */
	if (sc->sc_active_count > 0 || sc->sc_hba_busy) {
		corv_write_1(sc, CORV_REG_BCR, CORV_BCR_HW_RESET);
		delay(50);
	}
	corv_write_1(sc, CORV_REG_BCR, 0);
	sc->sc_offline = true;
	mutex_exit(&sc->sc_lock);
	return true;
}

static void
corv_mca_attach(device_t parent, device_t self, void *aux)
{
	struct mca_attach_args *ma = aux;
	struct corv_softc *sc = device_private(self);
	int flags = device_cfdata(self)->cf_flags;
	bus_addr_t iobase;
	int io_idx, rseg = 0, i, nccbs = 0, err;
	bool io_mapped = false, pool_alloc = false, pool_mapped = false;
	bool pool_map_created = false, pool_map_loaded = false;

	sc->sc_dev = self;
	sc->sc_iot = ma->ma_iot;
	sc->sc_dmat = ma->ma_dmat;
	sc->sc_data_dmat = ma->ma_dmat;
	sc->sc_mc = ma->ma_mc;
	sc->sc_slot = ma->ma_slot;
	sc->sc_mca_id = ma->ma_id;
	sc->sc_is_corvette = (ma->ma_id == MCA_PRODUCT_IBM_SCSI2_FW);
	sc->sc_nosync = (flags & CORV_FLAG_NOSYNC) != 0;
	sc->sc_nodiscon = (flags & CORV_FLAG_NODISCON) != 0;
	sc->sc_fw_timeout = CORV_FEAT_DEFAULT_TIMEOUT;
	sc->sc_ext_rate = 3;	/* 200ns (5 MB/s) unless POS7 FAST_EXT is set */
	sc->sc_pacing = 100;
	sc->sc_pos4b = 0xff;
#ifdef SCSIDEBUG
	sc->sc_debug = true;
#else
	sc->sc_debug = (flags & CORV_FLAG_DEBUG) != 0;
#endif
	mutex_init(&sc->sc_lock, MUTEX_DEFAULT, IPL_BIO);

	io_idx = (ma->ma_pos[2] & CORV_POS2_IO_MASK) >> CORV_POS2_IO_SHIFT;
	iobase = CORV_IO_BASE_MIN + (io_idx * CORV_IO_STRIDE);
	sc->sc_iobase = (uint32_t)iobase;

	sc->sc_irq = 14;
	if (sc->sc_is_corvette && (ma->ma_pos[6] == 0) &&
	    (ma->ma_pos[4] & CORV_POS4_IRQ11))
		sc->sc_irq = 11;

	/*
	 * When extended POS subaddressing leaves POS6 != 0 (e.g. @8EFC.ADF
	 * 0x7C), POS3/POS4 reflect banked subaddress registers rather than
	 * POS3A/POS4A. Keep fallback host IDs within 0..7 to match the
	 * 8-target fallback channel until GET_POS_INFO confirms Separate Mode.
	 */
	if (sc->sc_is_corvette && ma->ma_pos[6] != 0) {
		sc->sc_adapter_id[0] = 7;
		sc->sc_adapter_id[1] = 7;
	} else {
		sc->sc_adapter_id[0] = (ma->ma_pos[3] & CORV_POS3_ID_LO_MASK) >>
		    CORV_POS3_ID_LO_SHIFT;
		sc->sc_adapter_id[1] = sc->sc_is_corvette ?
		    (((ma->ma_pos[4] & CORV_POS4_ID_MASK) >>
		      CORV_POS4_ID_SHIFT) & 0x07) :
		    sc->sc_adapter_id[0];
	}

	sc->sc_separate_bus = false;
	sc->sc_ntargets = 8;
	sc->sc_nbus = 1;

	aprint_normal(" slot %d iobase 0x%lx irq %d scsi-id %d: IBM %s\n",
	    ma->ma_slot + 1, (unsigned long)iobase, sc->sc_irq,
	    sc->sc_adapter_id[0],
	    sc->sc_is_corvette ? "SCSI-2 Fast/Wide (Corvette)" :
	    "SCSI Adapter (Spock)");

	if (bus_space_map(sc->sc_iot, iobase, CORV_IO_SIZE, 0, &sc->sc_ioh)) {
		aprint_error_dev(self, "cannot map I/O space\n");
		goto fail;
	}
	io_mapped = true;

	/* Allocate DMA control pool for SCB/TSB/SGE/POS_INFO */
	if (bus_dmamem_alloc(sc->sc_dmat, sizeof(*sc->sc_pool), PAGE_SIZE, 0,
	    &sc->sc_pool_seg, 1, &rseg, BUS_DMA_NOWAIT) != 0) {
		aprint_error_dev(self, "cannot allocate DMA control pool\n");
		goto fail;
	}
	pool_alloc = true;

	if (bus_dmamem_map(sc->sc_dmat, &sc->sc_pool_seg, rseg,
	    sizeof(*sc->sc_pool), (void **)&sc->sc_pool,
	    BUS_DMA_NOWAIT | BUS_DMA_COHERENT) != 0) {
		aprint_error_dev(self, "cannot map DMA control pool\n");
		goto fail;
	}
	pool_mapped = true;

	if (bus_dmamap_create(sc->sc_dmat, sizeof(*sc->sc_pool), 1,
	    sizeof(*sc->sc_pool), 0, BUS_DMA_NOWAIT, &sc->sc_pool_map) != 0) {
		aprint_error_dev(self, "cannot create DMA pool map\n");
		goto fail;
	}
	pool_map_created = true;

	if (bus_dmamap_load(sc->sc_dmat, sc->sc_pool_map, sc->sc_pool,
	    sizeof(*sc->sc_pool), NULL, BUS_DMA_NOWAIT) != 0) {
		aprint_error_dev(self, "cannot load DMA pool map\n");
		goto fail;
	}
	pool_map_loaded = true;

	memset(sc->sc_pool, 0, sizeof(*sc->sc_pool));
	sc->sc_pool_paddr = sc->sc_pool_map->dm_segs[0].ds_addr;

	/*
	 * Hardware reset, enable DMA (interrupts off while draining reset
	 * completion, querying GET_POS_INFO, and clearing default LDNs).
	 */
	sc->sc_hba_busy = true;
	err = corv_hw_reset_raw(sc);
	if (err != 0) {
		aprint_error_dev(self, "hardware reset failed (%d)\n", err);
		sc->sc_hba_busy = false;
		goto fail;
	}

	err = corv_get_pos_info(sc);
	if (err == ETIMEDOUT) {
		aprint_error_dev(self,
		    "GET_POS_INFO timed out after submission; resetting HBA\n");
		err = corv_hw_reset_raw(sc);
		if (err != 0) {
			aprint_error_dev(self,
			    "post-GET_POS_INFO reset failed (%d)\n", err);
			sc->sc_hba_busy = false;
			if (!corv_mca_isolate_slot(sc)) {
				/* Retain DMA pool if hardware cannot be isolated */
				pool_map_loaded = false;
				pool_map_created = false;
				pool_mapped = false;
				pool_alloc = false;
			}
			goto fail;
		}
	} else if (err != 0) {
		aprint_verbose_dev(self,
		    "GET_POS_INFO failed (%d); using POS defaults\n", err);
	}

	/*
	 * Enable true 32-bit zero-copy DMA (up to 4 GB, no 16 MB bounce)
	 * on Corvette cards installed in a 32-bit MCA slot; fall back to
	 * the 24-bit bounce-safe ma->ma_dmat on 16-bit slots or Spock.
	 */
	sc->sc_data_dmat = sc->sc_dmat;
#if defined(__i386__) || defined(CORV_SIMULATE_I386)
	if (sc->sc_is_corvette && sc->sc_is_32bit_slot)
		sc->sc_data_dmat = &mca32_bus_dma_tag;
#endif
	aprint_normal_dev(self, "%s DMA (%d S/G segments)\n",
	    (sc->sc_data_dmat != sc->sc_dmat) ?
	    "32-bit zero-copy" : "24-bit bounce-safe", CORV_MAX_SG);

	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (bus_dmamap_create(sc->sc_data_dmat, CORV_MAX_XFER,
		    CORV_MAX_SG, CORV_MAX_XFER, 0,
		    BUS_DMA_NOWAIT | BUS_DMA_ALLOCNOW,
		    &sc->sc_ccbs[i].ccb_dmamap) != 0) {
			aprint_error_dev(self, "cannot create CCB DMA map %d\n", i);
			sc->sc_hba_busy = false;
			goto fail;
		}
		sc->sc_ccbs[i].ccb_sc = sc;
		sc->sc_ccbs[i].ccb_ldn = i;
		callout_init(&sc->sc_ccbs[i].ccb_timeout, CALLOUT_MPSAFE);
		nccbs++;
	}

	/* Clear default firmware LDN mappings (0..14) before dynamic use */
	if (sc->sc_is_corvette) {
		err = corv_assign_ldn(sc, 0, 0, 0, 0, CORV_ASSIGN_REMOVE);
		if (err != 0) {
			aprint_error_dev(self,
			    "failed to clear default LDNs (%d)\n", err);
			sc->sc_hba_busy = false;
			if (err == ETIMEDOUT && corv_hw_reset_raw(sc) != 0 &&
			    !corv_mca_isolate_slot(sc)) {
				pool_map_loaded = false;
				pool_map_created = false;
				pool_mapped = false;
				pool_alloc = false;
			}
			goto fail;
		}
	} else {
		for (i = 0; i < CORV_LDN_MAX; i++) {
			err = corv_assign_ldn(sc, i, 0, 0, 0,
			    CORV_ASSIGN_REMOVE);
			if (err != 0) {
				aprint_error_dev(self,
				    "failed to clear default LDN %d (%d)\n",
				    i, err);
				sc->sc_hba_busy = false;
				if (err == ETIMEDOUT &&
				    corv_hw_reset_raw(sc) != 0 &&
				    !corv_mca_isolate_slot(sc)) {
					pool_map_loaded = false;
					pool_map_created = false;
					pool_mapped = false;
					pool_alloc = false;
				}
				goto fail;
			}
		}
	}
	sc->sc_hba_busy = false;

	sc->sc_ih = mca_intr_establish(ma->ma_mc, sc->sc_irq, IPL_BIO,
	    corv_intr, sc);
	if (sc->sc_ih == NULL) {
		aprint_error_dev(self, "cannot establish interrupt %d\n",
		    sc->sc_irq);
		goto fail;
	}

	corv_write_1(sc, CORV_REG_BCR,
	    CORV_BCR_ENABLE_DMA | CORV_BCR_ENABLE_INTR);

	if (sc->sc_nosync || sc->sc_nodiscon) {
		aprint_normal_dev(self, "quirk flags:%s%s\n",
		    sc->sc_nosync ? " nosync" : "",
		    sc->sc_nodiscon ? " nodisconnect" : "");
	}

	if (!pmf_device_register1(self, NULL, NULL, corv_shutdown))
		aprint_error_dev(self, "couldn't establish power handler\n");
#ifdef _KERNEL
	evcnt_attach_dynamic(&sc->sc_ev_dma_retries, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "dma_retries");
	evcnt_attach_dynamic(&sc->sc_ev_dma_errors, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "dma_errors");
	evcnt_attach_dynamic(&sc->sc_ev_scsi_parity, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "scsi_parity");
	evcnt_attach_dynamic(&sc->sc_ev_fw_timeouts, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "fw_timeouts");
	evcnt_attach_dynamic(&sc->sc_ev_aborts, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "aborts");
	evcnt_attach_dynamic(&sc->sc_ev_dev_resets, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "dev_resets");
	evcnt_attach_dynamic(&sc->sc_ev_soft_resets, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "soft_resets");
	evcnt_attach_dynamic(&sc->sc_ev_hw_resets, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "hw_resets");
	evcnt_attach_dynamic(&sc->sc_ev_ldn_evictions, EVCNT_TYPE_MISC, NULL,
	    device_xname(self), "ldn_evictions");
	corv_sysctl_setup(sc);
#endif

	/* Wire up scsipi(9) adapter & channels (1 in Combined, 2 in Separate) */
	sc->sc_adapter.adapt_dev = self;
	sc->sc_adapter.adapt_nchannels = sc->sc_nbus;
	sc->sc_adapter.adapt_openings = CORV_LDN_MAX;
	sc->sc_adapter.adapt_max_periph = 1;
	sc->sc_adapter.adapt_request = corv_scsipi_request;
	sc->sc_adapter.adapt_minphys = corv_minphys;

	for (i = 0; i < sc->sc_nbus; i++) {
		struct scsipi_channel *chan = &sc->sc_chan[i];
		chan->chan_adapter = &sc->sc_adapter;
		chan->chan_bustype = &scsi_bustype;
		chan->chan_channel = i;
		chan->chan_ntargets = sc->sc_ntargets;
		chan->chan_nluns = 8;
		chan->chan_id = sc->sc_adapter_id[i];
		config_found(self, chan, scsiprint, CFARGS_NONE);
	}
	return;

fail:
	if (io_mapped)
		corv_write_1(sc, CORV_REG_BCR, 0);
	for (i = 0; i < nccbs; i++) {
		callout_destroy(&sc->sc_ccbs[i].ccb_timeout);
		bus_dmamap_destroy(sc->sc_data_dmat, sc->sc_ccbs[i].ccb_dmamap);
	}
	if (pool_map_loaded)
		bus_dmamap_unload(sc->sc_dmat, sc->sc_pool_map);
	if (pool_map_created)
		bus_dmamap_destroy(sc->sc_dmat, sc->sc_pool_map);
	if (pool_mapped)
		bus_dmamem_unmap(sc->sc_dmat, sc->sc_pool,
		    sizeof(*sc->sc_pool));
	if (pool_alloc)
		bus_dmamem_free(sc->sc_dmat, &sc->sc_pool_seg, rseg);
	if (io_mapped)
		bus_space_unmap(sc->sc_iot, sc->sc_ioh, CORV_IO_SIZE);
	mutex_destroy(&sc->sc_lock);
}

static void
corv_minphys(struct buf *bp)
{
	if (bp->b_bcount > CORV_MAX_XFER)
		bp->b_bcount = CORV_MAX_XFER;
	minphys(bp);
}

static void
corv_scsipi_request(struct scsipi_channel *chan, scsipi_adapter_req_t req,
    void *arg)
{
	struct corv_softc *sc = device_private(chan->chan_adapter->adapt_dev);
	struct scsipi_xfer *xs;
	struct scsipi_periph *periph;
	struct corv_ccb *ccb;
	struct corv_scb *scb;
	struct corv_sge *sge;
	int ldn, seg, err;
	uint16_t enable;
	bool small_write;

	switch (req) {
	case ADAPTER_REQ_RUN_XFER:
		xs = arg;
		periph = xs->xs_periph;

		/*
		 * Reject unsupported CDB lengths: Long SCB holds at most 12
		 * bytes, and Corvette Rev 0x77 copies cdb_len >> 1 16-bit
		 * words (truncating odd lengths; standard SCSI CDBs are 6/10/12).
		 */
		if (xs->cmdlen <= 0 ||
		    xs->cmdlen > (int)sizeof(scb->scb_u2.cdb) ||
		    (sc->sc_is_corvette && (xs->cmdlen & 1) != 0)) {
			xs->error = XS_DRIVER_STUFFUP;
			scsipi_done(xs);
			return;
		}

		KASSERT(chan->chan_channel >= 0 &&
		    chan->chan_channel < CORV_MAX_BUS);

		/* Never attempt to ASSIGN or select the HBA's own SCSI ID */
		if (periph->periph_target ==
		    sc->sc_adapter_id[chan->chan_channel]) {
			xs->error = XS_SELTIMEOUT;
			scsipi_done(xs);
			return;
		}

		small_write = ((xs->xs_control & XS_CTL_DATA_OUT) != 0 &&
		    xs->datalen > 0 && xs->datalen < 4);

		mutex_enter(&sc->sc_lock);

		if (sc->sc_offline) {
			mutex_exit(&sc->sc_lock);
			xs->error = XS_DRIVER_STUFFUP;
			scsipi_done(xs);
			return;
		}

		/*
		 * Hold off submissions during hardware reset recovery or
		 * 1/2/3-byte concurrent write erratum serialization.
		 */
		if (sc->sc_resetting || sc->sc_erratum_barrier ||
		    (small_write && sc->sc_active_count > 0)) {
			mutex_exit(&sc->sc_lock);
			xs->error = XS_RESOURCE_SHORTAGE;
			scsipi_done(xs);
			return;
		}

		/*
		 * Drain any deferred FEATURE CONTROL sync-clear requested by
		 * ADAPTER_REQ_SET_XFER_MODE while LDN 0xF was busy.
		 */
		if (sc->sc_sync_clear_pending && sc->sc_is_corvette &&
		    !sc->sc_hba_busy) {
			uint32_t sgen = sc->sc_reset_gen;
			sc->sc_hba_busy = true;
			err = corv_feature_control_locked(sc, CORV_LDN_HBA,
			    sc->sc_fw_timeout, sc->sc_ext_rate);
			if (err == ETIMEDOUT && sc->sc_reset_gen == sgen &&
			    !sc->sc_offline && !sc->sc_resetting) {
				corv_hba_reset_locked(sc, CORV_LDN_HBA);
			} else if (sc->sc_reset_gen == sgen &&
			    !sc->sc_offline) {
				sc->sc_hba_busy = false;
				if (err == 0)
					sc->sc_sync_clear_pending = false;
			}
			if (sc->sc_offline || sc->sc_reset_gen != sgen) {
				bool offline = sc->sc_offline;
				mutex_exit(&sc->sc_lock);
				xs->error = offline ? XS_DRIVER_STUFFUP :
				    XS_RESOURCE_SHORTAGE;
				scsipi_done(xs);
				return;
			}
		}

		uint32_t alloc_gen = sc->sc_reset_gen;
		ldn = corv_alloc_ldn(sc, chan->chan_channel,
		    periph->periph_target, periph->periph_lun);
		if (ldn < 0) {
			bool offline = sc->sc_offline;
			mutex_exit(&sc->sc_lock);
			xs->error = offline ? XS_DRIVER_STUFFUP :
			    XS_RESOURCE_SHORTAGE;
			scsipi_done(xs);
			return;
		}

		/*
		 * Re-check reset generation, offline state, and erratum barrier
		 * after corv_alloc_ldn(), since corv_poll_hba() may drop lock.
		 */
		if (sc->sc_offline || sc->sc_reset_gen != alloc_gen ||
		    sc->sc_resetting || sc->sc_erratum_barrier ||
		    (small_write && sc->sc_active_count > 0)) {
			bool offline = sc->sc_offline;
			if (sc->sc_reset_gen == alloc_gen)
				sc->sc_ldn[ldn].ldn_reserved = false;
			mutex_exit(&sc->sc_lock);
			xs->error = offline ? XS_DRIVER_STUFFUP :
			    XS_RESOURCE_SHORTAGE;
			scsipi_done(xs);
			return;
		}

		uint64_t cmd_seq = ++sc->sc_cmd_seq;
		ccb = &sc->sc_ccbs[ldn];
		ccb->ccb_xs = xs;
		ccb->ccb_flags = CORV_CCB_ACTIVE |
		    (small_write ? CORV_CCB_SMALL_WRITE : 0);
		ccb->ccb_seq = cmd_seq;

		scb = &sc->sc_pool->scb[ldn];
		memset(scb, 0, sizeof(*scb));
		memset(&sc->sc_pool->tsb[ldn], 0, sizeof(sc->sc_pool->tsb[ldn]));

		/*
		 * Leave CORV_ENA_TSB_ON_ERR clear so the adapter always writes
		 * the TSB (preserving residual byte counts on short transfers).
		 */
		enable = CORV_ENA_RETRY | CORV_ENA_SUPPRESS_SHORT |
		    CORV_ENA_BYPASS_BUF;
		if (xs->xs_control & XS_CTL_DATA_IN)
			enable |= CORV_ENA_READ_CTRL;

		uint16_t cmd = CORV_CMD_OTHER_SCSI;
		if (sc->sc_nosync ||
		    (sc->sc_target_nosync[chan->chan_channel] &
		     (1U << periph->periph_target)))
			cmd |= CORV_CMD_NO_SYNC;
		if (sc->sc_nodiscon)
			cmd |= CORV_CMD_NO_DISCONNECT;

		scb->scb_cmd = htole16(cmd);
		scb->scb_u1.cdb_len = htole32((uint32_t)xs->cmdlen);
		memcpy(scb->scb_u2.cdb, xs->cmd, xs->cmdlen);

		scb->scb_tsb_addr = htole32((uint32_t)(sc->sc_pool_paddr +
		    offsetof(struct corv_dma_pool, tsb[ldn])));

		if (xs->datalen > 0) {
			err = bus_dmamap_load(sc->sc_data_dmat, ccb->ccb_dmamap,
			    xs->data, xs->datalen, NULL,
			    (xs->xs_control & XS_CTL_NOSLEEP) ?
			    BUS_DMA_NOWAIT : BUS_DMA_WAITOK);
			if (err != 0) {
				ccb->ccb_xs = NULL;
				ccb->ccb_flags = 0;
				ccb->ccb_seq = 0;
				sc->sc_ldn[ldn].ldn_reserved = false;
				mutex_exit(&sc->sc_lock);
				xs->error = XS_DRIVER_STUFFUP;
				scsipi_done(xs);
				return;
			}
			bus_dmamap_sync(sc->sc_data_dmat, ccb->ccb_dmamap, 0,
			    ccb->ccb_dmamap->dm_mapsize,
			    (xs->xs_control & XS_CTL_DATA_IN) ?
			    BUS_DMASYNC_PREREAD : BUS_DMASYNC_PREWRITE);

			if (ccb->ccb_dmamap->dm_nsegs == 1) {
				scb->scb_buf_addr = htole32(
				    (uint32_t)ccb->ccb_dmamap->dm_segs[0].ds_addr);
				scb->scb_buf_len = htole32(
				    (uint32_t)ccb->ccb_dmamap->dm_segs[0].ds_len);
			} else {
				enable |= CORV_ENA_SG_LIST;
				sge = sc->sc_pool->sge[ldn];
				for (seg = 0; seg < ccb->ccb_dmamap->dm_nsegs; seg++) {
					sge[seg].sge_addr = htole32(
					    (uint32_t)ccb->ccb_dmamap->dm_segs[seg].ds_addr);
					sge[seg].sge_len = htole32(
					    (uint32_t)ccb->ccb_dmamap->dm_segs[seg].ds_len);
				}
				scb->scb_buf_addr = htole32((uint32_t)(
				    sc->sc_pool_paddr +
				    offsetof(struct corv_dma_pool, sge[ldn][0])));
				scb->scb_buf_len = htole32(
				    (uint32_t)(ccb->ccb_dmamap->dm_nsegs *
				    sizeof(struct corv_sge)));
			}
		}

		scb->scb_enable = htole16(enable);

		bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0,
		    sizeof(*sc->sc_pool),
		    BUS_DMASYNC_PREWRITE | BUS_DMASYNC_PREREAD);

		sc->sc_ldn[ldn].ldn_busy = true;
		sc->sc_ldn[ldn].ldn_reserved = false;
		sc->sc_ldn[ldn].ldn_ccb = ccb;
		sc->sc_active_count++;
		if (small_write)
			sc->sc_erratum_barrier = true;

		err = corv_issue_cmd(sc,
		    (uint32_t)(sc->sc_pool_paddr +
		    offsetof(struct corv_dma_pool, scb[ldn])),
		    CORV_ATTN_LONG_SCB | (uint8_t)ldn);
		if (err != 0) {
			sc->sc_ldn[ldn].ldn_busy = false;
			sc->sc_ldn[ldn].ldn_ccb = NULL;
			sc->sc_active_count--;
			if (small_write)
				sc->sc_erratum_barrier = false;
			if (xs->datalen > 0)
				bus_dmamap_unload(sc->sc_data_dmat,
				    ccb->ccb_dmamap);
			ccb->ccb_xs = NULL;
			ccb->ccb_flags = 0;
			ccb->ccb_seq = 0;
			mutex_exit(&sc->sc_lock);
			xs->error = XS_DRIVER_STUFFUP;
			scsipi_done(xs);
			return;
		}

		if (small_write)
			sc->sc_stats.short_writes++;
		if (xs->datalen > 0) {
			int nsegs = ccb->ccb_dmamap->dm_nsegs;
			if (nsegs <= 1)
				sc->sc_stats.sg_hist[0]++;
			else if (nsegs <= 4)
				sc->sc_stats.sg_hist[1]++;
			else if (nsegs <= 12)
				sc->sc_stats.sg_hist[2]++;
			else if (nsegs <= 16)
				sc->sc_stats.sg_hist[3]++;
			else
				sc->sc_stats.sg_hist[4]++;
		}

		if (xs->xs_control & XS_CTL_POLL) {
			int timeout = uimax(xs->timeout, 1000) * 1000;
			uint8_t done_ldn;

			while (timeout-- > 0 && !sc->sc_offline &&
			    sc->sc_ldn[ldn].ldn_busy &&
			    ccb->ccb_seq == cmd_seq) {
				if (corv_intr_locked(sc, &done_ldn) &&
				    done_ldn == (uint8_t)ldn &&
				    (!sc->sc_ldn[ldn].ldn_busy ||
				     ccb->ccb_seq != cmd_seq))
					break;
				delay(1);
			}
			if (!sc->sc_offline && sc->sc_ldn[ldn].ldn_busy &&
			    ccb->ccb_seq == cmd_seq) {
				int abort_wait = 500000;
				uint32_t abort_gen = sc->sc_reset_gen;

				/* Phase 1: IM_ABORT on target LDN */
				ccb->ccb_flags |= CORV_CCB_ABORTING;
				if (corv_issue_cmd(sc, CORV_IMM_ABORT,
				    CORV_ATTN_IMM_CMD | (uint8_t)ldn) == 0) {
					CORV_STAT_INC(sc, aborts);
					while (abort_wait-- > 0 &&
					    !sc->sc_offline &&
					    sc->sc_reset_gen == abort_gen &&
					    ((sc->sc_ldn[ldn].ldn_busy &&
					      ccb->ccb_seq == cmd_seq) ||
					     sc->sc_ldn[ldn].ldn_abort_ack_pending)) {
						(void)corv_intr_locked(sc,
						    NULL);
						delay(1);
					}
				}
				/*
				 * Phase 2 (Corvette only): Surgical Device
				 * Reset on target LDN. Skipped on Spock where
				 * 0x0400 indexes by LDN rather than assigned
				 * target ID.
				 */
				if (sc->sc_is_corvette &&
				    !sc->sc_offline &&
				    sc->sc_reset_gen == abort_gen &&
				    sc->sc_ldn[ldn].ldn_busy &&
				    ccb->ccb_seq == cmd_seq) {
					int devrst_wait = 500000;

					ccb->ccb_flags |=
					    CORV_CCB_DEV_RESETTING;
					if (corv_issue_cmd(sc, CORV_IMM_RESET,
					    CORV_ATTN_IMM_CMD |
					    (uint8_t)ldn) == 0) {
						CORV_STAT_INC(sc, dev_resets);
						while (devrst_wait-- > 0 &&
						    !sc->sc_offline &&
						    sc->sc_reset_gen == abort_gen &&
						    ((sc->sc_ldn[ldn].ldn_busy &&
						      ccb->ccb_seq == cmd_seq) ||
						     sc->sc_ldn[ldn].ldn_abort_ack_pending)) {
							(void)corv_intr_locked(
							    sc, NULL);
							delay(1);
						}
					}
				}
				/*
				 * Phase 3: If abort/device reset or delayed
				 * abort ack did not arrive, escalate to HBA
				 * reset BEFORE releasing DMA maps or returning
				 * the LDN to service.
				 */
				if (!sc->sc_offline &&
				    sc->sc_reset_gen == abort_gen &&
				    ((sc->sc_ldn[ldn].ldn_busy &&
				      ccb->ccb_seq == cmd_seq) ||
				     sc->sc_ldn[ldn].ldn_abort_ack_pending))
					corv_hba_reset_locked(sc, ldn);
			}
			if (sc->sc_ldn[ldn].ldn_busy &&
			    ccb->ccb_seq == cmd_seq) {
				/*
				 * Hardware reset and MCA POS2 slot isolation
				 * both failed: DMA quiescence is unconfirmed,
				 * so we cannot safely complete xs, nor can a
				 * polled request return without XS_STS_DONE.
				 */
				mutex_exit(&sc->sc_lock);
				panic("%s: unrecoverable DMA isolation failure "
				    "during polled I/O",
				    device_xname(sc->sc_dev));
			}
		} else {
			ccb->ccb_armed = true;
			callout_reset(&ccb->ccb_timeout,
			    mstohz(uimax(xs->timeout, 1000)),
			    corv_timeout, ccb);
		}

		mutex_exit(&sc->sc_lock);
		break;

	case ADAPTER_REQ_GROW_RESOURCES:
		break;

	case ADAPTER_REQ_SET_XFER_MODE: {
		struct scsipi_xfer_mode *xm = arg;
		int bus = chan->chan_channel;
		uint16_t bit;
		bool was_nosync;

		if (xm == NULL || bus < 0 || bus >= CORV_MAX_BUS ||
		    xm->xm_target < 0 || xm->xm_target >= sc->sc_ntargets)
			break;

		bit = (uint16_t)(1U << xm->xm_target);
		mutex_enter(&sc->sc_lock);
		was_nosync = (sc->sc_target_nosync[bus] & bit) != 0;
		if (sc->sc_nosync || !(xm->xm_mode & PERIPH_CAP_SYNC)) {
			sc->sc_target_nosync[bus] |= bit;
			xm->xm_mode &= ~PERIPH_CAP_SYNC;
			xm->xm_period = 0;
			xm->xm_offset = 0;
			if (!was_nosync && sc->sc_is_corvette &&
			    !sc->sc_offline && !sc->sc_resetting) {
				if (!sc->sc_hba_busy) {
					uint32_t sgen = sc->sc_reset_gen;
					sc->sc_hba_busy = true;
					err = corv_feature_control_locked(sc,
					    CORV_LDN_HBA, sc->sc_fw_timeout,
					    sc->sc_ext_rate);
					if (err == ETIMEDOUT &&
					    sc->sc_reset_gen == sgen &&
					    !sc->sc_offline &&
					    !sc->sc_resetting) {
						corv_hba_reset_locked(sc,
						    CORV_LDN_HBA);
					} else if (sc->sc_reset_gen == sgen &&
					    !sc->sc_offline) {
						sc->sc_hba_busy = false;
						if (err != 0)
							sc->sc_sync_clear_pending =
							    true;
					}
				} else {
					sc->sc_sync_clear_pending = true;
				}
			}
		} else {
			sc->sc_target_nosync[bus] &= (uint16_t)~bit;
		}
		if (!sc->sc_is_corvette)
			xm->xm_mode &= ~PERIPH_CAP_WIDE16;
		mutex_exit(&sc->sc_lock);

		scsipi_async_event(chan, ASYNC_EVENT_XFER_MODE, xm);
		break;
	}
	}
}

static int
corv_intr_locked(struct corv_softc *sc, uint8_t *ldnp)
{
	uint8_t bsr, isr, event, ldn;
	struct corv_ccb *ccb;
	struct scsipi_xfer *xs;
	struct corv_tsb *tsb;
	uint32_t resid;
	bool was_aborting;
	bool abort_succeeded = false;

	if (sc->sc_offline)
		return 0;

	bsr = corv_read_1(sc, CORV_REG_BSR);
	if (bsr == 0xff || (bsr & CORV_BSR_INTR_REQ) == 0)
		return 0;

	/* Wait for attention register not busy before reading ISR & EOI */
	if (corv_wait_not_busy(sc, 10000) != 0)
		return 0;

	isr = corv_read_1(sc, CORV_REG_ISR);
	event = isr & CORV_ISR_EVENT_MASK;
	ldn = isr & CORV_ISR_LDN_MASK;
	if (ldnp != NULL)
		*ldnp = ldn;

	/* Always issue EOI for this LDN */
	corv_write_1(sc, CORV_REG_ATTN, CORV_ATTN_EOI | ldn);

	if (ldn == CORV_LDN_HBA) {
		if (event == CORV_ISR_RESET_OK && sc->sc_post_fault_pending) {
			sc->sc_post_fault_pending = false;
			aprint_verbose_dev(sc->sc_dev,
			    "transient POST bus fault cleared (ISR 0x0F)\n");
			return 1;
		}
		sc->sc_hba_event = event;
		sc->sc_hba_done = true;
		return 1;
	}

	if (sc->sc_resetting || ldn >= CORV_LDN_MAX)
		return 1;

	/*
	 * Consume delayed ABORT acknowledgement for an LDN whose original SCB
	 * completed right before ABORT reached the adapter. Accept only the
	 * expected IMM_OK; any other event (e.g. HW_FAIL, CMD_ERR) escalates
	 * to hardware reset.
	 */
	if (sc->sc_ldn[ldn].ldn_abort_ack_pending && !sc->sc_ldn[ldn].ldn_busy) {
		if (event == CORV_ISR_IMM_OK) {
			corv_cancel_callout_locked(sc, &sc->sc_ccbs[ldn]);
			sc->sc_ldn[ldn].ldn_abort_ack_pending = false;
			return 1;
		}
		if (event == CORV_ISR_HW_FAIL)
			CORV_STAT_INC(sc, dma_errors);
		aprint_error_dev(sc->sc_dev,
		    "unexpected event 0x%02x while awaiting delayed abort ack "
		    "on ldn %u; escalating to reset\n", event, ldn);
		corv_hba_reset_locked(sc, ldn);
		return 1;
	}

	if (!sc->sc_ldn[ldn].ldn_busy)
		return 1;

	bus_dmamap_sync(sc->sc_dmat, sc->sc_pool_map, 0, sizeof(*sc->sc_pool),
	    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);

	ccb = sc->sc_ldn[ldn].ldn_ccb;
	tsb = &sc->sc_pool->tsb[ldn];
	was_aborting = ((ccb->ccb_flags & CORV_CCB_ABORTING) != 0);

	/*
	 * Validate event BEFORE releasing DMA ownership or LDN state:
	 * - Non-aborting target LDNs only ever execute SCBs; ignore stray
	 *   or late IMM_OK (0xA0) without disturbing the active SCB.
	 * - Aborting LDNs accept IMM_OK (abort acknowledged) or SCB_OK/RETRY
	 *   (original SCB finished right before ABORT):
	 *     * Corvette Rev 0x77 silently drops IM_ABORT when a completion is
	 *       already in the ISR/FIFO, so no second 0xA0 will ever arrive —
	 *       complete cleanly and release the LDN immediately. Likewise, if
	 *       the original SCB completed with CMD_FAIL (0xC0) and populated
	 *       the zeroed TSB (e.g. CHECK CONDITION / BUSY / SELTIMEOUT),
	 *       deliver the real SCB status rather than resetting peer disks.
	 *     * Spock (0x8EFF/0x8EFE) delivers a delayed 0xA0 after the SCB
	 *       completion, so hold the LDN under a bounded recovery timer.
	 *   Any unpopulated/abort error event fails recovery and resets HBA.
	 */
	if (!was_aborting) {
		if (event == CORV_ISR_IMM_OK)
			return 1;
	} else {
		if (event == CORV_ISR_IMM_OK) {
			abort_succeeded = true;
		} else if (event == CORV_ISR_SCB_OK ||
		    event == CORV_ISR_SCB_RETRY) {
			if (!sc->sc_is_corvette)
				sc->sc_ldn[ldn].ldn_abort_ack_pending = true;
		} else if (event == CORV_ISR_CMD_FAIL &&
		    (ccb->ccb_flags & CORV_CCB_DEV_RESETTING) == 0 &&
		    (tsb->tsb_last_scb_addr != 0 ||
		     tsb->tsb_end_status != 0 ||
		     tsb->tsb_dev_status != 0 ||
		     tsb->tsb_cmd_status != 0 ||
		     tsb->tsb_dev_error != 0 ||
		     tsb->tsb_cmd_error != 0 ||
		     tsb->tsb_residual != 0)) {
			/* Original SCB populated TSB before IM_ABORT arrived */
			if (!sc->sc_is_corvette)
				sc->sc_ldn[ldn].ldn_abort_ack_pending = true;
		} else {
			if (event == CORV_ISR_HW_FAIL)
				CORV_STAT_INC(sc, dma_errors);
			aprint_error_dev(sc->sc_dev,
			    "abort failed on ldn %u (evt=0x%02x); escalating "
			    "to reset\n", ldn, event);
			corv_hba_reset_locked(sc, ldn);
			return 1;
		}
	}

	corv_cancel_callout_locked(sc, ccb);
	xs = ccb->ccb_xs;

	if (xs->datalen > 0) {
		bus_dmamap_sync(sc->sc_data_dmat, ccb->ccb_dmamap, 0,
		    ccb->ccb_dmamap->dm_mapsize,
		    (xs->xs_control & XS_CTL_DATA_IN) ?
		    BUS_DMASYNC_POSTREAD : BUS_DMASYNC_POSTWRITE);
		bus_dmamap_unload(sc->sc_data_dmat, ccb->ccb_dmamap);
	}

	sc->sc_ldn[ldn].ldn_busy = false;
	sc->sc_ldn[ldn].ldn_ccb = NULL;
	sc->sc_active_count--;
	if (ccb->ccb_flags & CORV_CCB_SMALL_WRITE)
		sc->sc_erratum_barrier = false;
	ccb->ccb_xs = NULL;
	ccb->ccb_flags = 0;
	ccb->ccb_seq = 0;

	/*
	 * Arm a bounded recovery timer when awaiting a delayed ABORT ack.
	 * If the previous callout is still draining, corv_timeout() will arm
	 * this timer as soon as the drain completes.
	 */
	if (sc->sc_ldn[ldn].ldn_abort_ack_pending &&
	    !sc->sc_ldn[ldn].ldn_draining) {
		ccb->ccb_armed = true;
		callout_reset(&ccb->ccb_timeout,
		    mstohz(CORV_ABORT_TIMEOUT_MS), corv_timeout, ccb);
	}

	resid = le32toh(tsb->tsb_residual);
	if (resid > (uint32_t)xs->datalen)
		resid = (uint32_t)xs->datalen;

	if (abort_succeeded) {
		xs->error = XS_TIMEOUT;
		xs->resid = xs->datalen;
	} else {
		int done_bus = (sc->sc_ldn[ldn].ldn_bus >= 0 &&
		    sc->sc_ldn[ldn].ldn_bus < CORV_MAX_BUS) ?
		    sc->sc_ldn[ldn].ldn_bus : 0;
		uint32_t xfer = (uint32_t)xs->datalen - resid;

		switch (event) {
		case CORV_ISR_SCB_OK:
		case CORV_ISR_SCB_RETRY:
			if (event == CORV_ISR_SCB_RETRY)
				CORV_STAT_INC(sc, dma_retries);
			sc->sc_stats.bus_cmds[done_bus]++;
			if (xs->datalen > 0) {
				if (xs->xs_control & XS_CTL_DATA_IN)
					sc->sc_stats.bus_read_bytes[done_bus] +=
					    xfer;
				else
					sc->sc_stats.bus_write_bytes[done_bus] +=
					    xfer;
			}
			if (!sc->sc_last_tsb_valid || !sc->sc_last_tsb_fault ||
			    event == CORV_ISR_SCB_RETRY) {
				sc->sc_last_tsb = *tsb;
				sc->sc_last_tsb_ldn = ldn;
				sc->sc_last_tsb_event = event;
				sc->sc_last_tsb_valid = true;
				if (event == CORV_ISR_SCB_RETRY)
					sc->sc_last_tsb_fault = true;
			}
			xs->status = SCSI_OK;
			xs->error = XS_NOERROR;
			xs->resid = (int)resid;
			break;
		default: {
			uint8_t dev_err = tsb->tsb_dev_error;
			uint8_t cmd_err = tsb->tsb_cmd_error;
			uint16_t flags = le16toh(tsb->tsb_retry_count);
			uint16_t trace = le16toh(tsb->tsb_reserved2);
			const char *errlog = (flags & CORV_TSB_FLAG_ERR_LOG) ?
			    " [flash errlog]" : "";
			const char *fault = NULL;

			xs->status = tsb->tsb_dev_status;
			xs->resid = (int)resid;

			switch (dev_err) {
			case CORV_DEV_ERR_TERM0:
				fault = "Bus 0 termination power fault";
				break;
			case CORV_DEV_ERR_TERM1:
				fault = "Bus 1 termination power fault";
				break;
			case CORV_DEV_ERR_DIFF0:
				fault = "Bus 0 differential sense fault";
				break;
			case CORV_DEV_ERR_DIFF1:
				fault = "Bus 1 differential sense fault";
				break;
			case CORV_DEV_ERR_PARITY:
				CORV_STAT_INC(sc, scsi_parity);
				fault = "SCSI bus parity error";
				break;
			case CORV_DEV_ERR_BUS_FREE:
				fault = "unexpected SCSI bus free";
				break;
			default:
				break;
			}
			if (cmd_err == CORV_CMD_ERR_DMA_0 ||
			    cmd_err == CORV_CMD_ERR_DMA_2 ||
			    event == CORV_ISR_HW_FAIL)
				CORV_STAT_INC(sc, dma_errors);
			if (cmd_err == CORV_CMD_ERR_TIMEOUT)
				CORV_STAT_INC(sc, fw_timeouts);
			if (fault == NULL) {
				if (cmd_err == CORV_CMD_ERR_DMA_0 ||
				    cmd_err == CORV_CMD_ERR_DMA_2 ||
				    event == CORV_ISR_HW_FAIL)
					fault = "MCA host-bus DMA error";
				else if (cmd_err == CORV_CMD_ERR_TIMEOUT)
					fault =
					    "adapter command watchdog timeout";
			}
			if (fault != NULL) {
				aprint_error_dev(sc->sc_dev,
				    "%s on ldn %u (bus %d target %d lun %d, "
				    "evt=0x%02x dev_err=0x%02x cmd_err=0x%02x "
				    "trace=0x%04x)%s\n",
				    fault, ldn, sc->sc_ldn[ldn].ldn_bus,
				    sc->sc_ldn[ldn].ldn_target,
				    sc->sc_ldn[ldn].ldn_lun, event, dev_err,
				    cmd_err, trace, errlog);
			}
			if (sc->sc_debug) {
				aprint_verbose_dev(sc->sc_dev,
				    "TSB err ldn=%u evt=0x%02x end=0x%04x "
				    "flags=0x%04x dev_st=0x%02x cmd_st=0x%02x "
				    "dev_err=0x%02x cmd_err=0x%02x "
				    "trace=0x%04x resid=%u%s\n",
				    ldn, event, le16toh(tsb->tsb_end_status),
				    flags, tsb->tsb_dev_status,
				    tsb->tsb_cmd_status, dev_err, cmd_err,
				    trace, resid, errlog);
			}

			if (dev_err != CORV_DEV_ERR_SELTIMEOUT &&
			    cmd_err != CORV_DEV_ERR_SELTIMEOUT) {
				sc->sc_last_tsb = *tsb;
				sc->sc_last_tsb_ldn = ldn;
				sc->sc_last_tsb_event = event;
				sc->sc_last_tsb_valid = true;
				sc->sc_last_tsb_fault = true;
			}

			if (dev_err == CORV_DEV_ERR_SELTIMEOUT ||
			    cmd_err == CORV_DEV_ERR_SELTIMEOUT) {
				/*
				 * Selection timeout: IBM Spock/Corvette TSB
				 * reports 0x10 in dev_error (and may also set
				 * dev_status=0x02); classify before SCSI_CHECK.
				 */
				xs->status = SCSI_OK;
				xs->error = XS_SELTIMEOUT;
			} else if (cmd_err == CORV_CMD_ERR_TIMEOUT) {
				xs->status = SCSI_OK;
				xs->error = XS_TIMEOUT;
			} else if (dev_err == CORV_DEV_ERR_BUS_RESET) {
				xs->status = SCSI_OK;
				xs->error = XS_RESET;
			} else if (xs->status == SCSI_CHECK) {
				/*
				 * NetBSD scsipi(9) requires XS_BUSY +
				 * SCSI_CHECK to trigger REQUEST SENSE.
				 */
				xs->error = XS_BUSY;
			} else if (xs->status == SCSI_BUSY ||
			    xs->status == SCSI_QUEUE_FULL) {
				xs->error = XS_BUSY;
			} else {
				xs->error = XS_DRIVER_STUFFUP;
			}
			break;
		}
		}
	}

	mutex_exit(&sc->sc_lock);
	scsipi_done(xs);
	mutex_enter(&sc->sc_lock);
	return 1;
}

static int
corv_intr(void *arg)
{
	struct corv_softc *sc = arg;
	int rv;

	mutex_enter(&sc->sc_lock);
	rv = corv_intr_locked(sc, NULL);
	mutex_exit(&sc->sc_lock);
	return rv;
}

static void
corv_timeout(void *arg)
{
	struct corv_ccb *ccb = arg;
	struct corv_softc *sc = ccb->ccb_sc;
	int ldn = ccb->ccb_ldn;

	mutex_enter(&sc->sc_lock);
	ccb->ccb_armed = false;

	/* Stale callout that raced with completion: release LDN drain lock */
	if (sc->sc_ldn[ldn].ldn_draining) {
		sc->sc_ldn[ldn].ldn_draining = false;
		if (!sc->sc_offline && !sc->sc_ldn[ldn].ldn_busy &&
		    sc->sc_ldn[ldn].ldn_abort_ack_pending) {
			ccb->ccb_armed = true;
			callout_reset(&ccb->ccb_timeout,
			    mstohz(CORV_ABORT_TIMEOUT_MS), corv_timeout, ccb);
		}
		mutex_exit(&sc->sc_lock);
		return;
	}

	/* Bounded wait for delayed ABORT acknowledgement expired */
	if (!sc->sc_offline && !sc->sc_ldn[ldn].ldn_busy &&
	    sc->sc_ldn[ldn].ldn_abort_ack_pending) {
		aprint_error_dev(sc->sc_dev,
		    "delayed abort ack timed out on ldn %d; escalating to "
		    "reset\n", ldn);
		corv_hba_reset_locked(sc, ldn);
		mutex_exit(&sc->sc_lock);
		return;
	}

	if (sc->sc_offline || (ccb->ccb_flags & CORV_CCB_ACTIVE) == 0 ||
	    !sc->sc_ldn[ldn].ldn_busy || sc->sc_ldn[ldn].ldn_ccb != ccb) {
		mutex_exit(&sc->sc_lock);
		return;
	}

	if ((ccb->ccb_flags & CORV_CCB_ABORTING) == 0) {
		/*
		 * Phase 1: Issue IM_ABORT_IMM_CMD (0x040F) and retain DMA map
		 * and LDN ownership until the adapter acknowledges abort.
		 */
		aprint_error_dev(sc->sc_dev,
		    "command timeout on ldn %d (bus %d target %d lun %d), "
		    "issuing abort\n",
		    ldn, sc->sc_ldn[ldn].ldn_bus, sc->sc_ldn[ldn].ldn_target,
		    sc->sc_ldn[ldn].ldn_lun);

		ccb->ccb_flags |= CORV_CCB_ABORTING;
		if (corv_issue_cmd(sc, CORV_IMM_ABORT,
		    CORV_ATTN_IMM_CMD | (uint8_t)ldn) == 0) {
			CORV_STAT_INC(sc, aborts);
			ccb->ccb_armed = true;
			callout_reset(&ccb->ccb_timeout,
			    mstohz(CORV_ABORT_TIMEOUT_MS), corv_timeout, ccb);
			mutex_exit(&sc->sc_lock);
			return;
		}
	}

	if (sc->sc_is_corvette &&
	    (ccb->ccb_flags & CORV_CCB_DEV_RESETTING) == 0) {
		/*
		 * Phase 2 (Corvette only): Surgical single-LDN Device Reset
		 * (0x0400 on target LDN) before escalating to adapter-wide
		 * reset. Skipped on Spock where 0x0400 indexes by LDN rather
		 * than assigned target ID.
		 */
		aprint_error_dev(sc->sc_dev,
		    "abort failed/timed out on ldn %d, issuing device reset\n",
		    ldn);

		ccb->ccb_flags |= CORV_CCB_DEV_RESETTING | CORV_CCB_ABORTING;
		if (corv_issue_cmd(sc, CORV_IMM_RESET,
		    CORV_ATTN_IMM_CMD | (uint8_t)ldn) == 0) {
			CORV_STAT_INC(sc, dev_resets);
			ccb->ccb_armed = true;
			callout_reset(&ccb->ccb_timeout,
			    mstohz(CORV_ABORT_TIMEOUT_MS), corv_timeout, ccb);
			mutex_exit(&sc->sc_lock);
			return;
		}
	}

	/*
	 * Phase 3: Device reset submission failed or timed out.
	 * Escalate to soft adapter reset -> hardware reset -> POS2 isolation
	 * to halt all DMA before freeing resources.
	 */
	corv_hba_reset_locked(sc, ldn);
	mutex_exit(&sc->sc_lock);
}
