/*
 * Production-code host regression harness for driver/corv_mca.c.
 * Compiles and executes the REAL production corv_mca.c functions against
 * lightweight NetBSD kernel stubs to verify C1, C2, H3, CHECK CONDITION,
 * CDB validation, callout draining, residuals, and 18-device LRU eviction.
 */
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal NetBSD kernel stubs for compiling driver/corv_mca.c ---- */
#ifndef __packed
#define __packed __attribute__((__packed__))
#endif
#define __KERNEL_RCSID(n, s)
#define KASSERT(x) assert(x)
#define CFATTACH_DECL_NEW(name, sz, m, a, d, act) \
	static int (*const _cf_match_##name)(device_t, cfdata_t, void *) = (m); \
	static void (*const _cf_attach_##name)(device_t, device_t, void *) = (a)
#define CFARGS_NONE 0
#define PAGE_SIZE 4096
#define IPL_BIO 5
#define MUTEX_DEFAULT 0
#define CALLOUT_MPSAFE 1
#define BUS_DMA_NOWAIT 0x01
#define BUS_DMA_WAITOK 0x00
#define BUS_DMA_ALLOCNOW 0x02
#define BUS_DMA_COHERENT 0x04
#define BUS_DMASYNC_PREREAD 0x01
#define BUS_DMASYNC_POSTREAD 0x02
#define BUS_DMASYNC_PREWRITE 0x04
#define BUS_DMASYNC_POSTWRITE 0x08

#ifndef htole16
#define htole16(x) ((uint16_t)(x))
#endif
#ifndef htole32
#define htole32(x) ((uint32_t)(x))
#endif
#ifndef le16toh
#define le16toh(x) ((uint16_t)(x))
#endif
#ifndef le32toh
#define le32toh(x) ((uint32_t)(x))
#endif

static inline unsigned int uimax(unsigned int a, unsigned int b) { return a > b ? a : b; }
static inline int mstohz(int ms) { return ms; }

typedef void *device_t;
struct cfdata { int cf_flags; };
typedef struct cfdata *cfdata_t;
typedef int bus_space_tag_t;
typedef int bus_space_handle_t;
typedef uintptr_t bus_addr_t;
typedef size_t bus_size_t;
typedef void *mca_chipset_tag_t;
typedef struct { int locked; } kmutex_t;
typedef struct { bool pending; bool fired; void (*fn)(void *); void *arg; } callout_t;

struct x86_bus_dma_tag { int is32; };
typedef struct x86_bus_dma_tag *bus_dma_tag_t;
static struct x86_bus_dma_tag mca32_bus_dma_tag __attribute__((unused)) = { .is32 = 1 };

typedef struct { bus_addr_t ds_addr; bus_size_t ds_len; } bus_dma_segment_t;
struct stub_dmamap {
	int dm_nsegs;
	bus_size_t dm_mapsize;
	bus_dma_segment_t dm_segs[32];
	bool loaded;
};
typedef struct stub_dmamap *bus_dmamap_t;

struct buf { size_t b_bcount; };
static void minphys(struct buf *bp) { (void)bp; }

#define MCA_PRODUCT_IBM_SCSI2_FW	0x8efc
#define MCA_PRODUCT_IBM_SCSI_CACHE	0x8eff
#define MCA_PRODUCT_IBM_SCSI		0x8efe

struct mca_attach_args {
	bus_space_tag_t ma_iot;
	bus_dma_tag_t ma_dmat;
	mca_chipset_tag_t ma_mc;
	int ma_slot;
	int ma_pos[8];
	int ma_id;
};

/* scsipi(9) minimal definitions */
#define SCSI_OK		0x00
#define SCSI_CHECK	0x02
#define SCSI_BUSY	0x08
#define SCSI_QUEUE_FULL	0x28

#define XS_NOERROR		0
#define XS_BUSY			2
#define XS_SELTIMEOUT		3
#define XS_TIMEOUT		4
#define XS_RESET		5
#define XS_DRIVER_STUFFUP	6
#define XS_RESOURCE_SHORTAGE	7

#define XS_CTL_NOSLEEP		0x0001
#define XS_CTL_POLL		0x0002
#define XS_CTL_DATA_IN		0x0010
#define XS_CTL_DATA_OUT		0x0020

typedef enum {
	ADAPTER_REQ_RUN_XFER,
	ADAPTER_REQ_GROW_RESOURCES,
	ADAPTER_REQ_SET_XFER_MODE
} scsipi_adapter_req_t;

struct scsipi_channel;
struct scsipi_adapter {
	device_t adapt_dev;
	int adapt_nchannels;
	int adapt_openings;
	int adapt_max_periph;
	void (*adapt_request)(struct scsipi_channel *, scsipi_adapter_req_t, void *);
	void (*adapt_minphys)(struct buf *);
};
struct scsipi_bustype { int dummy; };
static struct scsipi_bustype scsi_bustype;
struct scsipi_channel {
	struct scsipi_adapter *chan_adapter;
	struct scsipi_bustype *chan_bustype;
	int chan_channel;
	int chan_ntargets;
	int chan_nluns;
	int chan_id;
};
struct scsipi_periph {
	int periph_target;
	int periph_lun;
};
#define PERIPH_CAP_SYNC		0x0008
#define PERIPH_CAP_WIDE16	0x0010
#define ASYNC_EVENT_XFER_MODE	1

struct scsipi_xfer_mode {
	int xm_target;
	int xm_mode;
	int xm_period;
	int xm_offset;
};

struct scsipi_xfer {
	struct scsipi_periph *xs_periph;
	int xs_control;
	uint8_t cmd[16];
	int cmdlen;
	void *data;
	int datalen;
	int resid;
	int error;
	uint8_t status;
	int timeout;
};

/* ---- Test instrumentation & virtual register bank ---- */
static struct {
	uint8_t bsr;
	uint8_t isr_queue[32];
	int isr_head, isr_tail;
	uint8_t bcr;
	uint32_t cir;
	uint8_t last_attn;
	int unload_count;
	int done_count;
	struct scsipi_xfer *last_done_xs;
	bool fail_hw_reset;
	bool fail_pos_isolate;
	bool fail_remove_ldn;
	bool auto_imm_ack;
	bool suppress_set_ack;
	bool auto_scb_ok_once;
	bool force_callout_expired;
	bool floating_bus_ff;
	int pos2;
	int panic_count;
	int reg_read_count;
	int reg_write_count;
	void (*on_scsipi_done)(struct scsipi_xfer *);
	int assign_remove_count;
	int assign_set_count;
	uint32_t last_assign_cir;
	bool reset_bus_fault_3f;
	bool reset_transient_3f_0f;
	bool reset_late_0f_before_remove;
	uint8_t *pos_target_buf;
	const uint8_t *pos_resp_data;
	size_t pos_resp_len;
	bool auto_pos_scb_ok;
	int hw_reset_count;
	int abort_cmd_count;
	int dev_reset_cmd_count;
	int soft_reset_cmd_count;
	int feat_ctrl_cmd_count;
	uint32_t last_feat_ctrl_cir;
	bool auto_soft_reset_ack;
	bool auto_feat_ctrl_ack;
	bool fail_assign_set_ef;
	bool fail_feat_ctrl_ef;
	bool auto_get_complete_ok;
	int get_complete_count;
	const uint8_t *hba_scb_raw;
	uint8_t *hba_tsb_target;
	const uint8_t *hba_tsb_resp;
	size_t hba_tsb_resp_len;
	char last_err_msg[256];
	int err_msg_count;
	char normal_msgs[1024];
	int normal_msg_count;
	char last_verbose_msg[256];
	int verbose_msg_count;
	int dma_pacing_cmd_count;
	uint32_t last_dma_pacing_cir;
	bool auto_dma_pacing_ack;
	bool fail_dma_pacing_ef;
	bool auto_get_ldn_map_ok;
	int get_ldn_map_count;
	uint16_t *ldn_map_target;
	const uint16_t *ldn_map_resp;
} g_hw;

static bool g_panic_armed;
static jmp_buf g_panic_jmp;

static void
hw_push_isr(uint8_t isr)
{
	g_hw.isr_queue[g_hw.isr_tail++ % 32] = isr;
	g_hw.bsr |= 0x02; /* CORV_BSR_INTR_REQ */
}

static void
hw_reset_state(void)
{
	memset(&g_hw, 0, sizeof(g_hw));
	g_hw.bsr = 0x04; /* CORV_BSR_CMD_EMPTY */
	g_hw.pos2 = 0x01; /* Card enabled (POS2 bit 0) */
	g_panic_armed = false;
}

static void *g_dev_priv;
static struct cfdata g_cfdata;
static int g_async_events;
static void *device_private(device_t d) { (void)d; return g_dev_priv; }
static cfdata_t device_cfdata(device_t d) { (void)d; return &g_cfdata; }
static const char *device_xname(device_t d) { (void)d; return "corv0"; }
static bool pmf_device_register1(device_t d, bool (*s)(device_t, const void *),
    bool (*r)(device_t, const void *), bool (*sh)(device_t, int)) {
	(void)d; (void)s; (void)r; (void)sh; return true;
}
static void scsipi_async_event(struct scsipi_channel *c, int ev, void *arg) {
	(void)c; (void)ev; (void)arg; g_async_events++;
}
static void __attribute__((noreturn)) panic(const char *fmt, ...) {
	(void)fmt;
	g_hw.panic_count++;
	if (g_panic_armed) {
		g_panic_armed = false;
		longjmp(g_panic_jmp, 1);
	}
	abort();
}
static int mca_conf_read(mca_chipset_tag_t mc, int slot, int reg) {
	(void)mc; (void)slot;
	return (reg == 2) ? g_hw.pos2 : 0;
}
static void mca_conf_write(mca_chipset_tag_t mc, int slot, int reg, int data) {
	(void)mc; (void)slot;
	if (reg == 2 && !g_hw.fail_pos_isolate)
		g_hw.pos2 = data & 0xff;
}
static void mutex_init(kmutex_t *m, int t, int ipl) { (void)t; (void)ipl; m->locked = 0; }
static void mutex_destroy(kmutex_t *m) { (void)m; }
static void mutex_enter(kmutex_t *m) { m->locked++; }
static void mutex_exit(kmutex_t *m) { m->locked--; }
static void callout_init(callout_t *c, unsigned f) { (void)f; memset(c, 0, sizeof(*c)); }
static void callout_destroy(callout_t *c) { (void)c; }
static void callout_reset(callout_t *c, int t, void (*fn)(void *), void *a) {
	(void)t; c->pending = true; c->fired = false; c->fn = fn; c->arg = a;
}
static bool callout_stop(callout_t *c) {
	bool exp = g_hw.force_callout_expired || c->fired;
	c->pending = false;
	c->fired = false;
	return exp;
}
static void delay(int us) { (void)us; }
static void aprint_normal(const char *fmt, ...) { (void)fmt; }
static void aprint_normal_dev(device_t d, const char *fmt, ...) {
	va_list ap;
	size_t used = strlen(g_hw.normal_msgs);
	(void)d;
	if (used + 1 < sizeof(g_hw.normal_msgs)) {
		va_start(ap, fmt);
		vsnprintf(g_hw.normal_msgs + used,
		    sizeof(g_hw.normal_msgs) - used, fmt, ap);
		va_end(ap);
	}
	g_hw.normal_msg_count++;
}
static void aprint_verbose_dev(device_t d, const char *fmt, ...) {
	va_list ap;
	(void)d;
	va_start(ap, fmt);
	vsnprintf(g_hw.last_verbose_msg, sizeof(g_hw.last_verbose_msg), fmt, ap);
	va_end(ap);
	g_hw.verbose_msg_count++;
}
static void aprint_error_dev(device_t d, const char *fmt, ...) {
	va_list ap;
	(void)d;
	va_start(ap, fmt);
	vsnprintf(g_hw.last_err_msg, sizeof(g_hw.last_err_msg), fmt, ap);
	va_end(ap);
	g_hw.err_msg_count++;
}
static int scsiprint(void *a, const char *p) { (void)a; (void)p; return 0; }
static void config_found(device_t d, void *a, int (*p)(void *, const char *), int f) {
	(void)d; (void)a; (void)p; (void)f;
}
static int bus_space_map(bus_space_tag_t t, bus_addr_t a, bus_size_t s, int f, bus_space_handle_t *h) {
	(void)t; (void)a; (void)s; (void)f; *h = 1; return 0;
}
static void bus_space_unmap(bus_space_tag_t t, bus_space_handle_t h, bus_size_t s) {
	(void)t; (void)h; (void)s;
}
static void *mca_intr_establish(mca_chipset_tag_t mc, int irq, int ipl, int (*fn)(void *), void *arg) {
	(void)mc; (void)irq; (void)ipl; (void)fn; (void)arg; return (void *)1;
}

static uint8_t
bus_space_read_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg)
{
	(void)t; (void)h;
	g_hw.reg_read_count++;
	if (g_hw.floating_bus_ff)
		return 0xff;
	if (reg == 7) /* BSR */
		return g_hw.bsr;
	if (reg == 6) /* ISR */
		return (g_hw.isr_head < g_hw.isr_tail) ?
		    g_hw.isr_queue[g_hw.isr_head % 32] : 0;
	if (reg == 5) /* BCR */
		return g_hw.bcr;
	return 0;
}

static void
bus_space_write_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg, uint8_t val)
{
	(void)t; (void)h;
	g_hw.reg_write_count++;
	if (reg == 5) { /* BCR */
		uint8_t prev = g_hw.bcr;
		g_hw.bcr = val;
		if (val & 0x80) {
			g_hw.hw_reset_count++;
			g_hw.isr_head = g_hw.isr_tail = 0;
			g_hw.bsr = 0x01; /* BUSY */
		} else if (prev & 0x80) {
			if (!g_hw.fail_hw_reset) {
				g_hw.bsr = 0x04;
				if (g_hw.reset_transient_3f_0f) {
					hw_push_isr(0x3f);
					hw_push_isr(0x0f);
				} else if (g_hw.reset_late_0f_before_remove ||
				    g_hw.reset_bus_fault_3f) {
					hw_push_isr(0x3f);
				} else {
					hw_push_isr(0x0f);
				}
			} else {
				g_hw.bsr = 0x01; /* stuck BUSY, no ack */
			}
		}
	} else if (reg == 4) { /* ATTN */
		g_hw.last_attn = val;
		uint8_t req = val & 0xf0;
		uint8_t ldn = val & 0x0f;
		if (req == 0xe0) { /* EOI */
			if (g_hw.isr_head < g_hw.isr_tail)
				g_hw.isr_head++;
			if (g_hw.isr_head >= g_hw.isr_tail)
				g_hw.bsr &= ~0x02;
		} else if (req == 0x10) { /* IMM_CMD */
			uint16_t cmd = (uint16_t)(g_hw.cir & 0xffff);
			if (cmd == 0x040e) { /* ASSIGN */
				bool is_rem = ((g_hw.cir >> 23) & 1) != 0;
				g_hw.last_assign_cir = g_hw.cir;
				if (is_rem) {
					g_hw.assign_remove_count++;
					if (g_hw.reset_late_0f_before_remove) {
						g_hw.reset_late_0f_before_remove = false;
						hw_push_isr(0x0f);
					}
					if (g_hw.fail_remove_ldn)
						hw_push_isr(0xc0 | 0x0f);
					else if (g_hw.auto_imm_ack)
						hw_push_isr(0xa0 | 0x0f);
				} else {
					g_hw.assign_set_count++;
					if (g_hw.fail_assign_set_ef)
						hw_push_isr(0xe0 | 0x0f);
					else if (g_hw.auto_imm_ack &&
					    !g_hw.suppress_set_ack)
						hw_push_isr(0xa0 | 0x0f);
				}
			} else if (cmd == 0x040f) { /* ABORT */
				g_hw.abort_cmd_count++;
			} else if (cmd == 0x0400) { /* RESET */
				if (ldn == 0x0f) {
					g_hw.soft_reset_cmd_count++;
					if (g_hw.auto_soft_reset_ack)
						hw_push_isr(0xa0 | 0x0f);
				} else {
					g_hw.dev_reset_cmd_count++;
				}
			} else if (cmd == 0x040c) { /* FEATURE CONTROL */
				g_hw.feat_ctrl_cmd_count++;
				g_hw.last_feat_ctrl_cir = g_hw.cir;
				if (g_hw.fail_feat_ctrl_ef)
					hw_push_isr((uint8_t)(0xe0 | ldn));
				else if (g_hw.auto_feat_ctrl_ack)
					hw_push_isr((uint8_t)(0xa0 | ldn));
			} else if (cmd == 0x040d) { /* DMA PACING */
				g_hw.dma_pacing_cmd_count++;
				g_hw.last_dma_pacing_cir = g_hw.cir;
				if (g_hw.fail_dma_pacing_ef)
					hw_push_isr((uint8_t)(0xe0 | ldn));
				else if (g_hw.auto_dma_pacing_ack)
					hw_push_isr((uint8_t)(0xa0 | ldn));
			}
		} else if (req == 0x30 && (val & 0x0f) == 0x0f) {
			uint16_t hba_cmd = 0;
			if (g_hw.hba_scb_raw != NULL) {
				memcpy(&hba_cmd, g_hw.hba_scb_raw, sizeof(hba_cmd));
				hba_cmd = le16toh(hba_cmd);
			}
			if (hba_cmd == 0x1c07 && g_hw.auto_get_complete_ok) {
				g_hw.get_complete_count++;
				if (g_hw.hba_tsb_target != NULL &&
				    g_hw.hba_tsb_resp != NULL &&
				    g_hw.hba_tsb_resp_len > 0)
					memcpy(g_hw.hba_tsb_target,
					    g_hw.hba_tsb_resp,
					    g_hw.hba_tsb_resp_len);
				hw_push_isr(0x10 | 0x0f);
			} else if (hba_cmd == 0x1c2a && g_hw.auto_get_ldn_map_ok) {
				g_hw.get_ldn_map_count++;
				if (g_hw.ldn_map_target != NULL &&
				    g_hw.ldn_map_resp != NULL)
					memcpy(g_hw.ldn_map_target,
					    g_hw.ldn_map_resp, 32);
				hw_push_isr(0x10 | 0x0f);
			} else if (g_hw.auto_pos_scb_ok) {
				if (g_hw.pos_target_buf != NULL &&
				    g_hw.pos_resp_data != NULL &&
				    g_hw.pos_resp_len > 0)
					memcpy(g_hw.pos_target_buf,
					    g_hw.pos_resp_data,
					    g_hw.pos_resp_len);
				hw_push_isr(0x10 | 0x0f);
			}
		} else if (req == 0x40 && g_hw.auto_scb_ok_once) {
			g_hw.auto_scb_ok_once = false;
			hw_push_isr((uint8_t)(0x10 | (val & 0x0f)));
		}
	}
}

static void
bus_space_write_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg, uint32_t val)
{
	(void)t; (void)h;
	g_hw.reg_write_count++;
	if (reg == 0)
		g_hw.cir = val;
}

static int bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t sz, bus_size_t al,
    bus_size_t b, bus_dma_segment_t *s, int ns, int *rs, int fl) {
	(void)t; (void)al; (void)b; (void)ns; (void)fl;
	s[0].ds_addr = (bus_addr_t)calloc(1, sz);
	s[0].ds_len = sz;
	*rs = 1;
	return 0;
}
static void bus_dmamem_free(bus_dma_tag_t t, bus_dma_segment_t *s, int ns) {
	(void)t; (void)ns; free((void *)s[0].ds_addr);
}
static int bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *s, int ns,
    bus_size_t sz, void **kvap, int fl) {
	(void)t; (void)ns; (void)sz; (void)fl; *kvap = (void *)s[0].ds_addr; return 0;
}
static void bus_dmamem_unmap(bus_dma_tag_t t, void *kva, bus_size_t sz) {
	(void)t; (void)kva; (void)sz;
}
static int bus_dmamap_create(bus_dma_tag_t t, bus_size_t sz, int ns,
    bus_size_t msz, bus_size_t b, int fl, bus_dmamap_t *mp) {
	(void)t; (void)sz; (void)ns; (void)msz; (void)b; (void)fl;
	*mp = calloc(1, sizeof(**mp));
	return 0;
}
static void bus_dmamap_destroy(bus_dma_tag_t t, bus_dmamap_t m) { (void)t; free(m); }
static int bus_dmamap_load(bus_dma_tag_t t, bus_dmamap_t m, void *buf,
    bus_size_t sz, void *p, int fl) {
	(void)t; (void)p; (void)fl;
	m->dm_nsegs = 1;
	m->dm_mapsize = sz;
	m->dm_segs[0].ds_addr = (bus_addr_t)(uintptr_t)buf;
	m->dm_segs[0].ds_len = sz;
	m->loaded = true;
	return 0;
}
static void bus_dmamap_sync(bus_dma_tag_t t, bus_dmamap_t m, bus_addr_t o,
    bus_size_t l, int ops) { (void)t; (void)m; (void)o; (void)l; (void)ops; }
static void bus_dmamap_unload(bus_dma_tag_t t, bus_dmamap_t m) {
	(void)t;
	if (m->loaded) {
		m->loaded = false;
		g_hw.unload_count++;
	}
}
static void scsipi_done(struct scsipi_xfer *xs) {
	g_hw.done_count++;
	g_hw.last_done_xs = xs;
	if (g_hw.on_scsipi_done)
		g_hw.on_scsipi_done(xs);
}

/* Include the REAL production NetBSD driver directly! */
#define _SYS_CDEFS_H_
#define _SYS_PARAM_H_
#define _SYS_SYSTM_H_
#define _SYS_DEVICE_H_
#define _SYS_KERNEL_H_
#define _SYS_BUF_H_
#define _SYS_BUS_H_
#define _SYS_CALLOUT_H_
#define _SYS_ENDIAN_H_
#define _SYS_INTR_H_
#define _SYS_MUTEX_H_
#define _DEV_SCSIPI_SCSI_ALL_H_
#define _DEV_SCSIPI_SCSIPI_ALL_H_
#define _DEV_SCSIPI_SCSICONF_H_
#define _DEV_MCA_MCAREG_H_
#define _DEV_MCA_MCAVAR_H_
#define _DEV_MCA_MCADEVS_H_

#include "../../driver/corv_mca.c"

static void
init_test_sc(struct corv_softc *sc, struct corv_dma_pool *pool,
    struct stub_dmamap *pool_map, struct stub_dmamap ccb_maps[CORV_LDN_MAX])
{
	memset(sc, 0, sizeof(*sc));
	memset(pool, 0, sizeof(*pool));
	memset(pool_map, 0, sizeof(*pool_map));
	memset(ccb_maps, 0, sizeof(struct stub_dmamap) * CORV_LDN_MAX);

	g_dev_priv = sc;
	sc->sc_dev = (device_t)1;
	sc->sc_is_corvette = true;
	sc->sc_separate_bus = true;
	sc->sc_fw_timeout = CORV_FEAT_DEFAULT_TIMEOUT;
	sc->sc_ext_rate = 3;
	sc->sc_pacing = 100;
	sc->sc_pos4b = 0xff;
	sc->sc_adapter_id[0] = 7;
	sc->sc_adapter_id[1] = 7;
	sc->sc_ntargets = 16;
	sc->sc_nbus = 2;
	sc->sc_pool = pool;
	sc->sc_pool_map = pool_map;
	sc->sc_pool_paddr = (bus_addr_t)(uintptr_t)pool;
	sc->sc_adapter.adapt_dev = sc->sc_dev;
	for (int b = 0; b < CORV_MAX_BUS; b++) {
		sc->sc_chan[b].chan_adapter = &sc->sc_adapter;
		sc->sc_chan[b].chan_channel = b;
		sc->sc_chan[b].chan_id = sc->sc_adapter_id[b];
	}

	for (int i = 0; i < CORV_LDN_MAX; i++) {
		sc->sc_ccbs[i].ccb_sc = sc;
		sc->sc_ccbs[i].ccb_ldn = i;
		sc->sc_ccbs[i].ccb_dmamap = &ccb_maps[i];
	}
}

static struct corv_softc *g_reset_hook_sc;
static void
trigger_reset_during_done(struct scsipi_xfer *xs)
{
	(void)xs;
	g_hw.on_scsipi_done = NULL;
	/* Simulate timeout recovery resetting the HBA while ASSIGN dropped lock */
	mutex_enter(&g_reset_hook_sc->sc_lock);
	corv_hba_reset_locked(g_reset_hook_sc, 2);
	mutex_exit(&g_reset_hook_sc->sc_lock);
}

static struct scsipi_xfer *g_reuse_xs;
static void
resubmit_same_ldn_during_done(struct scsipi_xfer *xs)
{
	(void)xs;
	g_hw.on_scsipi_done = NULL;
	corv_scsipi_request(&g_reset_hook_sc->sc_chan[0],
	    ADAPTER_REQ_RUN_XFER, g_reuse_xs);
}

int
main(void)
{
	struct corv_softc sc;
	struct corv_dma_pool pool;
	struct stub_dmamap pool_map, ccb_maps[CORV_LDN_MAX];
	uint8_t buf[512];
	struct scsipi_periph periph = { .periph_target = 4, .periph_lun = 0 };
	struct scsipi_xfer xs;

	/* Suppress unused cfattach pointers */
	(void)_cf_match_corv_mca;
	(void)_cf_attach_corv_mca;

	/* ---- T1 (C1): Failed hardware reset + unconfirmed POS2 retains DMA ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.fail_hw_reset = true;
	g_hw.fail_pos_isolate = true;
	g_hw.auto_imm_ack = true;
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &periph;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmdlen = 10;
	xs.data = buf;
	xs.datalen = sizeof(buf);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_ldn[0].ldn_busy && ccb_maps[0].loaded);

	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, 0);
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_offline);
	assert(g_hw.bcr == 0);
	assert(g_hw.unload_count == 0);
	assert(g_hw.done_count == 0);
	assert(sc.sc_ldn[0].ldn_busy && ccb_maps[0].loaded);

	/* New requests while offline must be rejected with XS_DRIVER_STUFFUP */
	struct scsipi_xfer xs2 = xs;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs2);
	assert(g_hw.done_count == 1 && xs2.error == XS_DRIVER_STUFFUP);
	printf("[PASS] T1 (C1): Failed HW reset takes adapter offline, retains DMA, bcr=0\n");

	/* ---- T2 (C1b): Post-reset REMOVE_LDN failure takes adapter offline ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	g_hw.fail_remove_ldn = true;
	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, 0);
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_offline && g_hw.bcr == 0);
	assert(g_hw.unload_count == 1 && g_hw.done_count == 1);
	printf("[PASS] T2 (C1b): Post-reset REMOVE_LDN failure takes adapter offline (bcr=0)\n");

	/* ---- T3 (C2a): CMD_ERR during abort escalates to HW reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.fail_hw_reset = true; /* Make escalation unmistakably observable */
	g_hw.fail_pos_isolate = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	hw_push_isr(CORV_ISR_CMD_ERR | 0);
	assert(corv_intr(&sc) == 1);
	/* Must have escalated to reset (offline, DMA retained), NOT unloaded on CMD_ERR */
	assert(sc.sc_offline && g_hw.unload_count == 0 && g_hw.done_count == 0);
	printf("[PASS] T3 (C2a): CMD_ERR during abort escalates to reset without premature unload\n");

	/* ---- T4 (C2b / Spock): SCB completion precedes abort ack -> blocks LDN reuse until IMM_OK ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false; /* Spock delayed-ack contract */
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	hw_push_isr(CORV_ISR_IMM_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending);
	assert(!sc.sc_ldn[0].ldn_busy && g_hw.done_count == 1 && xs.error == XS_NOERROR);
	/* Attempt to reuse LDN 0 for same (target 4, lun 0) MUST be blocked */
	mutex_enter(&sc.sc_lock);
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == -1);
	mutex_exit(&sc.sc_lock);
	/* Delayed IMM_OK arrives and drains ldn_abort_ack_pending */
	assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[0].ldn_abort_ack_pending);
	mutex_enter(&sc.sc_lock);
	int reused = corv_alloc_ldn(&sc, 0, 4, 0);
	assert(reused == 0);
	sc.sc_ldn[0].ldn_reserved = false;
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T4 (C2b/Spock): Late ABORT ack blocks LDN reuse until IMM_OK drains\n");

	/* ---- T5 (C2c): Stray IMM_OK on non-aborting busy LDN ignored ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	hw_push_isr(CORV_ISR_IMM_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_busy && ccb_maps[0].loaded);
	assert(g_hw.unload_count == 0 && g_hw.done_count == 0);
	printf("[PASS] T5 (C2c): Stray IMM_OK on busy SCB LDN ignored; request stays active\n");

	/* ---- T6 (H3): Reset during ASSIGN discards stale allocation via sc_reset_gen ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	/* Start an active request on target 4 (LDN 0) */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_ldn[0].ldn_busy);
	/* Queue completion of LDN 0 BEFORE the ASSIGN ack for target 5 */
	g_hw.auto_imm_ack = false;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	g_reset_hook_sc = &sc;
	g_hw.on_scsipi_done = trigger_reset_during_done;
	/* Re-enable auto_imm_ack only for reset's REMOVE_LDNs inside hook */
	g_hw.auto_imm_ack = true;
	mutex_enter(&sc.sc_lock);
	int stale = corv_alloc_ldn(&sc, 0, 5, 0);
	mutex_exit(&sc.sc_lock);
	assert(stale == -1);
	assert(sc.sc_reset_gen == 1 && !sc.sc_hba_busy && !sc.sc_ldn[1].ldn_mapped);
	printf("[PASS] T6 (H3): Mid-ASSIGN hardware reset discards stale allocation via reset_gen\n");

	/* ---- T7 (Review #3 & #4): CHECK CONDITION -> XS_BUSY & oversized CDB rejected ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	struct scsipi_xfer xs16 = xs;
	xs16.cmdlen = 16; /* READ(16) */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs16);
	assert(xs16.error == XS_DRIVER_STUFFUP && g_hw.assign_set_count == 0);

	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_status = SCSI_CHECK;
	pool.tsb[0].tsb_dev_error = 0x00;
	pool.tsb[0].tsb_cmd_error = 0x00;
	pool.tsb[0].tsb_residual = 128;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.status == SCSI_CHECK && xs.error == XS_BUSY && xs.resid == 128);

	/* IBM Spock/Corvette selection timeout sets dev_error=0x10 alongside dev_status=0x02 */
	xs.error = 0;
	xs.status = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_status = SCSI_CHECK;
	pool.tsb[0].tsb_dev_error = 0x10;
	pool.tsb[0].tsb_cmd_error = 0x00;
	pool.tsb[0].tsb_residual = 512;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.status == SCSI_OK && xs.error == XS_SELTIMEOUT);
	printf("[PASS] T7: Oversized 16B CDB rejected; SCSI_CHECK->XS_BUSY; dev_err=0x10->XS_SELTIMEOUT\n");

	/* ---- T8 (Review #5 & #7): Stale callout drain + short-transfer residual ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	g_hw.force_callout_expired = true;
	pool.tsb[0].tsb_residual = 256;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_NOERROR && xs.resid == 256);
	assert(sc.sc_ldn[0].ldn_draining);
	/* LDN 0 must NOT be reusable while stale callout hasn't entered yet */
	mutex_enter(&sc.sc_lock);
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == -1);
	mutex_exit(&sc.sc_lock);
	/* Stale corv_timeout runs and clears ldn_draining cleanly */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(!sc.sc_ldn[0].ldn_draining);
	printf("[PASS] T8: Production callout drain blocks reuse & short-xfer resid=256 preserved\n");

	/* ---- T9 (F2): 18-device LRU eviction — Corvette direct overwrite vs Spock REMOVE+SET ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 18; d++) {
		int t = (d % 6);
		int l = (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 0 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	/* Corvette MUST overwrite idle LRU LDNs directly (0 REMOVE_ALLs!) */
	assert(g_hw.assign_set_count == 18 && g_hw.assign_remove_count == 0);

	/* Spock still issues single-LDN REMOVE before SET on LRU eviction */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false;
	g_hw.auto_imm_ack = true;
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 18; d++) {
		int t = (d % 6);
		int l = (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 0 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	assert(g_hw.assign_set_count == 18 && g_hw.assign_remove_count == 3);
	printf("[PASS] T9 (F2): 18-device LRU eviction (Corvette: 18 SET / 0 REMOVE; Spock: 18 SET / 3 REMOVE)\n");

	/* ---- T10a (R1a): Polled failed reset + POS2 isolation safely completes xs ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.fail_hw_reset = true;
	g_hw.fail_pos_isolate = false; /* MCA POS2 slot disable succeeds */
	struct scsipi_xfer xs_poll = xs;
	xs_poll.xs_control = XS_CTL_DATA_IN | XS_CTL_POLL;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_poll);
	assert(sc.sc_offline && g_hw.bcr == 0);
	assert((g_hw.pos2 & CORV_POS2_ENABLE) == 0);
	assert(g_hw.unload_count == 1 && g_hw.done_count == 1);
	assert(xs_poll.error == XS_DRIVER_STUFFUP && g_hw.panic_count == 0);
	assert(!sc.sc_ldn[0].ldn_busy && !ccb_maps[0].loaded);
	printf("[PASS] T10a (R1): Polled failed reset isolated via MCA POS2 -> offline, DMA unloaded, done\n");

	/* ---- T10b (R1b): Polled failed reset + failed POS2 isolation -> explicit panic ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.fail_hw_reset = true;
	g_hw.fail_pos_isolate = true; /* Isolation unconfirmed -> cannot unload or return */
	xs_poll = xs;
	xs_poll.xs_control = XS_CTL_DATA_IN | XS_CTL_POLL;
	g_panic_armed = true;
	if (setjmp(g_panic_jmp) == 0) {
		corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_poll);
		assert(!"expected explicit terminal panic on unisolated polled DMA failure");
	}
	assert(g_hw.panic_count == 1);
	assert(sc.sc_offline && g_hw.bcr == 0);
	assert(g_hw.unload_count == 0 && g_hw.done_count == 0);
	assert(sc.sc_ldn[0].ldn_busy && ccb_maps[0].loaded);
	assert(sc.sc_lock.locked == 0);
	printf("[PASS] T10b (R1): Unisolated polled reset failure retains DMA and halts via explicit panic\n");

	/* ---- T11 (R2a / Spock): SCB completes during abort, ack lost -> bounded timer escalates ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false; /* Spock delayed-ack contract */
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending && !sc.sc_ldn[0].ldn_busy);
	assert(sc.sc_ccbs[0].ccb_armed && sc.sc_ccbs[0].ccb_timeout.pending);
	/* Lost IMM_OK: bounded timer expires and escalates to HBA reset */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(sc.sc_reset_gen == 1 && !sc.sc_offline);
	assert(!sc.sc_ldn[0].ldn_abort_ack_pending);
	mutex_enter(&sc.sc_lock);
	int recovered_ldn = corv_alloc_ldn(&sc, 0, 4, 0);
	assert(recovered_ldn >= 0);
	sc.sc_ldn[recovered_ldn].ldn_reserved = false;
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T11 (R2/Spock): Missing delayed ABORT ack escalates via bounded timer and recovers LDN\n");

	/* ---- T12 (R2b / Spock): HW_FAIL while awaiting delayed ABORT ack triggers reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false; /* Spock delayed-ack contract */
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending && sc.sc_ccbs[0].ccb_timeout.pending);
	hw_push_isr(CORV_ISR_HW_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_reset_gen == 1 && !sc.sc_ldn[0].ldn_abort_ack_pending);
	assert(!sc.sc_ccbs[0].ccb_timeout.pending);
	printf("[PASS] T12 (R2/Spock): HW_FAIL during ldn_abort_ack_pending escalates to HBA reset\n");

	/* ---- T13: LDN reused while previous polled loop unwinds leaves new request active ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.auto_scb_ok_once = true;
	struct scsipi_xfer xs_new = xs;
	xs_new.xs_control = XS_CTL_DATA_IN; /* Async request reusing LDN 0 */
	g_reset_hook_sc = &sc;
	g_reuse_xs = &xs_new;
	g_hw.on_scsipi_done = resubmit_same_ldn_during_done;
	xs_poll = xs;
	xs_poll.xs_control = XS_CTL_DATA_IN | XS_CTL_POLL;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_poll);
	assert(xs_poll.error == XS_NOERROR && g_hw.done_count == 1);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ccbs[0].ccb_xs == &xs_new);
	assert(ccb_maps[0].loaded && (sc.sc_ccbs[0].ccb_flags & CORV_CCB_ABORTING) == 0);
	assert(sc.sc_reset_gen == 0 && g_hw.panic_count == 0);
	printf("[PASS] T13: LDN reused during polled scsipi_done() leaves new request untouched\n");

	/* ---- T14 (R6): ASSIGN timeout resets HBA so stale IMM_OK cannot validate next mapping ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.suppress_set_ack = true;
	mutex_enter(&sc.sc_lock);
	int r_first = corv_alloc_ldn(&sc, 0, 4, 0);
	mutex_exit(&sc.sc_lock);
	/* Submitted once (no 3x stacking), escalated to full HBA reset */
	assert(r_first == -1);
	assert(g_hw.assign_set_count == 1);
	assert(sc.sc_reset_gen == 1 && !sc.sc_offline && !sc.sc_hba_busy);
	assert(!sc.sc_ldn[0].ldn_mapped);
	/* Even if a stale 0xAF was pending before reset, reset flushed it; next unacked SET also fails */
	mutex_enter(&sc.sc_lock);
	int r_second = corv_alloc_ldn(&sc, 0, 5, 0);
	mutex_exit(&sc.sc_lock);
	assert(r_second == -1 && g_hw.assign_set_count == 2);
	assert(sc.sc_reset_gen == 2 && !sc.sc_ldn[0].ldn_mapped);
	/* If HBA reset fails on ASSIGN timeout, adapter goes offline and rejects later mapping even with 0xAF queued */
	g_hw.fail_hw_reset = true;
	g_hw.fail_pos_isolate = false;
	mutex_enter(&sc.sc_lock);
	int r_third = corv_alloc_ldn(&sc, 0, 6, 0);
	mutex_exit(&sc.sc_lock);
	assert(r_third == -1 && sc.sc_offline);
	hw_push_isr(CORV_ISR_IMM_OK | CORV_LDN_HBA);
	mutex_enter(&sc.sc_lock);
	assert(corv_alloc_ldn(&sc, 0, 6, 0) == -1);
	mutex_exit(&sc.sc_lock);
	assert(g_hw.assign_set_count == 3 && !sc.sc_ldn[0].ldn_mapped);
	printf("[PASS] T14 (R6): ASSIGN timeout resets/offlines HBA; stale IMM_OK cannot validate next mapping\n");

	/* ---- T15 (R9): Shared interrupt after POS2 isolation returns 0 without register access ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_offline = true;
	g_hw.pos2 = 0x00;
	g_hw.floating_bus_ff = true;
	g_hw.reg_read_count = 0;
	g_hw.reg_write_count = 0;
	g_hw.last_attn = 0;
	assert(corv_intr(&sc) == 0);
	assert(g_hw.reg_read_count == 0 && g_hw.reg_write_count == 0);
	assert(g_hw.last_attn == 0);
	printf("[PASS] T15 (R9): Offline adapter returns 0 on shared IRQ with 0xFF bus without touching registers\n");

	/* ---- T16 (Spock): Original timeout callout draining when delayed ACK arrives ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false; /* Spock delayed-ack contract */
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	g_hw.force_callout_expired = true;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending && sc.sc_ldn[0].ldn_draining);
	assert(!sc.sc_ccbs[0].ccb_timeout.pending);
	/* Delayed IMM_OK arrives before stale callout finishes draining */
	g_hw.force_callout_expired = false;
	hw_push_isr(CORV_ISR_IMM_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[0].ldn_abort_ack_pending);
	/* Stale callout drains: must NOT arm a new timer or trigger reset */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(!sc.sc_ldn[0].ldn_draining && !sc.sc_ccbs[0].ccb_armed);
	assert(!sc.sc_ccbs[0].ccb_timeout.pending && sc.sc_reset_gen == 0);
	printf("[PASS] T16 (Spock): Draining timeout callout with early IMM_OK leaves no spurious reset or timer\n");

	/* ---- T17 (Spock): Original timeout callout draining with missing ACK arms recovery timer ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false; /* Spock delayed-ack contract */
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	g_hw.force_callout_expired = true;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending && sc.sc_ldn[0].ldn_draining);
	assert(!sc.sc_ccbs[0].ccb_timeout.pending);
	/* Stale callout drains with ACK still missing -> arms bounded recovery timer */
	g_hw.force_callout_expired = false;
	corv_timeout(&sc.sc_ccbs[0]);
	assert(!sc.sc_ldn[0].ldn_draining && sc.sc_ldn[0].ldn_abort_ack_pending);
	assert(sc.sc_ccbs[0].ccb_armed && sc.sc_ccbs[0].ccb_timeout.pending);
	assert(sc.sc_reset_gen == 0);
	/* Bounded recovery timer expires -> escalates to HBA reset */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(sc.sc_reset_gen == 1 && !sc.sc_ldn[0].ldn_abort_ack_pending);
	printf("[PASS] T17 (Spock): Draining timeout callout with missing ACK arms bounded timer and escalates\n");

	/* ---- T18 (R14 / F1): Incomplete/invalid vs Rev 0x77 GET_POS_INFO validation ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_mca_id = CORV_MCA_ID_CORVETTE;
	sc.sc_is_corvette = true;
	sc.sc_hba_busy = true;
	g_hw.pos_target_buf = pool.pos_buf.raw;
	g_hw.auto_pos_scb_ok = true;

	/* Case A: 6-byte truncated response ending before connector_size */
	struct corv_pos_info pi_sim;
	memset(&pi_sim, 0, sizeof(pi_sim));
	pi_sim.pos_id = htole16(CORV_MCA_ID_CORVETTE);
	pi_sim.pos_3a = 0xec; /* Bus 0 ID 7 */
	pi_sim.pos_2 = CORV_POS2_ENABLE;
	pi_sim.int_level = 14;
	pi_sim.pos_4a = 0x38; /* Bus 1 ID 7 */
	pi_sim.connector_size = htole16(0x0077);
	pi_sim.num_luns = 32;
	pi_sim.num_puns = 30;
	pi_sim.num_ldns = 16;
	pi_sim.pos_4b = CORV_POS4B_SEPARATE_BUS;
	pi_sim.num_bus = htole16(1);

	g_hw.pos_resp_data = (const uint8_t *)&pi_sim;
	g_hw.pos_resp_len = 6; /* Ends before connector_size! */
	sc.sc_is_32bit_slot = true; /* Must be reset to false */
	assert(corv_get_pos_info(&sc) == EIO);
	assert(!sc.sc_is_32bit_slot);

	/* Case B: Wrong adapter ID */
	pi_sim.pos_id = htole16(0x0000);
	g_hw.pos_resp_len = sizeof(pi_sim);
	assert(corv_get_pos_info(&sc) == EIO);
	assert(!sc.sc_is_32bit_slot);

	/* Case C: Valid 16-bit MCA connector (Rev 0x77: 0x1077) */
	pi_sim.pos_id = htole16(CORV_MCA_ID_CORVETTE);
	pi_sim.connector_size = htole16(0x1077);
	assert(corv_get_pos_info(&sc) == 0);
	assert(!sc.sc_is_32bit_slot);

	/* Case D: Complete valid 32-bit Rev 0x77 Corvette response (0x0077) */
	pi_sim.connector_size = htole16(0x0077);
	assert(corv_get_pos_info(&sc) == 0);
	assert(sc.sc_is_32bit_slot && sc.sc_separate_bus && sc.sc_nbus == 2 &&
	    sc.sc_ntargets == 16);

	/* Case E: Spock 18-byte response (num_puns=7, num_ldns=16, pos_4b=0xff) */
	sc.sc_mca_id = CORV_MCA_ID_SPOCK_CACHE;
	sc.sc_is_corvette = false;
	sc.sc_nbus = 1;
	sc.sc_ntargets = 8;
	pi_sim.pos_id = htole16(CORV_MCA_ID_SPOCK_CACHE);
	pi_sim.connector_size = htole16(0x1000);
	pi_sim.num_luns = 8;
	pi_sim.num_puns = 7;
	pi_sim.num_ldns = 16;
	g_hw.pos_resp_len = CORV_POS_INFO_LEN_STD;
	assert(corv_get_pos_info(&sc) == 0);
	assert(!sc.sc_is_32bit_slot && sc.sc_nbus == 1 && sc.sc_ntargets == 8);
	printf("[PASS] T18 (R14/F1): Truncated/invalid vs Rev 0x77 (luns=32,puns=30,0x0077) & Spock 18B verified\n");

	/* ---- T19: NO_SYNC / NO_DISCONNECT flags & ADAPTER_REQ_SET_XFER_MODE ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_ntargets = 16;
	g_hw.auto_imm_ack = true;

	/* Default: neither NO_SYNC nor NO_DISCONNECT set */
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(le16toh(pool.scb[0].scb_cmd) == CORV_CMD_OTHER_SCSI);
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);

	/* Per-target SET_XFER_MODE disabling sync on target 4 -> CORV_CMD_NO_SYNC */
	struct scsipi_xfer_mode xm;
	memset(&xm, 0, sizeof(xm));
	xm.xm_target = 4;
	xm.xm_mode = PERIPH_CAP_WIDE16; /* PERIPH_CAP_SYNC clear */
	g_async_events = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_SET_XFER_MODE, &xm);
	assert(g_async_events == 1 && (xm.xm_mode & PERIPH_CAP_SYNC) == 0);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(le16toh(pool.scb[0].scb_cmd) ==
	    (CORV_CMD_OTHER_SCSI | CORV_CMD_NO_SYNC));
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);

	/* Global sc_nosync + sc_nodiscon -> both flags OR'd and SET_XFER_MODE clamps sync */
	sc.sc_nosync = true;
	sc.sc_nodiscon = true;
	xm.xm_mode = PERIPH_CAP_SYNC | PERIPH_CAP_WIDE16;
	xm.xm_period = 25;
	xm.xm_offset = 15;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_SET_XFER_MODE, &xm);
	assert((xm.xm_mode & PERIPH_CAP_SYNC) == 0 && xm.xm_period == 0 && xm.xm_offset == 0);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(le16toh(pool.scb[0].scb_cmd) ==
	    (CORV_CMD_OTHER_SCSI | CORV_CMD_NO_SYNC | CORV_CMD_NO_DISCONNECT));
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	printf("[PASS] T19: CORV_CMD_NO_SYNC/NO_DISCONNECT flags & SET_XFER_MODE verified\n");

	/* ---- T20: pmf corv_shutdown() drains active I/O, disables BCR DMA/IRQ, offlines HBA ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.bcr = CORV_BCR_ENABLE_DMA | CORV_BCR_ENABLE_INTR;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_active_count == 1 && sc.sc_ccbs[0].ccb_armed);
	/* Queue completion so shutdown drains it cleanly before halting BCR */
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_shutdown(sc.sc_dev, 0) == true);
	assert(sc.sc_active_count == 0 && sc.sc_offline && g_hw.bcr == 0);
	assert(!sc.sc_ccbs[0].ccb_armed);
	/* Subsequent requests rejected cleanly after shutdown */
	xs.error = 0;
	g_hw.done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(g_hw.done_count == 1 && xs.error == XS_DRIVER_STUFFUP);
	printf("[PASS] T20: pmf corv_shutdown() drains I/O, disables BCR DMA/IRQ, and offlines HBA\n");

	/* ---- T21 (F1/F4): Separate vs Combined Mode + Dual-Bus ASSIGN bit 28 & Bus 1 ID ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_mca_id = CORV_MCA_ID_CORVETTE;
	sc.sc_is_corvette = true;
	sc.sc_hba_busy = true;
	g_hw.pos_target_buf = pool.pos_buf.raw;
	g_hw.auto_pos_scb_ok = true;
	memset(&pi_sim, 0, sizeof(pi_sim));
	pi_sim.pos_id = htole16(CORV_MCA_ID_CORVETTE);
	pi_sim.pos_3a = 0xfc; /* Bus 0 ID 15 (lo=7, hi bit 4=1) */
	pi_sim.pos_2 = CORV_POS2_ENABLE;
	pi_sim.int_level = 14;
	pi_sim.pos_4a = (6u << 3); /* Bus 1 ID 6 */
	pi_sim.connector_size = htole16(0x0077);
	pi_sim.num_luns = 32;
	pi_sim.num_puns = 30;
	pi_sim.num_ldns = 16;
	pi_sim.pos_4b = CORV_POS4B_SEPARATE_BUS;
	pi_sim.num_bus = htole16(1);
	g_hw.pos_resp_data = (const uint8_t *)&pi_sim;
	g_hw.pos_resp_len = sizeof(pi_sim);
	assert(corv_get_pos_info(&sc) == 0);
	assert(sc.sc_is_32bit_slot && sc.sc_separate_bus && sc.sc_nbus == 2 &&
	    sc.sc_ntargets == 16 && sc.sc_adapter_id[0] == 15 &&
	    sc.sc_adapter_id[1] == 6);
	sc.sc_hba_busy = false;
	g_hw.auto_imm_ack = true;

	/* Bus 1 own ID (6) rejected with XS_SELTIMEOUT; target 7 allowed on Bus 1 with bit 28 set */
	struct scsipi_periph p_bus1_self = { .periph_target = 6, .periph_lun = 0 };
	struct scsipi_periph p_bus1_t7 = { .periph_target = 7, .periph_lun = 2 };
	struct scsipi_xfer xs_b1 = xs;
	xs_b1.xs_periph = &p_bus1_self;
	xs_b1.error = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs_b1);
	assert(xs_b1.error == XS_SELTIMEOUT && g_hw.assign_set_count == 0);

	xs_b1.xs_periph = &p_bus1_t7;
	xs_b1.error = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs_b1);
	assert(g_hw.assign_set_count == 1);
	assert((g_hw.last_assign_cir & 0x10000000u) == 0x10000000u); /* Bit 28 = Bus 1 */
	assert(((g_hw.last_assign_cir >> 20) & 7u) == 7u);
	assert(((g_hw.last_assign_cir >> 24) & 7u) == 2u);
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);

	/* Combined Mode (pos_4b = 0x00) -> 1 channel, 8 targets, bit 27 NOT set */
	sc.sc_hba_busy = true;
	pi_sim.pos_3a = 0xec; /* Bus 0 ID 7 */
	pi_sim.pos_4b = 0x00;
	assert(corv_get_pos_info(&sc) == 0);
	assert(!sc.sc_separate_bus && sc.sc_nbus == 1 && sc.sc_ntargets == 8 &&
	    sc.sc_adapter_id[0] == 7 && sc.sc_adapter_id[1] == 7);
	sc.sc_hba_busy = false;
	printf("[PASS] T21 (F1/F4): Separate Mode (2 ch, 16 tgt, Bus 1 bit 28, id=15/6) & Combined Mode (1 ch, 8 tgt)\n");

	/* ---- T22 (F2): Corvette LRU eviction while another LDN is actively busy ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	/* Start an active I/O on LDN 0 (target 4) */
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_active_count == 1);
	/* Fill remaining 14 LDNs (1..14) and evict an idle LRU LDN while LDN 0 stays busy */
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 16; d++) {
		int t = (d % 6);
		int l = 1 + (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 1 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_ldn[0].ldn_busy && g_hw.assign_remove_count == 0 &&
	    g_hw.assign_set_count == 17);
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	printf("[PASS] T22 (F2): Corvette LRU eviction overwrites idle LDN directly under active load (0 REMOVE_ALL)\n");

	/* ---- T23 (F5): Corvette IM_ABORT racing queued SCB_OK completes in 1 IRQ (no 2s reset) ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_NOERROR && !sc.sc_ldn[0].ldn_busy);
	assert(!sc.sc_ldn[0].ldn_abort_ack_pending && !sc.sc_ccbs[0].ccb_armed);
	assert(sc.sc_reset_gen == 0);
	/* LDN 0 is immediately reusable with zero waiting for a nonexistent 0xA0 */
	mutex_enter(&sc.sc_lock);
	int immediate_reuse = corv_alloc_ldn(&sc, 0, 4, 0);
	assert(immediate_reuse == 0);
	sc.sc_ldn[0].ldn_reserved = false;
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T23 (F5): Corvette IM_ABORT racing SCB_OK releases LDN in 1 IRQ without spurious reset\n");

	/* ---- T24 (F6): HW Reset 0x3F accepted with warning; odd CDB rejected on Corvette ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.reset_bus_fault_3f = true;
	mutex_enter(&sc.sc_lock);
	assert(corv_hw_reset_raw(&sc) == 0);
	assert(g_hw.bcr == CORV_BCR_ENABLE_DMA);
	/* 0x30 must STILL be rejected for non-reset HBA polls (e.g. IMM_OK) */
	hw_push_isr(0x3f);
	assert(corv_poll_hba(&sc, 100, CORV_ISR_IMM_OK) == EIO);
	mutex_exit(&sc.sc_lock);

	/* Odd CDB length (7B) rejected with XS_DRIVER_STUFFUP on Corvette */
	struct scsipi_xfer xs_odd = xs;
	xs_odd.cmdlen = 7;
	xs_odd.error = 0;
	g_hw.done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_odd);
	assert(g_hw.done_count == 1 && xs_odd.error == XS_DRIVER_STUFFUP &&
	    g_hw.assign_set_count == 0);
	printf("[PASS] T24 (F6): HW Reset 0x3F accepted (non-reset 0x3F rejected); odd CDB rejected cleanly\n");

	/* ---- T25 (Tier 1): TSB error classification & physical fault / trace / errlog logging ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_debug = false; /* Faults MUST log even when sc_debug == false */
	g_hw.auto_imm_ack = true;

	/* 1. cmd_error=0x21 (watchdog timeout) -> XS_TIMEOUT + trace + [flash errlog] */
	xs.error = 0;
	xs.status = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_status = SCSI_CHECK; /* Must NOT override watchdog timeout */
	pool.tsb[0].tsb_dev_error = 0x00;
	pool.tsb[0].tsb_cmd_error = CORV_CMD_ERR_TIMEOUT;
	pool.tsb[0].tsb_retry_count = htole16(CORV_TSB_FLAG_ERR_LOG);
	pool.tsb[0].tsb_reserved2 = htole16(0x1234);
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.status == SCSI_OK && xs.error == XS_TIMEOUT);
	assert(strstr(g_hw.last_err_msg, "watchdog timeout") != NULL);
	assert(strstr(g_hw.last_err_msg, "trace=0x1234") != NULL);
	assert(strstr(g_hw.last_err_msg, "[flash errlog]") != NULL);

	/* 2. dev_error=0x01 (SCSI bus reset) -> XS_RESET */
	xs.error = 0;
	xs.status = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_status = SCSI_CHECK;
	pool.tsb[0].tsb_dev_error = CORV_DEV_ERR_BUS_RESET;
	pool.tsb[0].tsb_cmd_error = 0x00;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.status == SCSI_OK && xs.error == XS_RESET);

	/* 3. dev_error=0x04 (Bus 0 termination power fault) + errlog */
	g_hw.last_err_msg[0] = '\0';
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_error = CORV_DEV_ERR_TERM0;
	pool.tsb[0].tsb_retry_count = htole16(CORV_TSB_FLAG_ERR_LOG);
	pool.tsb[0].tsb_reserved2 = htole16(0xabcd);
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_DRIVER_STUFFUP);
	assert(strstr(g_hw.last_err_msg, "Bus 0 termination power fault") != NULL);
	assert(strstr(g_hw.last_err_msg, "trace=0xabcd") != NULL);
	assert(strstr(g_hw.last_err_msg, "[flash errlog]") != NULL);

	/* 4. dev_error=0x06 (Bus 0 differential sense fault) without errlog */
	g_hw.last_err_msg[0] = '\0';
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_error = CORV_DEV_ERR_DIFF0;
	pool.tsb[0].tsb_retry_count = 0;
	pool.tsb[0].tsb_reserved2 = htole16(0x0042);
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_DRIVER_STUFFUP);
	assert(strstr(g_hw.last_err_msg, "Bus 0 differential sense fault") != NULL);
	assert(strstr(g_hw.last_err_msg, "trace=0x0042") != NULL);
	assert(strstr(g_hw.last_err_msg, "[flash errlog]") == NULL);

	/* 5. dev_error=0x02 (SCSI bus parity error) + errlog */
	g_hw.last_err_msg[0] = '\0';
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_error = CORV_DEV_ERR_PARITY;
	pool.tsb[0].tsb_retry_count = htole16(CORV_TSB_FLAG_ERR_LOG);
	pool.tsb[0].tsb_reserved2 = htole16(0x7788);
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_DRIVER_STUFFUP);
	assert(strstr(g_hw.last_err_msg, "SCSI bus parity error") != NULL);
	assert(strstr(g_hw.last_err_msg, "trace=0x7788") != NULL);
	assert(strstr(g_hw.last_err_msg, "[flash errlog]") != NULL);
	printf("[PASS] T25 (Tier 1): TSB cmd_err=0x21->XS_TIMEOUT, dev_err=0x01->XS_RESET & physical fault/trace/errlog\n");

	/* ---- T26 (Tier 1): 4-tier escalation: ABORT timeout -> Device Reset recovers single LDN ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	struct scsipi_periph periph5 = { .periph_target = 5, .periph_lun = 0 };
	struct scsipi_xfer xs_t4 = xs, xs_t5 = xs;
	xs_t4.xs_periph = &periph;
	xs_t4.error = 0;
	xs_t5.xs_periph = &periph5;
	xs_t5.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t4);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t5);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy && sc.sc_active_count == 2);

	/* Phase 1: ABORT on LDN 0 */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(g_hw.abort_cmd_count == 1 && g_hw.dev_reset_cmd_count == 0);
	assert((sc.sc_ccbs[0].ccb_flags & CORV_CCB_ABORTING) != 0);
	assert((sc.sc_ccbs[0].ccb_flags & CORV_CCB_DEV_RESETTING) == 0);
	assert(sc.sc_ccbs[0].ccb_armed && sc.sc_reset_gen == 0);

	/* Phase 2: ABORT timed out -> surgical Device Reset (0x0400 on LDN 0) */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(g_hw.dev_reset_cmd_count == 1 && g_hw.soft_reset_cmd_count == 0 &&
	    g_hw.hw_reset_count == 0 && sc.sc_reset_gen == 0);
	assert((sc.sc_ccbs[0].ccb_flags & CORV_CCB_DEV_RESETTING) != 0);
	assert(sc.sc_ccbs[0].ccb_armed && sc.sc_ldn[1].ldn_busy);

	/* Device Reset succeeds (0xA0 on LDN 0): frees ONLY LDN 0, leaves LDN 1 untouched! */
	hw_push_isr(CORV_ISR_IMM_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[0].ldn_busy && xs_t4.error == XS_TIMEOUT && !ccb_maps[0].loaded);
	assert(sc.sc_ldn[1].ldn_busy && ccb_maps[1].loaded && sc.sc_active_count == 1);

	/* LDN 1 finishes normally */
	hw_push_isr(CORV_ISR_SCB_OK | 1);
	assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[1].ldn_busy && xs_t5.error == XS_NOERROR && sc.sc_active_count == 0);
	printf("[PASS] T26 (Tier 1): ABORT timeout -> Device Reset (0x0400 on ldn) recovers single LDN, preserves peer\n");

	/* ---- T27 (Tier 1): ABORT + Device Reset timeout -> Soft Adapter Reset (0xAF) avoids BCR HW reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.auto_soft_reset_ack = true;
	xs_t4 = xs;
	xs_t4.xs_periph = &periph;
	xs_t4.error = 0;
	xs_t5 = xs;
	xs_t5.xs_periph = &periph5;
	xs_t5.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t4);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t5);
	assert(sc.sc_active_count == 2);

	/* Phase 1 (ABORT) -> Phase 2 (Device Reset) -> Phase 3 (Soft Adapter Reset -> 0xAF) */
	corv_timeout(&sc.sc_ccbs[0]);
	corv_timeout(&sc.sc_ccbs[0]);
	corv_timeout(&sc.sc_ccbs[0]);
	assert(g_hw.abort_cmd_count == 1 && g_hw.dev_reset_cmd_count == 1 &&
	    g_hw.soft_reset_cmd_count == 1);
	assert(g_hw.hw_reset_count == 0); /* NEVER triggered BCR bit 7 HW reset! */
	assert(!sc.sc_offline && sc.sc_reset_gen == 1 && sc.sc_active_count == 0);
	assert(g_hw.assign_remove_count == 1);
	assert(xs_t4.error == XS_TIMEOUT && xs_t5.error == XS_RESET);
	assert(!ccb_maps[0].loaded && !ccb_maps[1].loaded);
	printf("[PASS] T27 (Tier 1): ABORT + Device Reset timeout -> Soft Adapter Reset (0xAF) without BCR HW reset\n");

	/* ---- T28 (Tier 1): corv_set_nosync_locked() issues FEATURE CONTROL (0x040C) with valid ext_rate ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_mca_id = CORV_MCA_ID_CORVETTE;
	sc.sc_is_corvette = true;
	g_hw.pos_target_buf = pool.pos_buf.raw;
	g_hw.auto_pos_scb_ok = true;
	g_hw.auto_feat_ctrl_ack = true;
	memset(&pi_sim, 0, sizeof(pi_sim));
	pi_sim.pos_id = htole16(CORV_MCA_ID_CORVETTE);
	pi_sim.pos_3a = 0xec;
	pi_sim.pos_2 = CORV_POS2_ENABLE;
	pi_sim.int_level = 14;
	pi_sim.pos_4a = 0x38;
	pi_sim.connector_size = htole16(0x0077);
	pi_sim.num_luns = 32;
	pi_sim.num_puns = 30;
	pi_sim.num_ldns = 16;
	pi_sim.pos_4b = CORV_POS4B_SEPARATE_BUS; /* Fast Ext (0x04) disabled -> rate 3 */
	pi_sim.num_bus = htole16(1);
	g_hw.pos_resp_data = (const uint8_t *)&pi_sim;
	g_hw.pos_resp_len = sizeof(pi_sim);

	sc.sc_hba_busy = true;
	assert(corv_get_pos_info(&sc) == 0);
	sc.sc_hba_busy = false;
	assert(sc.sc_ext_rate == 3);

	mutex_enter(&sc.sc_lock);
	assert(corv_set_nosync_locked(&sc, true) == 0);
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_nosync && !sc.sc_hba_busy && g_hw.feat_ctrl_cmd_count == 1);
	assert(g_hw.last_feat_ctrl_cir ==
	    (CORV_IMM_FEATURE_CTRL | (45u << 16) | (3u << 29)));

	/* Now enable CORV_POS7_FAST_EXT (0x04) -> ext_rate = 0 */
	pi_sim.pos_4b = CORV_POS4B_SEPARATE_BUS | CORV_POS7_FAST_EXT;
	sc.sc_hba_busy = true;
	assert(corv_get_pos_info(&sc) == 0);
	sc.sc_hba_busy = false;
	assert(sc.sc_ext_rate == 0);

	mutex_enter(&sc.sc_lock);
	assert(corv_set_nosync_locked(&sc, false) == 0);
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_nosync && !sc.sc_hba_busy && g_hw.feat_ctrl_cmd_count == 2);
	assert(g_hw.last_feat_ctrl_cir ==
	    (CORV_IMM_FEATURE_CTRL | (45u << 16) | (0u << 29)));
	printf("[PASS] T28 (Tier 1): corv_set_nosync_locked() issues FEATURE CONTROL (0x040C) with ext_rate 3 & 0\n");

	/* ---- T29 (Tier 2): All 9 sc_stats hardware health counters ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.auto_imm_ack = true;
	g_hw.auto_soft_reset_ack = true;

	/* 1. dma_retries: CORV_ISR_SCB_RETRY (0x50) */
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	hw_push_isr(CORV_ISR_SCB_RETRY | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_NOERROR && sc.sc_stats.dma_retries == 1);

	/* 2. dma_errors: CORV_ISR_HW_FAIL (0x70), DMA_0 (0x20), DMA_2 (0x22) */
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	hw_push_isr(CORV_ISR_HW_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_stats.dma_errors == 1);

	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_cmd_error = CORV_CMD_ERR_DMA_0;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_stats.dma_errors == 2);

	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_cmd_error = CORV_CMD_ERR_DMA_2;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_stats.dma_errors == 3);

	/* 3. scsi_parity: dev_error == CORV_DEV_ERR_PARITY (0x02) */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_dev_error = CORV_DEV_ERR_PARITY;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_stats.scsi_parity == 1);

	/* 4. fw_timeouts: cmd_error == CORV_CMD_ERR_TIMEOUT (0x21) */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	pool.tsb[0].tsb_cmd_error = CORV_CMD_ERR_TIMEOUT;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_stats.fw_timeouts == 1);

	/* 5. ldn_evictions: fill 15 LDNs then evict 2 idle LDNs */
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 16; d++) {
		int t = (d % 6);
		int l = 1 + (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 0 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	/* LDN 0 was already mapped (target 4, lun 0), so 14 new fills + 2 evictions */
	assert(sc.sc_stats.ldn_evictions == 2);

	/* 6-8. aborts, dev_resets, soft_resets via async timeout escalation */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	int active_ldn = -1;
	for (int k = 0; k < CORV_LDN_MAX; k++) {
		if (sc.sc_ldn[k].ldn_busy)
			active_ldn = k;
	}
	assert(active_ldn >= 0);
	corv_timeout(&sc.sc_ccbs[active_ldn]); /* ABORT */
	assert(sc.sc_stats.aborts == 1 && sc.sc_stats.dev_resets == 0);
	corv_timeout(&sc.sc_ccbs[active_ldn]); /* Device Reset */
	assert(sc.sc_stats.dev_resets == 1 && sc.sc_stats.soft_resets == 0);
	corv_timeout(&sc.sc_ccbs[active_ldn]); /* Soft Adapter Reset -> 0xAF */
	assert(sc.sc_stats.soft_resets == 1 && sc.sc_stats.hw_resets == 0);

	/* 9. hw_resets: soft reset fails -> escalates to corv_hw_reset_raw() */
	g_hw.auto_soft_reset_ack = false;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	corv_timeout(&sc.sc_ccbs[0]); /* ABORT */
	corv_timeout(&sc.sc_ccbs[0]); /* Device Reset */
	corv_timeout(&sc.sc_ccbs[0]); /* Soft reset times out -> HW reset */
	assert(sc.sc_stats.aborts == 2 && sc.sc_stats.dev_resets == 2 &&
	    sc.sc_stats.soft_resets == 1 && sc.sc_stats.hw_resets == 1);
	printf("[PASS] T29 (Tier 2): All 9 sc_stats hardware health counters verified\n");

	/* ---- T30 (Tier 2): GET_POS_INFO rev, pacing, pos4b, VPD1 & 1-line banner ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_mca_id = CORV_MCA_ID_CORVETTE;
	sc.sc_is_corvette = true;
	sc.sc_debug = false; /* Banner & VPD MUST print even when sc_debug == false */
	sc.sc_hba_busy = true;

	uint8_t pos_raw[CORV_POS_INFO_LEN_FW];
	memset(pos_raw, 0xff, sizeof(pos_raw));
	struct corv_pos_info pi_vpd;
	memset(&pi_vpd, 0, sizeof(pi_vpd));
	pi_vpd.pos_id = htole16(CORV_MCA_ID_CORVETTE);
	pi_vpd.pos_3a = 0xec;
	pi_vpd.pos_2 = CORV_POS2_ENABLE;
	pi_vpd.int_level = 14;
	pi_vpd.pos_4a = 0x38;
	pi_vpd.connector_size = htole16(0x0077);
	pi_vpd.num_luns = 32;
	pi_vpd.num_puns = 30;
	pi_vpd.pacing_factor = 0x32; /* 50% */
	pi_vpd.num_ldns = 16;
	pi_vpd.pos_4b = CORV_POS4B_SEPARATE_BUS | CORV_POS7_FAST_EXT |
	    CORV_POS7_WIDE_EXT_DIS | CORV_POS7_DISCON_DIS |
	    CORV_POS4B_NOPARITY;
	pi_vpd.num_bus = htole16(1);
	memcpy(pos_raw, &pi_vpd, sizeof(pi_vpd));
	/* Embed VPD1 with leading/interior/trailing non-printable/0x00/0xff runs */
	static const uint8_t vpd_blob[] =
	    "\x00\xff" "  VPD1" "\x00\x00" "IBM" "\xff\xff" "CORVETTE   REV77  " "\x00\xff";
	memcpy(pos_raw + 0x20, vpd_blob, sizeof(vpd_blob) - 1);

	g_hw.pos_target_buf = pool.pos_buf.raw;
	g_hw.pos_resp_data = pos_raw;
	g_hw.pos_resp_len = sizeof(pos_raw);
	g_hw.auto_pos_scb_ok = true;

	assert(corv_get_pos_info(&sc) == 0);
	assert(sc.sc_fw_rev == 0x077);
	assert(sc.sc_pacing == 50);
	assert(sc.sc_pos4b == pi_vpd.pos_4b);
	assert(strcmp(sc.sc_vpd, "VPD1 IBM CORVETTE REV77") == 0);
	assert(strstr(g_hw.normal_msgs, "rev 0x077") != NULL);
	assert(strstr(g_hw.normal_msgs, "separate bus") != NULL);
	assert(strstr(g_hw.normal_msgs, "int:wide ext:narrow") != NULL);
	assert(strstr(g_hw.normal_msgs, "ext-fast-10MB/s") != NULL);
	assert(strstr(g_hw.normal_msgs, "nodiscon") != NULL);
	assert(strstr(g_hw.normal_msgs, "noparity") != NULL);
	assert(strstr(g_hw.normal_msgs, "pacing 50%") != NULL);
	assert(strstr(g_hw.normal_msgs, "VPD: VPD1 IBM CORVETTE REV77") != NULL);

	/* Out-of-range pacing -> 100%, Combined mode, and <4 printable VPD chars -> empty */
	g_hw.normal_msgs[0] = '\0';
	g_hw.normal_msg_count = 0;
	memset(pos_raw + 0x20, 0xff, sizeof(pos_raw) - 0x20);
	pos_raw[0x20] = 'A';
	pos_raw[0x21] = 'B';
	pos_raw[0x25] = 'C'; /* Only 3 printable chars -> must be ignored */
	pi_vpd.pacing_factor = 0x05; /* Below 0x19 -> default 100% */
	pi_vpd.pos_4b = 0x00; /* Combined, int:wide ext:wide ext-5MB/s */
	memcpy(pos_raw, &pi_vpd, sizeof(pi_vpd));
	assert(corv_get_pos_info(&sc) == 0);
	assert(sc.sc_pacing == 100 && sc.sc_pos4b == 0x00 && sc.sc_vpd[0] == '\0');
	assert(strstr(g_hw.normal_msgs, "combined bus") != NULL);
	assert(strstr(g_hw.normal_msgs, "int:wide ext:wide ext-5MB/s") != NULL);
	assert(strstr(g_hw.normal_msgs, "pacing 100%") != NULL);
	assert(strstr(g_hw.normal_msgs, "VPD:") == NULL);
	sc.sc_hba_busy = false;
	printf("[PASS] T30 (Tier 2): GET_POS_INFO rev/pacing/pos4b/VPD1 decoding & attach banner verified\n");

	/* ---- T31 (Tier 2): SCB 0x07 HBA TSB readback on 0xEF ASSIGN / FEATURE_CTRL under sc_debug ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_hba_busy = true;
	g_hw.fail_assign_set_ef = true;
	g_hw.fail_feat_ctrl_ef = true;
	g_hw.auto_get_complete_ok = true;
	g_hw.hba_scb_raw = (const uint8_t *)&pool.scb[CORV_LDN_HBA];
	g_hw.hba_tsb_target = (uint8_t *)&pool.tsb[CORV_LDN_HBA];

	struct corv_tsb sim_hba_tsb;
	memset(&sim_hba_tsb, 0, sizeof(sim_hba_tsb));
	sim_hba_tsb.tsb_end_status = htole16(0x0010);
	sim_hba_tsb.tsb_dev_error = 0x00;
	sim_hba_tsb.tsb_cmd_error = 0x09;
	sim_hba_tsb.tsb_reserved2 = htole16(0x8104);
	g_hw.hba_tsb_resp = (const uint8_t *)&sim_hba_tsb;
	g_hw.hba_tsb_resp_len = sizeof(sim_hba_tsb);

	/* sc_debug == false: EIO returned, NO SCB 0x07 issued */
	sc.sc_debug = false;
	mutex_enter(&sc.sc_lock);
	assert(corv_assign_ldn(&sc, 0, 0, 7, 0, CORV_ASSIGN_SET) == EIO);
	mutex_exit(&sc.sc_lock);
	assert(g_hw.get_complete_count == 0 && g_hw.verbose_msg_count == 0);

	/* sc_debug == true: EIO preserved, SCB 0x07 issued & verbose log printed */
	sc.sc_debug = true;
	mutex_enter(&sc.sc_lock);
	assert(corv_assign_ldn(&sc, 0, 0, 7, 0, CORV_ASSIGN_SET) == EIO);
	mutex_exit(&sc.sc_lock);
	assert(g_hw.get_complete_count == 1 && g_hw.verbose_msg_count == 1);
	assert(le16toh(pool.scb[CORV_LDN_HBA].scb_cmd) == CORV_CMD_GET_COMPLETE);
	assert(le16toh(pool.scb[CORV_LDN_HBA].scb_enable) == CORV_ENA_READ_CTRL);
	assert(le32toh(pool.scb[CORV_LDN_HBA].scb_buf_len) == sizeof(struct corv_tsb));
	assert(strstr(g_hw.last_verbose_msg, "cmd_err=0x09") != NULL);
	assert(strstr(g_hw.last_verbose_msg, "dev_err=0x00") != NULL);
	assert(strstr(g_hw.last_verbose_msg, "end=0x0010") != NULL);
	assert(strstr(g_hw.last_verbose_msg, "trace=0x8104") != NULL);

	/* FEATURE_CTRL rejection (0xEF) under sc_debug also triggers SCB 0x07 readback */
	sim_hba_tsb.tsb_cmd_error = 0x01;
	sim_hba_tsb.tsb_reserved2 = htole16(0x8106);
	g_hw.last_verbose_msg[0] = '\0';
	mutex_enter(&sc.sc_lock);
	assert(corv_feature_control_locked(&sc, CORV_LDN_HBA, 45, 0) == EIO);
	mutex_exit(&sc.sc_lock);
	assert(g_hw.get_complete_count == 2 && g_hw.verbose_msg_count == 2);
	assert(strstr(g_hw.last_verbose_msg, "cmd_err=0x01") != NULL);
	assert(strstr(g_hw.last_verbose_msg, "trace=0x8106") != NULL);
	sc.sc_hba_busy = false;
	printf("[PASS] T31 (Tier 2): SCB 0x07 HBA TSB readback on 0xEF ASSIGN & FEATURE_CTRL under sc_debug\n");

	/* ---- T32 (Tier 3): corv_set_pacing_locked & corv_set_fw_timeout_locked ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_pacing = 100;
	sc.sc_fw_timeout = CORV_FEAT_DEFAULT_TIMEOUT;
	sc.sc_ext_rate = 3;
	g_hw.auto_dma_pacing_ack = true;
	g_hw.auto_feat_ctrl_ack = true;
	g_hw.auto_get_complete_ok = true;
	g_hw.hba_scb_raw = (const uint8_t *)&pool.scb[CORV_LDN_HBA];
	g_hw.hba_tsb_target = (uint8_t *)&pool.tsb[CORV_LDN_HBA];
	g_hw.hba_tsb_resp = (const uint8_t *)&sim_hba_tsb;
	g_hw.hba_tsb_resp_len = sizeof(sim_hba_tsb);

	/* Pacing range & state guards */
	mutex_enter(&sc.sc_lock);
	assert(corv_set_pacing_locked(&sc, 24) == EINVAL);
	assert(corv_set_pacing_locked(&sc, 101) == EINVAL);
	assert(corv_set_pacing_locked(&sc, -1) == EINVAL);
	assert(g_hw.dma_pacing_cmd_count == 0 && sc.sc_pacing == 100);

	sc.sc_offline = true;
	assert(corv_set_pacing_locked(&sc, 50) == EIO);
	sc.sc_offline = false;
	sc.sc_resetting = true;
	assert(corv_set_pacing_locked(&sc, 50) == EIO);
	sc.sc_resetting = false;
	sc.sc_hba_busy = true;
	assert(corv_set_pacing_locked(&sc, 50) == EBUSY);
	sc.sc_hba_busy = false;

	/* Valid pacing updates (50, 25, 100) */
	assert(corv_set_pacing_locked(&sc, 50) == 0);
	assert(sc.sc_pacing == 50 && !sc.sc_hba_busy);
	assert(g_hw.dma_pacing_cmd_count == 1 &&
	    g_hw.last_dma_pacing_cir == (CORV_IMM_DMA_PACING | (50u << 16)));
	assert(corv_set_pacing_locked(&sc, 25) == 0 && sc.sc_pacing == 25);
	assert(corv_set_pacing_locked(&sc, 100) == 0 && sc.sc_pacing == 100);

	/* Pacing rejection (0xEF) preserves old sc_pacing & triggers SCB 0x07 under sc_debug */
	sim_hba_tsb.tsb_cmd_error = 0x01;
	sim_hba_tsb.tsb_reserved2 = htole16(0x8107);
	g_hw.fail_dma_pacing_ef = true;
	sc.sc_debug = true;
	g_hw.last_verbose_msg[0] = '\0';
	assert(corv_set_pacing_locked(&sc, 60) == EIO);
	assert(sc.sc_pacing == 100 && !sc.sc_hba_busy);
	assert(g_hw.get_complete_count == 1);
	assert(strstr(g_hw.last_verbose_msg, "DMA_PACING") != NULL);
	assert(strstr(g_hw.last_verbose_msg, "cmd_err=0x01") != NULL);
	g_hw.fail_dma_pacing_ef = false;

	/* fw_timeout range & state guards */
	assert(corv_set_fw_timeout_locked(&sc, -1) == EINVAL);
	assert(corv_set_fw_timeout_locked(&sc, CORV_FEAT_TIMEOUT_MASK + 1) == EINVAL);
	assert(g_hw.feat_ctrl_cmd_count == 0 &&
	    sc.sc_fw_timeout == CORV_FEAT_DEFAULT_TIMEOUT);

	sc.sc_offline = true;
	assert(corv_set_fw_timeout_locked(&sc, 120) == EIO);
	sc.sc_offline = false;
	sc.sc_resetting = true;
	assert(corv_set_fw_timeout_locked(&sc, 120) == EIO);
	sc.sc_resetting = false;
	sc.sc_hba_busy = true;
	assert(corv_set_fw_timeout_locked(&sc, 120) == EBUSY);
	sc.sc_hba_busy = false;

	/* Valid fw_timeout updates (120, 0, 8191) */
	assert(corv_set_fw_timeout_locked(&sc, 120) == 0);
	assert(sc.sc_fw_timeout == 120 && !sc.sc_hba_busy);
	assert(g_hw.feat_ctrl_cmd_count == 1 &&
	    g_hw.last_feat_ctrl_cir ==
	    (CORV_IMM_FEATURE_CTRL | (120u << 16) | (3u << 29)));
	assert(corv_set_fw_timeout_locked(&sc, 0) == 0 && sc.sc_fw_timeout == 0);
	assert(corv_set_fw_timeout_locked(&sc, CORV_FEAT_TIMEOUT_MASK) == 0 &&
	    sc.sc_fw_timeout == CORV_FEAT_TIMEOUT_MASK);

	/* fw_timeout rejection (0xEF) preserves old sc_fw_timeout */
	g_hw.fail_feat_ctrl_ef = true;
	assert(corv_set_fw_timeout_locked(&sc, 60) == EIO);
	assert(sc.sc_fw_timeout == CORV_FEAT_TIMEOUT_MASK && !sc.sc_hba_busy);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T32 (Tier 3): corv_set_pacing_locked & corv_set_fw_timeout_locked range guards + commands\n");

	/* ---- T33 (Tier 3): corv_audit_ldn_map_locked (SCB 0x2A) parity & drift detection ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	g_hw.hba_scb_raw = (const uint8_t *)&pool.scb[CORV_LDN_HBA];
	g_hw.ldn_map_target = pool.ldn_map;
	g_hw.auto_get_ldn_map_ok = true;

	uint16_t hw_map[CORV_LDN_MAX + 1];
	memset(hw_map, 0, sizeof(hw_map));
	hw_map[CORV_LDN_HBA] = htole16(CORV_LDNMAP_ASSIGNED | 0x00f0u | 7u);
	g_hw.ldn_map_resp = hw_map;

	int mismatches = -1;
	mutex_enter(&sc.sc_lock);
	/* Spock (non-Corvette) returns EOPNOTSUPP */
	sc.sc_is_corvette = false;
	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == EOPNOTSUPP);
	sc.sc_is_corvette = true;

	/* State guards */
	sc.sc_offline = true;
	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == EIO);
	sc.sc_offline = false;
	sc.sc_resetting = true;
	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == EIO);
	sc.sc_resetting = false;
	sc.sc_hba_busy = true;
	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == EBUSY);
	sc.sc_hba_busy = false;

	/* Populate driver LDNs across Bus 0 & Bus 1 (Wide & non-zero LUN) + matching hw_map */
	sc.sc_ldn[0].ldn_mapped = true;
	sc.sc_ldn[0].ldn_bus = 0;
	sc.sc_ldn[0].ldn_target = 4;
	sc.sc_ldn[0].ldn_lun = 0;
	hw_map[0] = htole16(CORV_LDNMAP_ASSIGNED | (0u << 4) | 4u);

	sc.sc_ldn[1].ldn_mapped = true;
	sc.sc_ldn[1].ldn_bus = 0;
	sc.sc_ldn[1].ldn_target = 11;
	sc.sc_ldn[1].ldn_lun = 3;
	hw_map[1] = htole16(CORV_LDNMAP_ASSIGNED | (3u << 4) | 11u);

	sc.sc_ldn[2].ldn_mapped = true;
	sc.sc_ldn[2].ldn_bus = 1;
	sc.sc_ldn[2].ldn_target = 12;
	sc.sc_ldn[2].ldn_lun = 5;
	hw_map[2] = htole16(CORV_LDNMAP_ASSIGNED | CORV_LDNMAP_BUS1 | (5u << 4) | 12u);

	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == 0);
	assert(mismatches == 0 && !sc.sc_hba_busy && g_hw.get_ldn_map_count == 1);
	assert(g_hw.err_msg_count == 0);
	assert(le16toh(pool.scb[CORV_LDN_HBA].scb_cmd) == CORV_CMD_GET_LDN_MAP);
	assert(le16toh(pool.scb[CORV_LDN_HBA].scb_enable) == CORV_ENA_READ_CTRL);
	assert(le32toh(pool.scb[CORV_LDN_HBA].scb_buf_len) == 32u);

	/* Inject 6 distinct drift conditions:
	 *  - LDN 0: wrong PUN (5 instead of 4)
	 *  - LDN 1: TARGET mode bit (0x4000) set
	 *  - LDN 2: wrong BUS (0 instead of 1)
	 *  - LDN 3: driver mapped, HW ASSIGNED bit cleared
	 *  - LDN 4: driver mapped, wrong LUN
	 *  - LDN 5: driver unmapped, HW non-zero
	 */
	sc.sc_ldn[3].ldn_mapped = true;
	sc.sc_ldn[3].ldn_bus = 0;
	sc.sc_ldn[3].ldn_target = 2;
	sc.sc_ldn[3].ldn_lun = 1;
	sc.sc_ldn[4].ldn_mapped = true;
	sc.sc_ldn[4].ldn_bus = 1;
	sc.sc_ldn[4].ldn_target = 6;
	sc.sc_ldn[4].ldn_lun = 2;

	hw_map[0] = htole16(CORV_LDNMAP_ASSIGNED | 5u);
	hw_map[1] = htole16(CORV_LDNMAP_ASSIGNED | CORV_LDNMAP_TARGET | (3u << 4) | 11u);
	hw_map[2] = htole16(CORV_LDNMAP_ASSIGNED | (5u << 4) | 12u);
	hw_map[3] = htole16((1u << 4) | 2u); /* missing ASSIGNED */
	hw_map[4] = htole16(CORV_LDNMAP_ASSIGNED | CORV_LDNMAP_BUS1 | (4u << 4) | 6u); /* wrong LUN */
	hw_map[5] = htole16(CORV_LDNMAP_ASSIGNED | 1u); /* unmapped in driver */

	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == 0);
	assert(mismatches == 6 && g_hw.err_msg_count == 6 && !sc.sc_hba_busy);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T33 (Tier 3): corv_audit_ldn_map_locked (SCB 0x2A) 0-mismatch parity & 6-way drift detection\n");

	/* ---- T34 (C1): Post-submission ETIMEDOUT on all 5 Tier 1-3 HBA commands triggers HBA reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	g_hw.hba_scb_raw = (const uint8_t *)&pool.scb[CORV_LDN_HBA];
	mutex_enter(&sc.sc_lock);

	/* 1. DMA_PACING (0x040D) timeout -> resets HBA, restores sc_pacing */
	g_hw.auto_dma_pacing_ack = false;
	assert(corv_set_pacing_locked(&sc, 50) == ETIMEDOUT);
	assert(sc.sc_reset_gen == 1 && !sc.sc_offline && !sc.sc_hba_busy &&
	    sc.sc_pacing == 100);

	/* 2. FEATURE_CTRL fw_timeout (0x040C) timeout -> resets HBA */
	g_hw.auto_feat_ctrl_ack = false;
	assert(corv_set_fw_timeout_locked(&sc, 120) == ETIMEDOUT);
	assert(sc.sc_reset_gen == 2 && !sc.sc_offline && !sc.sc_hba_busy &&
	    sc.sc_fw_timeout == CORV_FEAT_DEFAULT_TIMEOUT);

	/* 3. FEATURE_CTRL nosync (0x040C) timeout -> resets HBA, leaves sc_nosync unchanged */
	assert(!sc.sc_nosync);
	assert(corv_set_nosync_locked(&sc, true) == ETIMEDOUT);
	assert(sc.sc_reset_gen == 3 && !sc.sc_offline && !sc.sc_hba_busy &&
	    !sc.sc_nosync);

	/* 4. GET_LDN_MAP (0x1C2A) timeout -> resets HBA so control-pool DMA is quiesced */
	g_hw.auto_get_ldn_map_ok = false;
	assert(corv_audit_ldn_map_locked(&sc, &mismatches) == ETIMEDOUT);
	assert(sc.sc_reset_gen == 4 && !sc.sc_offline && !sc.sc_hba_busy);

	/* 5. GET_COMPLETE (0x1C07) timeout inside rejected ASSIGN under sc_debug -> propagates ETIMEDOUT & resets */
	sc.sc_debug = true;
	g_hw.fail_assign_set_ef = true;
	g_hw.auto_get_complete_ok = false;
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == -1);
	assert(sc.sc_reset_gen == 5 && !sc.sc_offline && !sc.sc_hba_busy);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T34 (C1): Post-submission timeouts on all 5 Tier 1-3 HBA commands reset HBA cleanly\n");

	/* ---- T35 (H2b): nosync busy/error preservation & SET_XFER_MODE deferred sync clear ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	g_hw.auto_feat_ctrl_ack = true;
	mutex_enter(&sc.sc_lock);
	sc.sc_hba_busy = true;
	assert(corv_set_nosync_locked(&sc, true) == EBUSY && !sc.sc_nosync);
	sc.sc_hba_busy = false;
	g_hw.fail_feat_ctrl_ef = true;
	assert(corv_set_nosync_locked(&sc, true) == EIO && !sc.sc_nosync);
	g_hw.fail_feat_ctrl_ef = false;
	mutex_exit(&sc.sc_lock);

	/* SET_XFER_MODE while sc_hba_busy defers 0x040C via sc_sync_clear_pending, drained on next request */
	g_hw.feat_ctrl_cmd_count = 0;
	sc.sc_hba_busy = true;
	memset(&xm, 0, sizeof(xm));
	xm.xm_target = 4;
	xm.xm_mode = PERIPH_CAP_WIDE16; /* async */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_SET_XFER_MODE, &xm);
	assert(sc.sc_sync_clear_pending && g_hw.feat_ctrl_cmd_count == 0);
	sc.sc_hba_busy = false;
	xs.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(!sc.sc_sync_clear_pending && g_hw.feat_ctrl_cmd_count == 1);
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	printf("[PASS] T35 (H2b): nosync rejects busy/EIO without mutating state; SET_XFER_MODE sync-clear verified\n");

	/* ---- T36 (H3): Populated CMD_FAIL racing IM_ABORT preserves SCSI_CHECK; Spock skips Phase 2 Device Reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	xs_t4 = xs; xs_t4.xs_periph = &periph; xs_t4.error = 0;
	xs_t5 = xs; xs_t5.xs_periph = &periph5; xs_t5.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t4); /* LDN 0 peer */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t5); /* LDN 1 aborting */
	sc.sc_ccbs[1].ccb_flags |= CORV_CCB_ABORTING;
	pool.tsb[1].tsb_dev_status = SCSI_CHECK;
	pool.tsb[1].tsb_residual = htole32(512);
	pool.tsb[1].tsb_last_scb_addr = htole32(0x100);
	hw_push_isr(CORV_ISR_CMD_FAIL | 1);
	assert(corv_intr(&sc) == 1);
	assert(xs_t5.error == XS_BUSY && xs_t5.status == SCSI_CHECK);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_reset_gen == 0); /* Peer untouched! */
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);

	/* Unpopulated 0xC0 (all-zero TSB = IM_ABORT bus failure) STILL escalates to reset */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t5);
	int b_ldn = sc.sc_ldn[0].ldn_busy ? 0 : 1;
	sc.sc_ccbs[b_ldn].ccb_flags |= CORV_CCB_ABORTING;
	g_hw.auto_soft_reset_ack = true;
	hw_push_isr((uint8_t)(CORV_ISR_CMD_FAIL | b_ldn));
	assert(corv_intr(&sc) == 1);
	assert(sc.sc_reset_gen == 1);

	/* Spock (!sc_is_corvette): Phase 1 ABORT timeout escalates straight to HW reset (0 dev_resets) */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false;
	g_hw.auto_imm_ack = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	corv_timeout(&sc.sc_ccbs[0]); /* Phase 1: ABORT */
	corv_timeout(&sc.sc_ccbs[0]); /* Escalates directly to HW reset (skips Device Reset!) */
	assert(g_hw.abort_cmd_count == 1 && g_hw.dev_reset_cmd_count == 0 &&
	    g_hw.hw_reset_count == 1 && sc.sc_reset_gen == 1);
	printf("[PASS] T36 (H3): Populated CMD_FAIL during abort delivers SCSI_CHECK; Spock skips Phase 2 dev reset\n");

	/* ---- T37 (H2a/M1/M2): Post-reset pacing/timeout restore, BSR 0xFF ISR guard, undrained shutdown reset ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_pacing = 50;
	sc.sc_fw_timeout = 180;
	g_hw.auto_imm_ack = true;
	g_hw.auto_dma_pacing_ack = true;
	g_hw.auto_feat_ctrl_ack = true;
	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, CORV_LDN_HBA);
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_offline && sc.sc_pacing == 50 && sc.sc_fw_timeout == 180);
	assert(g_hw.dma_pacing_cmd_count == 1 &&
	    g_hw.last_dma_pacing_cir == (CORV_IMM_DMA_PACING | (50u << 16)));
	assert(g_hw.feat_ctrl_cmd_count == 1 &&
	    g_hw.last_feat_ctrl_cir ==
	    (CORV_IMM_FEATURE_CTRL | (180u << 16) | (3u << 29)));

	/* Online adapter reading 0xFF from pulled/disabled slot returns 0 immediately */
	g_hw.floating_bus_ff = true;
	assert(corv_intr(&sc) == 0);
	g_hw.floating_bus_ff = false;

	/* Undrained corv_shutdown() pulses CORV_BCR_HW_RESET before masking BCR=0 */
	g_hw.hw_reset_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_active_count == 1);
	assert(corv_shutdown(sc.sc_dev, 0) == true);
	assert(g_hw.hw_reset_count == 1 && g_hw.bcr == 0 && sc.sc_offline);
	printf("[PASS] T37 (H2a/M2): Post-HW-reset pacing/timeout restore, 0xFF ISR guard & undrained shutdown reset\n");

	/* ---- T38 (F7/F8/F10): Transient 0x3F->0x0F POST drain, Spock CMD_FAIL abort race & F10 pacing->ASSIGN probe ---- */
	/* F7a: Queued FIFO 0x3F -> 0x0F during BCR hardware reset stays online */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	g_hw.reset_transient_3f_0f = true;
	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, CORV_LDN_HBA);
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_offline && !sc.sc_post_fault_pending && sc.sc_reset_gen == 1);

	/* F7b: Delayed 0x0F arriving right ahead of REMOVE_ALL's 0xAF after 0x3F POST */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	g_hw.auto_imm_ack = true;
	g_hw.reset_late_0f_before_remove = true;
	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, CORV_LDN_HBA);
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_offline && !sc.sc_post_fault_pending && sc.sc_reset_gen == 1);

	/* F8: Spock CMD_FAIL with populated TSB racing IM_ABORT preserves SCSI_CHECK + awaits delayed 0xA0 */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = false;
	g_hw.auto_imm_ack = true;
	xs.error = 0;
	xs.status = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	sc.sc_ccbs[0].ccb_flags |= CORV_CCB_ABORTING;
	pool.tsb[0].tsb_dev_status = SCSI_CHECK;
	pool.tsb[0].tsb_cmd_status = 0x0c;
	hw_push_isr(CORV_ISR_CMD_FAIL | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs.error == XS_BUSY && xs.status == SCSI_CHECK && sc.sc_reset_gen == 0);
	assert(sc.sc_ldn[0].ldn_abort_ack_pending);
	hw_push_isr(CORV_ISR_IMM_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[0].ldn_abort_ack_pending && sc.sc_reset_gen == 0);

	/* F10: Populate 15 LDNs -> DMA_PACING timeout -> delayed 0xAF -> rejected ASSIGN (0xEF) */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_separate_bus = true;
	g_hw.auto_imm_ack = true;
	mutex_enter(&sc.sc_lock);
	for (int t = 0; t < CORV_LDN_MAX; t++) {
		int target = (t < 7) ? t : (t + 1);
		assert(corv_alloc_ldn(&sc, 0, target, 0) == t);
	}
	g_hw.auto_dma_pacing_ack = false; /* Force DMA_PACING timeout */
	assert(corv_set_pacing_locked(&sc, 50) == ETIMEDOUT);
	assert(sc.sc_reset_gen == 1 && !sc.sc_hba_busy && !sc.sc_ldn[0].ldn_mapped);
	/* Inject stale delayed 0xAF followed by 0xEF rejection on next ASSIGN */
	hw_push_isr(CORV_ISR_IMM_OK | CORV_LDN_HBA);
	assert(corv_intr_locked(&sc, NULL) == 1);
	g_hw.fail_assign_set_ef = true;
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == -1);
	assert(!sc.sc_ldn[0].ldn_mapped && (g_hw.bsr & CORV_BSR_INTR_REQ) == 0);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T38 (F7/F8/F10): Transient 0x3F->0x0F POST drain, Spock CMD_FAIL abort & F10 pacing->ASSIGN verified\n");

	/* ---- T39: corv_fill_telemetry_locked() ABI, LRU rank, audit sample invalidation & fault-TSB latch ---- */
	hw_reset_state();
	init_test_sc(&sc, &pool, &pool_map, ccb_maps);
	sc.sc_is_corvette = true;
	sc.sc_mca_id = CORV_MCA_ID_CORVETTE;
	sc.sc_fw_rev = 0x077;
	sc.sc_iobase = 0x3540;
	sc.sc_irq = 14;
	sc.sc_slot = 2;
	sc.sc_is_32bit_slot = true;
	sc.sc_separate_bus = true;
	sc.sc_nbus = 2;
	sc.sc_ntargets = 16;
	sc.sc_adapter_id[0] = 7;
	sc.sc_adapter_id[1] = 7;
	sc.sc_chan[1].chan_adapter = &sc.sc_adapter;
	sc.sc_chan[1].chan_channel = 1;
	snprintf(sc.sc_vpd, sizeof(sc.sc_vpd), "VPD1 IBM SCSI-2 F/W CORVETTE REV77");
	g_hw.auto_imm_ack = true;

	mutex_enter(&sc.sc_lock);
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == 0);
	sc.sc_ldn[0].ldn_reserved = false;
	assert(corv_alloc_ldn(&sc, 1, 9, 2) == 1);
	sc.sc_ldn[1].ldn_reserved = false;
	/* Cache hit on LDN 0 makes LDN 0 MRU (rank 1) and LDN 1 rank 2 */
	assert(corv_alloc_ldn(&sc, 0, 4, 0) == 0);
	sc.sc_ldn[0].ldn_reserved = false;

	/* Populate SCB 0x2A hardware LDN map response and run audit */
	uint16_t t39_hw_map[CORV_LDN_MAX + 1];
	memset(t39_hw_map, 0, sizeof(t39_hw_map));
	t39_hw_map[0] = htole16(CORV_LDNMAP_ASSIGNED | 4);
	t39_hw_map[1] = htole16(CORV_LDNMAP_ASSIGNED | CORV_LDNMAP_BUS1 |
	    (2U << CORV_LDNMAP_LUN_SHIFT) | 9);
	g_hw.hba_scb_raw = (const uint8_t *)&pool.scb[CORV_LDN_HBA];
	g_hw.ldn_map_target = pool.ldn_map;
	g_hw.ldn_map_resp = t39_hw_map;
	g_hw.auto_get_ldn_map_ok = true;
	int t39_mis = -1;
	assert(corv_audit_ldn_map_locked(&sc, &t39_mis) == 0 && t39_mis == 0);
	g_hw.auto_get_ldn_map_ok = false;

	/* Latch a physical Bus 1 HVD diff-sense fault TSB on LDN 1 */
	struct scsipi_periph p_t39 = { .periph_target = 9, .periph_lun = 2 };
	struct scsipi_xfer xs_t39;
	uint8_t buf_t39[512];
	memset(&xs_t39, 0, sizeof(xs_t39));
	xs_t39.xs_periph = &p_t39;
	xs_t39.xs_control = XS_CTL_DATA_IN;
	xs_t39.cmdlen = 10;
	xs_t39.cmd[0] = 0x28;
	xs_t39.data = buf_t39;
	xs_t39.datalen = sizeof(buf_t39);
	mutex_exit(&sc.sc_lock);

	sc.sc_chan[1].chan_channel = 1;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs_t39);
	pool.tsb[1].tsb_end_status = htole16(0x0004);
	pool.tsb[1].tsb_retry_count = htole16(CORV_TSB_FLAG_ERR_LOG);
	pool.tsb[1].tsb_dev_error = CORV_DEV_ERR_DIFF1;
	pool.tsb[1].tsb_reserved2 = htole16(0x7707);
	pool.tsb[1].tsb_residual = htole32(512);
	hw_push_isr(CORV_ISR_CMD_FAIL | 1);
	assert(corv_intr(&sc) == 1);
	assert(xs_t39.error == XS_DRIVER_STUFFUP);

	/* Subsequent clean SCB_OK on LDN 0 must NOT overwrite latched fault TSB */
	struct scsipi_periph p0_t39 = { .periph_target = 4, .periph_lun = 0 };
	memset(&xs_t39, 0, sizeof(xs_t39));
	xs_t39.xs_periph = &p0_t39;
	xs_t39.xs_control = XS_CTL_DATA_IN;
	xs_t39.cmdlen = 10;
	xs_t39.cmd[0] = 0x28;
	xs_t39.data = buf_t39;
	xs_t39.datalen = sizeof(buf_t39);
	sc.sc_chan[0].chan_channel = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_t39);
	memset(&pool.tsb[0], 0, sizeof(pool.tsb[0]));
	hw_push_isr(CORV_ISR_SCB_OK | 0);
	assert(corv_intr(&sc) == 1);
	assert(xs_t39.error == XS_NOERROR);

	struct corv_telemetry ct;
	mutex_enter(&sc.sc_lock);
	corv_fill_telemetry_locked(&sc, &ct);
	assert(ct.ct_version == CORV_TELEMETRY_VERSION);
	assert(ct.ct_mca_id == CORV_MCA_ID_CORVETTE && ct.ct_fw_rev == 0x077);
	assert(ct.ct_slot == 3 && ct.ct_iobase == 0x3540 && ct.ct_irq == 14);
	assert((ct.ct_flags & (CORV_TFLAG_IS_CORVETTE | CORV_TFLAG_IS_32BIT_DMA |
	    CORV_TFLAG_SEPARATE_BUS | CORV_TFLAG_AUDIT_VALID |
	    CORV_TFLAG_LAST_TSB_VALID | CORV_TFLAG_LAST_TSB_FAULT)) ==
	    (CORV_TFLAG_IS_CORVETTE | CORV_TFLAG_IS_32BIT_DMA |
	     CORV_TFLAG_SEPARATE_BUS | CORV_TFLAG_AUDIT_VALID |
	     CORV_TFLAG_LAST_TSB_VALID | CORV_TFLAG_LAST_TSB_FAULT));
	assert(ct.ct_bus_cmds[0] == 1 && ct.ct_bus_read_bytes[0] == 512);
	assert(ct.ct_lru_hits >= 2 && ct.ct_lru_misses == 2);
	assert(ct.ct_ldn[0].clt_lru_rank == 1 && ct.ct_ldn[1].clt_lru_rank == 2);
	assert((ct.ct_ldn[0].clt_flags & CORV_LDNT_HW_SAMPLED) != 0);
	assert(ct.ct_last_tsb_ldn == 1 &&
	    ct.ct_last_tsb.tsb_dev_error == CORV_DEV_ERR_DIFF1 &&
	    le16toh(ct.ct_last_tsb.tsb_reserved2) == 0x7707);

	/* Allocating a new LDN clears global AUDIT_VALID & that slot's HW_SAMPLED */
	assert(corv_alloc_ldn(&sc, 0, 5, 0) == 2);
	sc.sc_ldn[2].ldn_reserved = false;
	corv_fill_telemetry_locked(&sc, &ct);
	assert((ct.ct_flags & CORV_TFLAG_AUDIT_VALID) == 0);
	assert((ct.ct_ldn[2].clt_flags & CORV_LDNT_HW_SAMPLED) == 0);
	assert((ct.ct_ldn[0].clt_flags & CORV_LDNT_HW_SAMPLED) != 0);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] T39: corv_fill_telemetry_locked() 440B ABI, LRU ranks, sample invalidation & fault-TSB latch\n");

	printf("ALL 40 PRODUCTION DRIVER REGRESSION TESTS PASSED.\n");
	return 0;
}
