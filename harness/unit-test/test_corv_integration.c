/*
 * Combined Integration Suite (Driver TU):
 * Connects the REAL production driver/corv_mca.c directly to the REAL
 * production harness/stage2-corvette/scsi_corvette.c (via test_corv_integration_emu.c)
 * over shared simulated DMA RAM, MCA POS registers, I/O ports, timers, and
 * strict non-NULL level-triggered PIC IRQ accounting.
 */
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Bridge API implemented by test_corv_integration_emu.c ---- */
extern uint8_t *emu_ram_base(void);
extern size_t emu_ram_size(void);
extern void emu_init(void);
extern void emu_close(void);
extern uint8_t emu_io_read1(uint16_t reg);
extern void emu_io_write1(uint16_t reg, uint8_t val);
extern void emu_io_write4(uint16_t reg, uint32_t val);
extern uint8_t emu_mca_read(uint16_t reg);
extern void emu_mca_write(uint16_t reg, uint8_t val);
extern int emu_timer_pending(void);
extern void emu_step_timer(void);
extern int emu_irq_asserted(void);
extern void emu_set_fault_check_cond(int en);
extern void emu_set_ldn_hung(int ldn, int hung);
extern void emu_set_fault_ignore_abort(int en);
extern void emu_set_fault_ignore_dev_reset(int en);
extern int emu_get_sync_negotiated(int bus, int target);
extern void emu_reset_cmd_counters(void);
extern int emu_hw_reset_count(void);
extern int emu_abort_cmd_count(void);
extern int emu_dev_reset_count(void);
extern int emu_soft_reset_count(void);
extern int emu_feature_ctrl_count(void);
extern int emu_get_complete_count(void);
extern int emu_dma_pacing_count(void);
extern int emu_get_ldn_map_count(void);
extern uint8_t emu_get_pacing_factor(void);
extern uint16_t emu_get_global_timeout(void);
extern void emu_set_fault_transient_post_3f(int en);
extern void emu_perturb_ldn(int ldn, int mapped, int bus, int target, int lun);
extern void emu_set_separate_bus(int en);
extern void emu_set_bus1_adapter_id(int id);
extern uint8_t emu_disk11_last_lun(void);
extern int emu_disk11_mode_select_writes(void);
extern const uint8_t *emu_disk4_sectors(void);
extern const uint8_t *emu_disk11_sectors(void);
extern const uint8_t *emu_bus1_disk4_sectors(void);
extern const uint8_t *emu_bus1_disk7_sectors(void);

/* ---- Minimal NetBSD kernel shims backed by shared guest DMA RAM ---- */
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
typedef struct { bool pending; void (*fn)(void *); void *arg; } callout_t;

struct x86_bus_dma_tag { int is32; };
typedef struct x86_bus_dma_tag *bus_dma_tag_t;
static struct x86_bus_dma_tag g_default_dmat = { .is32 = 0 };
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

static void *g_dev_priv;
static struct cfdata g_cfdata;
static int g_done_count;
static int g_scsipi_async_events;
static bool g_step_timer_on_delay;
static bool g_force_17seg_sg;
static size_t g_pool_ram_cursor;

static void *device_private(device_t d) { (void)d; return g_dev_priv; }
static cfdata_t device_cfdata(device_t d) { (void)d; return &g_cfdata; }
static const char *device_xname(device_t d) { (void)d; return "corv0"; }
static bool pmf_device_register1(device_t d, bool (*s)(device_t, const void *),
    bool (*r)(device_t, const void *), bool (*sh)(device_t, int)) {
	(void)d; (void)s; (void)r; (void)sh; return true;
}
static void scsipi_async_event(struct scsipi_channel *c, int ev, void *arg) {
	(void)c; (void)ev; (void)arg; g_scsipi_async_events++;
}
static void __attribute__((noreturn)) panic(const char *fmt, ...) {
	(void)fmt;
	abort();
}
static int mca_conf_read(mca_chipset_tag_t mc, int slot, int reg) {
	(void)mc; (void)slot;
	return (int)emu_mca_read((uint16_t)reg);
}
static void mca_conf_write(mca_chipset_tag_t mc, int slot, int reg, int data) {
	(void)mc; (void)slot;
	emu_mca_write((uint16_t)reg, (uint8_t)(data & 0xff));
}
static void mutex_init(kmutex_t *m, int t, int ipl) { (void)t; (void)ipl; m->locked = 0; }
static void mutex_destroy(kmutex_t *m) { (void)m; }
static void mutex_enter(kmutex_t *m) { m->locked++; }
static void mutex_exit(kmutex_t *m) { m->locked--; }
static void callout_init(callout_t *c, unsigned f) { (void)f; memset(c, 0, sizeof(*c)); }
static void callout_destroy(callout_t *c) { (void)c; }
static void callout_reset(callout_t *c, int t, void (*fn)(void *), void *a) {
	(void)t; c->pending = true; c->fn = fn; c->arg = a;
}
static bool callout_stop(callout_t *c) { c->pending = false; return false; }
static void delay(int us) {
	(void)us;
	if (g_step_timer_on_delay && emu_timer_pending())
		emu_step_timer();
}
static char g_normal_msgs[1024];
static char g_last_verbose_msg[256];
static void aprint_normal(const char *fmt, ...) { (void)fmt; }
static void aprint_normal_dev(device_t d, const char *fmt, ...) {
	va_list ap;
	size_t used = strlen(g_normal_msgs);
	(void)d;
	if (used + 1 < sizeof(g_normal_msgs)) {
		va_start(ap, fmt);
		vsnprintf(g_normal_msgs + used,
		    sizeof(g_normal_msgs) - used, fmt, ap);
		va_end(ap);
	}
}
static void aprint_verbose_dev(device_t d, const char *fmt, ...) {
	va_list ap;
	(void)d;
	va_start(ap, fmt);
	vsnprintf(g_last_verbose_msg, sizeof(g_last_verbose_msg), fmt, ap);
	va_end(ap);
}
static void aprint_error_dev(device_t d, const char *fmt, ...) { (void)d; (void)fmt; }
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

static uint8_t bus_space_read_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg) {
	(void)t; (void)h;
	return emu_io_read1((uint16_t)reg);
}
static void bus_space_write_1(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg, uint8_t val) {
	(void)t; (void)h;
	emu_io_write1((uint16_t)reg, val);
}
static void bus_space_write_4(bus_space_tag_t t, bus_space_handle_t h, bus_size_t reg, uint32_t val) {
	(void)t; (void)h;
	emu_io_write4((uint16_t)reg, val);
}

/* Allocate DMA control pool inside shared guest physical RAM (32-bit offsets) */
static int bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t sz, bus_size_t al,
    bus_size_t b, bus_dma_segment_t *s, int ns, int *rs, int fl) {
	(void)t; (void)b; (void)ns; (void)fl;
	if (al < 16)
		al = 16;
	size_t off = (g_pool_ram_cursor + al - 1) & ~(al - 1);
	assert(off + sz <= emu_ram_size());
	g_pool_ram_cursor = off + sz;
	s[0].ds_addr = (bus_addr_t)off;
	s[0].ds_len = sz;
	*rs = 1;
	return 0;
}
static void bus_dmamem_free(bus_dma_tag_t t, bus_dma_segment_t *s, int ns) {
	(void)t; (void)s; (void)ns;
}
static int bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *s, int ns,
    bus_size_t sz, void **kvap, int fl) {
	(void)t; (void)ns; (void)sz; (void)fl;
	*kvap = emu_ram_base() + s[0].ds_addr;
	return 0;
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
	uint8_t *base = emu_ram_base();
	uint8_t *ptr = (uint8_t *)buf;
	assert(ptr >= base && (size_t)(ptr - base) + sz <= emu_ram_size());
	bus_addr_t paddr = (bus_addr_t)(ptr - base);

	if (g_force_17seg_sg && sz == 65536) {
		/* Unaligned 64 KB buffer split across 17 physical pages: 2K + 15*4K + 2K */
		m->dm_nsegs = 17;
		m->dm_mapsize = sz;
		bus_addr_t cur = paddr;
		for (int i = 0; i < 17; i++) {
			bus_size_t len = (i == 0 || i == 16) ? 2048 : 4096;
			m->dm_segs[i].ds_addr = cur;
			m->dm_segs[i].ds_len = len;
			cur += len;
		}
	} else {
		m->dm_nsegs = 1;
		m->dm_mapsize = sz;
		m->dm_segs[0].ds_addr = paddr;
		m->dm_segs[0].ds_len = sz;
	}
	m->loaded = true;
	return 0;
}
static void bus_dmamap_sync(bus_dma_tag_t t, bus_dmamap_t m, bus_addr_t o,
    bus_size_t l, int ops) { (void)t; (void)m; (void)o; (void)l; (void)ops; }
static void bus_dmamap_unload(bus_dma_tag_t t, bus_dmamap_t m) {
	(void)t;
	m->loaded = false;
}
static void scsipi_done(struct scsipi_xfer *xs) {
	(void)xs;
	g_done_count++;
}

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

#define CORV_SIMULATE_I386
#include "../../driver/corv_mca.c"
#define CORVSTAT_LIB_ONLY
#include "../../tools/corvstat/corvstat.c"

static void
drive_async_completion(struct corv_softc *sc)
{
	emu_step_timer();
	assert(emu_irq_asserted() > 0);
	assert(corv_intr(sc) == 1);
	assert(emu_irq_asserted() == 0);
}

int
main(void)
{
	struct corv_softc sc;
	struct mca_attach_args ma;
	int i;

	(void)_cf_match_corv_mca;
	(void)_cf_attach_corv_mca;

	emu_init();
	g_pool_ram_cursor = 0x1000;
	memset(&sc, 0, sizeof(sc));
	memset(&ma, 0, sizeof(ma));
	g_dev_priv = &sc;

	ma.ma_id = MCA_PRODUCT_IBM_SCSI2_FW;
	ma.ma_slot = 2;
	ma.ma_dmat = &g_default_dmat;
	ma.ma_pos[2] = emu_mca_read(2);
	ma.ma_pos[3] = emu_mca_read(3);
	ma.ma_pos[4] = emu_mca_read(4);
	ma.ma_pos[5] = emu_mca_read(5);

	/* ---- I1: Full corv_mca_attach() against live scsi_corvette.c ---- */
	assert(corv_mca_match(NULL, NULL, &ma) == 1);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_is_corvette && sc.sc_is_32bit_slot);
	assert(sc.sc_data_dmat == &mca32_bus_dma_tag);
	assert(sc.sc_separate_bus && sc.sc_adapter_id[0] == 7 &&
	    sc.sc_adapter_id[1] == 7 && sc.sc_ntargets == 16 && sc.sc_irq == 14);
	assert(sc.sc_nbus == 2 && emu_irq_asserted() == 0);
	printf("[PASS] I1: Full corv_mca_attach() on live scsi_corvette.c (id=7/7, 2 buses, 16 targets, irq=14, mca32)\n");

	/* Unaligned guest RAM data buffers above the 16 MB ISA bounce boundary */
	uint8_t *buf_a = emu_ram_base() + 0x1020800;
	uint8_t *buf_b = emu_ram_base() + 0x1040800;

	/* ---- I2: Polled READ CAPACITY(10) on target 4, LUN 0 ---- */
	struct scsipi_periph p4 = { .periph_target = 4, .periph_lun = 0 };
	struct scsipi_xfer xs;
	memset(&xs, 0, sizeof(xs));
	memset(buf_a, 0, 8);
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_IN | XS_CTL_POLL;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x25; /* READ CAPACITY(10) */
	xs.data = buf_a;
	xs.datalen = 8;
	g_done_count = 0;
	g_step_timer_on_delay = true;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	g_step_timer_on_delay = false;
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);
	assert(buf_a[3] == 255 && buf_a[6] == 0x02 && buf_a[7] == 0x00); /* 256 sectors * 512B */
	assert(emu_irq_asserted() == 0);
	printf("[PASS] I2: Polled READ CAPACITY(10) via dynamic ASSIGN (256 sectors x 512B)\n");

	/* ---- I3: Interrupt-driven WRITE(10) + READ(10) round-trip (4 KB) ---- */
	for (i = 0; i < 4096; i++)
		buf_a[i] = (uint8_t)((i * 37 + 11) & 0xff);
	memset(buf_b, 0, 4096);

	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_OUT;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x2a; /* WRITE(10) */
	xs.cmd[5] = 4;    /* LBA 4 */
	xs.cmd[8] = 8;    /* 8 sectors = 4096B */
	xs.data = buf_a;
	xs.datalen = 4096;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);

	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x28; /* READ(10) */
	xs.cmd[5] = 4;    /* LBA 4 */
	xs.cmd[8] = 8;    /* 8 sectors */
	xs.data = buf_b;
	xs.datalen = 4096;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);
	assert(memcmp(buf_a, buf_b, 4096) == 0);
	printf("[PASS] I3: Interrupt-driven 4 KB WRITE(10) + READ(10) round-trip verified\n");

	/* ---- I4: Wide target 11 (pun[3]=1) + LUN 3 WRITE(10) + READ(10) ---- */
	struct scsipi_periph p11 = { .periph_target = 11, .periph_lun = 3 };
	for (i = 0; i < 512; i++)
		buf_a[i] = (uint8_t)(0xa0 ^ (i & 0xff));
	memset(buf_b, 0, 512);

	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p11;
	xs.xs_control = XS_CTL_DATA_OUT;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x2a;
	xs.cmd[5] = 1;
	xs.cmd[8] = 1;
	xs.data = buf_a;
	xs.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR);
	assert(emu_disk11_last_lun() == 3);

	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmd[0] = 0x28;
	xs.data = buf_b;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR);
	assert(memcmp(buf_a, buf_b, 512) == 0);
	printf("[PASS] I4: Wide target 11 (pun[3]=1) + LUN 3 WRITE/READ round-trip verified\n");

	/* ---- I5 (R17): Full 65,536-byte unaligned >16MB 17-segment zero-copy S/G DMA ---- */
	for (i = 0; i < 65536; i++) {
		uint32_t page = (uint32_t)i >> 12;
		uint32_t off = (uint32_t)i & 0xfffu;
		buf_a[i] = (uint8_t)(((uint32_t)i * 13u) ^ (page * 73u + 0x5au) ^ (off >> 4));
	}
	assert(memcmp(buf_a, buf_a + 4096, 4096) != 0);
	memset(buf_b, 0, 65536);

	g_force_17seg_sg = true;
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_OUT;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x2a;
	xs.cmd[5] = 16;   /* LBA 16 */
	xs.cmd[8] = 128;  /* 128 sectors = 65536B */
	xs.data = buf_a;
	xs.datalen = 65536;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_ccbs[0].ccb_dmamap->dm_nsegs == 17);
	assert((le16toh(sc.sc_pool->scb[0].scb_enable) & CORV_ENA_SG_LIST) != 0);
	assert(le32toh(sc.sc_pool->scb[0].scb_buf_len) == 17 * sizeof(struct corv_sge));
	{
		uint32_t exp_addr = 0x1020800u, tot = 0;
		for (int s = 0; s < 17; s++) {
			uint32_t exp_len = (s == 0 || s == 16) ? 2048u : 4096u;
			assert(le32toh(sc.sc_pool->sge[0][s].sge_addr) == exp_addr);
			assert(le32toh(sc.sc_pool->sge[0][s].sge_len) == exp_len);
			exp_addr += exp_len;
			tot += exp_len;
		}
		assert(tot == 65536u);
	}
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);
	/* Independently verify backing disk matches page-distinct payload before readback */
	assert(memcmp(emu_disk4_sectors() + 16 * 512, buf_a, 65536) == 0);

	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmd[0] = 0x28;
	xs.data = buf_b;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	assert(sc.sc_ccbs[0].ccb_dmamap->dm_nsegs == 17);
	assert((le16toh(sc.sc_pool->scb[0].scb_enable) & CORV_ENA_SG_LIST) != 0);
	assert(le32toh(sc.sc_pool->scb[0].scb_buf_len) == 17 * sizeof(struct corv_sge));
	{
		uint32_t exp_addr = 0x1040800u, tot = 0;
		for (int s = 0; s < 17; s++) {
			uint32_t exp_len = (s == 0 || s == 16) ? 2048u : 4096u;
			assert(le32toh(sc.sc_pool->sge[0][s].sge_addr) == exp_addr);
			assert(le32toh(sc.sc_pool->sge[0][s].sge_len) == exp_len);
			exp_addr += exp_len;
			tot += exp_len;
		}
		assert(tot == 65536u);
	}
	drive_async_completion(&sc);
	g_force_17seg_sg = false;
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);
	assert(memcmp(buf_a, buf_b, 65536) == 0);
	printf("[PASS] I5 (R17): 65,536-byte >16MB page-distinct 17-seg S/G DMA + disk verify passed\n");

	/* ---- I6: Fault-injected CHECK CONDITION maps to XS_BUSY + SCSI_CHECK ---- */
	emu_set_fault_check_cond(1);
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x28;
	xs.cmd[8] = 1;
	xs.data = buf_b;
	xs.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	emu_set_fault_check_cond(0);
	assert(g_done_count == 1 && xs.status == SCSI_CHECK && xs.error == XS_BUSY && xs.resid == 512);
	printf("[PASS] I6: Live emulator CHECK CONDITION -> driver XS_BUSY + SCSI_CHECK (resid=512)\n");

	/* ---- I7: 1/2/3-byte concurrent write erratum serialized (never trips emulator trap) ---- */
	struct scsipi_xfer xs_rd, xs_wr2;
	memset(&xs_rd, 0, sizeof(xs_rd));
	xs_rd.xs_periph = &p4;
	xs_rd.xs_control = XS_CTL_DATA_IN;
	xs_rd.cmdlen = 10;
	xs_rd.cmd[0] = 0x28;
	xs_rd.cmd[8] = 1;
	xs_rd.data = buf_b;
	xs_rd.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_rd);

	/* Concurrent 2-byte MODE SELECT(6) write while target 4 READ(10) is in flight */
	memset(&xs_wr2, 0, sizeof(xs_wr2));
	xs_wr2.xs_periph = &p11;
	xs_wr2.xs_control = XS_CTL_DATA_OUT;
	xs_wr2.cmdlen = 6;
	xs_wr2.cmd[0] = 0x15;
	xs_wr2.cmd[4] = 2;
	xs_wr2.data = buf_a;
	xs_wr2.datalen = 2;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_wr2);
	assert(xs_wr2.error == XS_RESOURCE_SHORTAGE && g_done_count == 1);

	/* Finish target 4 READ(10), then 2-byte write executes cleanly without tripping erratum trap */
	drive_async_completion(&sc);
	assert(xs_rd.error == XS_NOERROR && g_done_count == 2);
	xs_wr2.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_wr2);
	drive_async_completion(&sc);
	assert(xs_wr2.error == XS_NOERROR && g_done_count == 3);
	assert(emu_disk11_mode_select_writes() == 1);
	printf("[PASS] I7: Concurrent 2-byte write serialized by driver; zero erratum traps\n");

	/* ---- I8: Live timeout -> IM_ABORT_IMM_CMD -> clean recovery & subsequent I/O ---- */
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x28;
	xs.cmd[8] = 1;
	xs.data = buf_b;
	xs.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	/* Fire timeout before emulator completes SCB -> driver sends ABORT -> emulator raises IMM_OK */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(emu_irq_asserted() > 0 && !emu_timer_pending());
	assert(corv_intr(&sc) == 1);
	assert(g_done_count == 1 && xs.error == XS_TIMEOUT && xs.resid == 512);
	assert(!sc.sc_ldn[0].ldn_busy && !sc.sc_ccbs[0].ccb_dmamap->loaded);
	assert(emu_irq_asserted() == 0);

	/* Adapter stays healthy for subsequent I/O */
	xs.error = 0;
	xs.resid = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && xs.resid == 0);
	printf("[PASS] I8: Live timeout -> ABORT -> IMM_OK recovery leaves adapter healthy\n");

	/* ---- I9 (R12): Round-robin LDN completion prevents multi-target starvation ---- */
	struct scsipi_xfer xs_low, xs_high;
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_a;
	xs_low.datalen = 512;

	memset(&xs_high, 0, sizeof(xs_high));
	xs_high.xs_periph = &p11;
	xs_high.xs_control = XS_CTL_DATA_IN;
	xs_high.cmdlen = 10;
	xs_high.cmd[0] = 0x28;
	xs_high.cmd[5] = 1;
	xs_high.cmd[8] = 1;
	xs_high.data = buf_b;
	xs_high.datalen = 512;

	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy);

	/* Keep replenishing LDN 0 whenever it finishes; LDN 1 must complete within 2 ticks */
	int ticks = 0;
	while (sc.sc_ldn[1].ldn_busy && ticks < 4) {
		drive_async_completion(&sc);
		ticks++;
		if (!sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy)
			corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	}
	assert(!sc.sc_ldn[1].ldn_busy && ticks <= 2 && xs_high.error == XS_NOERROR);
	if (sc.sc_ldn[0].ldn_busy)
		drive_async_completion(&sc);
	assert(!sc.sc_ldn[0].ldn_busy && emu_irq_asserted() == 0);
	printf("[PASS] I9 (R12): Round-robin LDN completion serves target 11 in %d tick(s) under LDN 0 load\n", ticks);

	/* ---- I10 (R16): Queued completed write behind another LDN survives late ABORT ---- */
	memset(buf_a, 0xcd, 512);
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_b;
	xs_low.datalen = 512;

	memset(&xs_high, 0, sizeof(xs_high));
	xs_high.xs_periph = &p11;
	xs_high.xs_control = XS_CTL_DATA_OUT;
	xs_high.cmdlen = 10;
	xs_high.cmd[0] = 0x2a;
	xs_high.cmd[5] = 2; /* LBA 2 */
	xs_high.cmd[8] = 1;
	xs_high.data = buf_a;
	xs_high.datalen = 512;

	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy);

	/* Complete BOTH SCBs in emulator WITHOUT calling corv_intr() yet so one sits queued */
	emu_step_timer();
	emu_step_timer();
	assert(emu_irq_asserted() > 0 && !emu_timer_pending());
	/* Backing disk already received the 0xCD write payload */
	assert(memcmp(emu_disk11_sectors() + 2 * 512, buf_a, 512) == 0);

	/* Fire timeout on LDN 1 -> driver sends CMD_ABORT while LDN 1's 0x11 is queued */
	corv_timeout(&sc.sc_ccbs[1]);

	/* Drain all interrupts via production corv_intr(): Rev 0x77 delivers ONLY 2 IRQs (0x10 & 0x11) */
	int isr_loops = 0;
	while (emu_irq_asserted() > 0 && isr_loops < 10) {
		assert(corv_intr(&sc) == 1);
		isr_loops++;
	}
	assert(isr_loops == 2 && emu_irq_asserted() == 0);
	assert(g_done_count == 2);
	assert(xs_low.error == XS_NOERROR);
	/* Committed write MUST report XS_NOERROR (resid=0), NEVER XS_TIMEOUT! */
	assert(xs_high.error == XS_NOERROR && xs_high.resid == 0);
	assert(!sc.sc_ldn[1].ldn_busy && !sc.sc_ldn[1].ldn_abort_ack_pending);
	assert(!sc.sc_ccbs[1].ccb_armed && sc.sc_reset_gen == 0);
	/* LDN 1 is immediately reusable without waiting for a nonexistent 0xA1 */
	xs_high.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs_high.error == XS_NOERROR && sc.sc_reset_gen == 0);
	printf("[PASS] I10 (F5): Queued write + late ABORT drains in 2 IRQs (0xA1 dropped) & LDN 1 immediately reusable\n");

	/* ---- I11 (F4): Dual-bus Bus 0 vs Bus 1 target 4 isolation (zero aliasing) ---- */
	struct scsipi_periph p_b1_t4 = { .periph_target = 4, .periph_lun = 0 };
	memset(buf_a, 0x11, 512);
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_OUT;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x2a;
	xs.cmd[5] = 8; /* LBA 8 */
	xs.cmd[8] = 1;
	xs.data = buf_a;
	xs.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR);

	memset(buf_a, 0x22, 512);
	xs.xs_periph = &p_b1_t4;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR);

	/* Verify backing stores are completely independent (zero Bus 0/1 aliasing!) */
	assert(emu_disk4_sectors()[8 * 512] == 0x11 &&
	    emu_disk4_sectors()[8 * 512 + 511] == 0x11);
	assert(emu_bus1_disk4_sectors()[8 * 512] == 0x22 &&
	    emu_bus1_disk4_sectors()[8 * 512 + 511] == 0x22);

	/* Read back Bus 0 and Bus 1 target 4 independently */
	memset(buf_b, 0, 512);
	xs.xs_periph = &p4;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmd[0] = 0x28;
	xs.data = buf_b;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && buf_b[0] == 0x11);

	memset(buf_b, 0, 512);
	xs.xs_periph = &p_b1_t4;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && buf_b[0] == 0x22);
	printf("[PASS] I11 (F4): Dual-bus Bus 0 (0x11) vs Bus 1 (0x22) target 4 zero-aliasing verified\n");

	/* ---- I12 (F2): Live LRU eviction under active load (direct overwrite, zero REMOVE_ALL) ---- */
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[5] = 8;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_b;
	xs_low.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_active_count == 1);

	/* Allocate 17 distinct (bus, target, lun) entries while LDN 0 stays actively busy */
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 17; d++) {
		int t = (d % 6);
		int l = 1 + (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 1 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	/* Active LDN 0 completes cleanly with zero errors or HBA resets */
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs_low.error == XS_NOERROR && sc.sc_reset_gen == 0);
	printf("[PASS] I12 (F2): Live Corvette LRU eviction under active load succeeds (direct overwrite)\n");

	/* ---- I13 (F6): Odd CDB length rejected cleanly without touching emulator ---- */
	struct scsipi_xfer xs_odd;
	memset(&xs_odd, 0, sizeof(xs_odd));
	xs_odd.xs_periph = &p4;
	xs_odd.xs_control = XS_CTL_DATA_IN;
	xs_odd.cmdlen = 7;
	xs_odd.data = buf_b;
	xs_odd.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_odd);
	assert(g_done_count == 1 && xs_odd.error == XS_DRIVER_STUFFUP &&
	    emu_irq_asserted() == 0);
	printf("[PASS] I13 (F6): Odd CDB length (7B) rejected with XS_DRIVER_STUFFUP\n");

	/* Cleanup first attach instance */
	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);

	/* ---- I14 (F1/F4): Independent Bus 1 host ID (6) + Combined Mode attach (1 ch, 8 tgt) ---- */
	emu_init();
	emu_set_bus1_adapter_id(6);
	g_pool_ram_cursor = 0x1000;
	memset(&sc, 0, sizeof(sc));
	memset(&ma, 0, sizeof(ma));
	g_dev_priv = &sc;
	ma.ma_id = MCA_PRODUCT_IBM_SCSI2_FW;
	ma.ma_slot = 2;
	ma.ma_dmat = &g_default_dmat;
	for (i = 2; i <= 5; i++)
		ma.ma_pos[i] = emu_mca_read((uint16_t)i);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_separate_bus && sc.sc_nbus == 2 &&
	    sc.sc_ntargets == 16 && sc.sc_adapter_id[0] == 7 &&
	    sc.sc_adapter_id[1] == 6 && sc.sc_chan[1].chan_id == 6);

	/* Bus 1 target 6 (own ID) rejected with XS_SELTIMEOUT; Bus 1 target 7 succeeds! */
	struct scsipi_periph p_b1_t6 = { .periph_target = 6, .periph_lun = 0 };
	struct scsipi_periph p_b1_t7 = { .periph_target = 7, .periph_lun = 0 };
	buf_a = emu_ram_base() + 0x1020800;
	memset(&xs, 0, sizeof(xs));
	xs.xs_periph = &p_b1_t6;
	xs.xs_control = XS_CTL_DATA_IN;
	xs.cmdlen = 10;
	xs.cmd[0] = 0x25;
	xs.data = buf_a;
	xs.datalen = 8;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs);
	assert(g_done_count == 1 && xs.error == XS_SELTIMEOUT);

	xs.xs_periph = &p_b1_t7;
	xs.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs.error == XS_NOERROR && buf_a[3] == 255);

	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);

	/* Combined Mode (pos4b = 0x00) -> 1 channel, 8 targets, 32-bit DMA still enabled */
	emu_init();
	emu_set_separate_bus(0);
	g_pool_ram_cursor = 0x1000;
	memset(&sc, 0, sizeof(sc));
	g_dev_priv = &sc;
	for (i = 2; i <= 5; i++)
		ma.ma_pos[i] = emu_mca_read((uint16_t)i);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_is_32bit_slot && !sc.sc_separate_bus &&
	    sc.sc_nbus == 1 && sc.sc_ntargets == 8 && sc.sc_adapter_id[0] == 7);
	printf("[PASS] I14 (F1/F4): Independent Bus 1 host ID (6) & Combined Mode (1 ch, 8 tgt) verified\n");

	/* Cleanup Combined Mode instance from I14 */
	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);

	/* ---- I15 (Tier 1): Live end-to-end 4-tier escalation (Device Reset -> Soft Adapter Reset) ---- */
	emu_init();
	g_pool_ram_cursor = 0x1000;
	memset(&sc, 0, sizeof(sc));
	memset(&ma, 0, sizeof(ma));
	g_dev_priv = &sc;
	ma.ma_id = MCA_PRODUCT_IBM_SCSI2_FW;
	ma.ma_slot = 2;
	ma.ma_dmat = &g_default_dmat;
	for (i = 2; i <= 5; i++)
		ma.ma_pos[i] = emu_mca_read((uint16_t)i);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_separate_bus && sc.sc_ntargets == 16);

	buf_a = emu_ram_base() + 0x1020800;
	buf_b = emu_ram_base() + 0x1040800;
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_a;
	xs_low.datalen = 512;

	memset(&xs_high, 0, sizeof(xs_high));
	xs_high.xs_periph = &p11;
	xs_high.xs_control = XS_CTL_DATA_IN;
	xs_high.cmdlen = 10;
	xs_high.cmd[0] = 0x28;
	xs_high.cmd[8] = 1;
	xs_high.data = buf_b;
	xs_high.datalen = 512;

	/* Part A: Target 4 hangs & refuses ABORT -> Device Reset recovers target 4 while target 11 finishes! */
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy && sc.sc_active_count == 2);
	emu_set_ldn_hung(0, 1);
	emu_set_fault_ignore_abort(1);
	emu_reset_cmd_counters();

	/* Timeout #1: ABORT ignored by hung target 4 */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(emu_abort_cmd_count() == 1 && emu_dev_reset_count() == 0);
	assert(emu_irq_asserted() == 0 && sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy);

	/* Timeout #2: Surgical Device Reset recovers target 4, leaving target 11 active */
	corv_timeout(&sc.sc_ccbs[0]);
	assert(emu_dev_reset_count() == 1 && emu_soft_reset_count() == 0 &&
	    emu_hw_reset_count() == 0);
	assert(emu_irq_asserted() > 0);
	assert(corv_intr(&sc) == 1);
	assert(emu_irq_asserted() == 0);
	assert(xs_low.error == XS_TIMEOUT && !sc.sc_ldn[0].ldn_busy);
	assert(sc.sc_ldn[1].ldn_busy && sc.sc_active_count == 1 && sc.sc_reset_gen == 0);

	/* Target 11 completes cleanly without interruption */
	drive_async_completion(&sc);
	assert(xs_high.error == XS_NOERROR && !sc.sc_ldn[1].ldn_busy &&
	    sc.sc_active_count == 0 && g_done_count == 2);

	/* Part B: Target 4 refuses BOTH ABORT & Device Reset -> Soft Adapter Reset (0xAF) avoids HW reset! */
	xs_low.error = 0;
	xs_high.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	assert(sc.sc_ldn[0].ldn_busy && sc.sc_ldn[1].ldn_busy);
	emu_set_ldn_hung(0, 1);
	emu_set_fault_ignore_abort(1);
	emu_set_fault_ignore_dev_reset(1);
	emu_reset_cmd_counters();

	corv_timeout(&sc.sc_ccbs[0]); /* Phase 1: ABORT ignored */
	corv_timeout(&sc.sc_ccbs[0]); /* Phase 2: Device Reset ignored */
	corv_timeout(&sc.sc_ccbs[0]); /* Phase 3: Soft Adapter Reset (0x0400 on 0xF -> 0xAF) */
	assert(emu_abort_cmd_count() == 1 && emu_dev_reset_count() == 1 &&
	    emu_soft_reset_count() == 1 && emu_hw_reset_count() == 0);
	assert(!sc.sc_offline && sc.sc_reset_gen == 1 && sc.sc_active_count == 0);
	assert(g_done_count == 2 && xs_low.error == XS_TIMEOUT && xs_high.error == XS_RESET);
	assert(emu_irq_asserted() == 0);

	/* Both targets recover cleanly for subsequent I/O */
	emu_set_fault_ignore_abort(0);
	emu_set_fault_ignore_dev_reset(0);
	xs_low.error = 0;
	xs_high.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	drive_async_completion(&sc);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	drive_async_completion(&sc);
	assert(g_done_count == 2 && xs_low.error == XS_NOERROR && xs_high.error == XS_NOERROR);
	printf("[PASS] I15 (Tier 1): Live 4-tier escalation (Device Reset preserves peer; Soft Adapter Reset avoids HW reset)\n");

	/* ---- I16 (Tier 1): Live corv_set_nosync_locked(true) clears sync_negotiated via 0x040C ---- */
	assert(emu_get_sync_negotiated(0, 4) == 1); /* Target 4 negotiated sync on previous normal I/O */
	emu_reset_cmd_counters();
	mutex_enter(&sc.sc_lock);
	assert(corv_set_nosync_locked(&sc, true) == 0);
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_nosync && emu_feature_ctrl_count() == 1 && emu_irq_asserted() == 0);
	assert(emu_get_sync_negotiated(0, 4) == 0); /* Cleared live by FEATURE CONTROL 0x040C! */

	/* Next command on target 4 carries CORV_CMD_NO_SYNC and stays async (sync_negotiated == 0) */
	xs_low.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	assert((le16toh(sc.sc_pool->scb[0].scb_cmd) & CORV_CMD_NO_SYNC) != 0);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs_low.error == XS_NOERROR);
	assert(emu_get_sync_negotiated(0, 4) == 0);

	/* Re-enabling sync allows target 4 to negotiate sync again on next command */
	mutex_enter(&sc.sc_lock);
	assert(corv_set_nosync_locked(&sc, false) == 0);
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_nosync && emu_feature_ctrl_count() == 2);
	xs_low.error = 0;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	drive_async_completion(&sc);
	assert(g_done_count == 1 && xs_low.error == XS_NOERROR);
	assert(emu_get_sync_negotiated(0, 4) == 1);
	printf("[PASS] I16 (Tier 1): Live corv_set_nosync_locked() clears emulator sync_negotiated via 0x040C\n");

	/* Cleanup instance from I15/I16 */
	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);

	/* ---- I17 (Tier 2): Live VPD1 attach parsing, sc_stats & SCB 0x07 readback on rejected ASSIGN ---- */
	emu_init();
	g_pool_ram_cursor = 0x1000;
	g_normal_msgs[0] = '\0';
	g_last_verbose_msg[0] = '\0';
	memset(&sc, 0, sizeof(sc));
	memset(&ma, 0, sizeof(ma));
	g_dev_priv = &sc;
	ma.ma_id = MCA_PRODUCT_IBM_SCSI2_FW;
	ma.ma_slot = 2;
	ma.ma_dmat = &g_default_dmat;
	for (i = 2; i <= 5; i++)
		ma.ma_pos[i] = emu_mca_read((uint16_t)i);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_fw_rev == 0x077 && sc.sc_pacing == 100 &&
	    sc.sc_pos4b == 0x08);
	assert(strcmp(sc.sc_vpd, "VPD1 IBM SCSI-2 F/W CORVETTE REV77") == 0);
	assert(strstr(g_normal_msgs, "rev 0x077") != NULL);
	assert(strstr(g_normal_msgs, "separate bus") != NULL);
	assert(strstr(g_normal_msgs, "int:wide ext:wide ext-5MB/s") != NULL);
	assert(strstr(g_normal_msgs, "pacing 100%") != NULL);
	assert(strstr(g_normal_msgs, "VPD: VPD1 IBM SCSI-2 F/W CORVETTE REV77") != NULL);

	/* Live sc_stats.ldn_evictions across 17 allocations over 15 LDNs */
	mutex_enter(&sc.sc_lock);
	for (int d = 0; d < 17; d++) {
		int t = (d % 6);
		int l = 1 + (d / 6);
		int ldn = corv_alloc_ldn(&sc, 0, t, l);
		assert(ldn >= 0 && ldn < CORV_LDN_MAX);
		sc.sc_ldn[ldn].ldn_reserved = false;
	}
	mutex_exit(&sc.sc_lock);
	assert(sc.sc_stats.ldn_evictions == 2);

	/* Live sc_stats.aborts, dev_resets, soft_resets via escalation on hung target 4 */
	buf_a = emu_ram_base() + 0x1020800;
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_a;
	xs_low.datalen = 512;
	g_done_count = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	int hung_ldn = -1;
	for (i = 0; i < CORV_LDN_MAX; i++) {
		if (sc.sc_ldn[i].ldn_busy)
			hung_ldn = i;
	}
	assert(hung_ldn >= 0 && sc.sc_stats.ldn_evictions == 3);
	emu_set_ldn_hung(hung_ldn, 1);
	emu_set_fault_ignore_abort(1);
	emu_set_fault_ignore_dev_reset(1);
	corv_timeout(&sc.sc_ccbs[hung_ldn]); /* ABORT */
	corv_timeout(&sc.sc_ccbs[hung_ldn]); /* Device Reset */
	corv_timeout(&sc.sc_ccbs[hung_ldn]); /* Soft Adapter Reset -> 0xAF */
	assert(sc.sc_stats.aborts == 1 && sc.sc_stats.dev_resets == 1 &&
	    sc.sc_stats.soft_resets == 1 && sc.sc_stats.hw_resets == 0);
	assert(g_done_count == 1 && xs_low.error == XS_TIMEOUT);
	emu_set_fault_ignore_abort(0);
	emu_set_fault_ignore_dev_reset(0);

	/* Live SCB 0x07 HBA TSB readback on rejected self-ID ASSIGN (target 7 -> 0xEF) */
	emu_reset_cmd_counters();
	sc.sc_debug = false;
	mutex_enter(&sc.sc_lock);
	sc.sc_hba_busy = true;
	assert(corv_assign_ldn(&sc, 0, 0, sc.sc_adapter_id[0], 0,
	    CORV_ASSIGN_SET) == EIO);
	sc.sc_hba_busy = false;
	mutex_exit(&sc.sc_lock);
	assert(emu_get_complete_count() == 0);

	sc.sc_debug = true;
	g_last_verbose_msg[0] = '\0';
	mutex_enter(&sc.sc_lock);
	sc.sc_hba_busy = true;
	assert(corv_assign_ldn(&sc, 0, 0, sc.sc_adapter_id[0], 0,
	    CORV_ASSIGN_SET) == EIO);
	sc.sc_hba_busy = false;
	mutex_exit(&sc.sc_lock);
	assert(emu_get_complete_count() == 1);
	assert(sc.sc_pool->tsb[CORV_LDN_HBA].tsb_cmd_error == 0x09);
	assert(le16toh(sc.sc_pool->tsb[CORV_LDN_HBA].tsb_reserved2) == 0x8104);
	assert(strstr(g_last_verbose_msg, "cmd_err=0x09") != NULL);
	assert(strstr(g_last_verbose_msg, "trace=0x8104") != NULL);
	assert(emu_irq_asserted() == 0);
	printf("[PASS] I17 (Tier 2): Live VPD1 attach banner, sc_stats (evict/abort/dev/soft-reset) & SCB 0x07 readback\n");

	/* Cleanup instance from I17 */
	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);

	/* ---- I18 (Tier 3): Live pacing=50, fw_timeout=120, and LDN map parity audit across Bus 0 + Bus 1 ---- */
	emu_init();
	g_pool_ram_cursor = 0x1000;
	memset(&sc, 0, sizeof(sc));
	memset(&ma, 0, sizeof(ma));
	g_dev_priv = &sc;
	ma.ma_id = MCA_PRODUCT_IBM_SCSI2_FW;
	ma.ma_slot = 2;
	ma.ma_dmat = &g_default_dmat;
	for (i = 2; i <= 5; i++)
		ma.ma_pos[i] = emu_mca_read((uint16_t)i);
	corv_mca_attach(NULL, (device_t)1, &ma);
	assert(!sc.sc_offline && sc.sc_separate_bus && sc.sc_pacing == 100 &&
	    sc.sc_fw_timeout == CORV_FEAT_DEFAULT_TIMEOUT);

	emu_reset_cmd_counters();
	mutex_enter(&sc.sc_lock);
	/* 1. Live pacing=50 (and out-of-range rejection) */
	assert(corv_set_pacing_locked(&sc, 20) == EINVAL);
	assert(corv_set_pacing_locked(&sc, 105) == EINVAL);
	assert(emu_dma_pacing_count() == 0 && emu_get_pacing_factor() == 100);
	assert(corv_set_pacing_locked(&sc, 50) == 0);
	assert(sc.sc_pacing == 50 && emu_get_pacing_factor() == 50 &&
	    emu_dma_pacing_count() == 1 && !sc.sc_hba_busy);

	/* Re-query GET_POS_INFO live to confirm emulator reflects pacing=50 at +0x0A */
	sc.sc_hba_busy = true;
	assert(corv_get_pos_info(&sc) == 0);
	sc.sc_hba_busy = false;
	assert(sc.sc_pacing == 50 && sc.sc_pool->pos_buf.info.pacing_factor == 50);

	/* 2. Live fw_timeout=120 (and out-of-range rejection) */
	assert(corv_set_fw_timeout_locked(&sc, -1) == EINVAL);
	assert(corv_set_fw_timeout_locked(&sc, 8192) == EINVAL);
	assert(emu_feature_ctrl_count() == 0);
	assert(corv_set_fw_timeout_locked(&sc, 120) == 0);
	assert(sc.sc_fw_timeout == 120 && emu_get_global_timeout() == 120 &&
	    emu_feature_ctrl_count() == 1 && !sc.sc_hba_busy);

	/* 3. Live LDN map parity audit across Bus 0 + Bus 1 Wide/LUN mappings */
	int ldn_b0_t4 = corv_alloc_ldn(&sc, 0, 4, 0);
	assert(ldn_b0_t4 >= 0);
	sc.sc_ldn[ldn_b0_t4].ldn_reserved = false;

	int ldn_b0_t11 = corv_alloc_ldn(&sc, 0, 11, 3);
	assert(ldn_b0_t11 >= 0);
	sc.sc_ldn[ldn_b0_t11].ldn_reserved = false;

	int ldn_b1_t4 = corv_alloc_ldn(&sc, 1, 4, 2);
	assert(ldn_b1_t4 >= 0);
	sc.sc_ldn[ldn_b1_t4].ldn_reserved = false;

	int ldn_b1_t12 = corv_alloc_ldn(&sc, 1, 12, 5);
	assert(ldn_b1_t12 >= 0);
	sc.sc_ldn[ldn_b1_t12].ldn_reserved = false;

	int audit_mismatches = -1;
	assert(corv_audit_ldn_map_locked(&sc, &audit_mismatches) == 0);
	assert(audit_mismatches == 0 && emu_get_ldn_map_count() == 1 &&
	    !sc.sc_hba_busy);
	assert(le16toh(sc.sc_pool->ldn_map[CORV_LDN_HBA]) ==
	    (uint16_t)(CORV_LDNMAP_ASSIGNED | 0x00f0u |
	    (sc.sc_adapter_id[0] & 0x0f)));

	/* Perturb one mapped HW entry (target drift) and one unmapped HW entry */
	emu_perturb_ldn(ldn_b1_t12, 1, 1, 9, 5);
	emu_perturb_ldn(14, 1, 0, 3, 0);
	assert(corv_audit_ldn_map_locked(&sc, &audit_mismatches) == 0);
	assert(audit_mismatches == 2 && emu_get_ldn_map_count() == 2 &&
	    !sc.sc_hba_busy);
	mutex_exit(&sc.sc_lock);
	assert(emu_irq_asserted() == 0);
	printf("[PASS] I18 (Tier 3): Live pacing=50, fw_timeout=120 & SCB 0x2A LDN audit (0 parity + drift detection)\n");

	/* ---- I19 (H2): Live post-HW-reset restoration of pacing=50 & fw_timeout=180 + SET_XFER_MODE sync clear ---- */
	mutex_enter(&sc.sc_lock);
	assert(corv_set_fw_timeout_locked(&sc, 180) == 0);
	assert(sc.sc_pacing == 50 && sc.sc_fw_timeout == 180);
	corv_hba_reset_locked(&sc, CORV_LDN_HBA); /* Forces BCR HW Reset + restore */
	mutex_exit(&sc.sc_lock);
	assert(!sc.sc_offline && sc.sc_pacing == 50 && emu_get_pacing_factor() == 50);
	assert(sc.sc_fw_timeout == 180 && emu_get_global_timeout() == 180);

	/* Establish sync on Target 4, then verify SET_XFER_MODE async clears sync_negotiated live */
	buf_a = emu_ram_base() + 0x1020800;
	buf_b = emu_ram_base() + 0x1040800;
	memset(&xs_low, 0, sizeof(xs_low));
	xs_low.xs_periph = &p4;
	xs_low.xs_control = XS_CTL_DATA_IN;
	xs_low.cmdlen = 10;
	xs_low.cmd[0] = 0x28;
	xs_low.cmd[8] = 1;
	xs_low.data = buf_a;
	xs_low.datalen = 512;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	drive_async_completion(&sc);
	assert(emu_get_sync_negotiated(0, 4) == 1);

	struct scsipi_xfer_mode xm_async;
	memset(&xm_async, 0, sizeof(xm_async));
	xm_async.xm_target = 4;
	xm_async.xm_mode = PERIPH_CAP_WIDE16; /* PERIPH_CAP_SYNC clear */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_SET_XFER_MODE, &xm_async);
	assert(emu_get_sync_negotiated(0, 4) == 0);
	xm_async.xm_mode = PERIPH_CAP_SYNC | PERIPH_CAP_WIDE16;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_SET_XFER_MODE, &xm_async);
	printf("[PASS] I19 (H2): Live post-HW-reset pacing=50/fw_timeout=180 restore & SET_XFER_MODE sync clear\n");

	/* ---- I20 (H3a/H4a): Queued CHECK CONDITION racing ABORT preserves peer & Phase 2 CMD_RESET drops on race ---- */
	uint32_t gen_pre = sc.sc_reset_gen;
	memset(&xs_high, 0, sizeof(xs_high));
	xs_high.xs_periph = &p11;
	xs_high.xs_control = XS_CTL_DATA_IN;
	xs_high.cmdlen = 10;
	xs_high.cmd[0] = 0x28;
	xs_high.cmd[8] = 1;
	xs_high.data = buf_b;
	xs_high.datalen = 512;

	emu_set_fault_check_cond(1);
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high); /* LDN 1 */
	emu_step_timer(); /* 0xC1 CHECK CONDITION in ISR */
	emu_set_fault_check_cond(0);

	xs_low.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);  /* LDN 0 active peer */
	corv_timeout(&sc.sc_ccbs[1]); /* Races 0xC1 */
	assert(corv_intr(&sc) == 1);
	assert(xs_high.error == XS_BUSY && xs_high.status == SCSI_CHECK);
	assert(sc.sc_reset_gen == gen_pre && sc.sc_ldn[0].ldn_busy);
	drive_async_completion(&sc);
	assert(xs_low.error == XS_NOERROR && !sc.sc_ldn[0].ldn_busy);

	/* Phase 2 CMD_RESET racing queued 0x11 leaves zero trailing 0xA1 for reused LDN */
	xs_low.error = 0;
	xs_high.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);  /* LDN 0 */
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high); /* LDN 1 */
	emu_set_ldn_hung(1, 1);
	emu_set_fault_ignore_abort(1);
	corv_timeout(&sc.sc_ccbs[1]); /* Phase 1 ABORT ignored */
	emu_set_ldn_hung(1, 0);
	emu_step_timer();
	emu_step_timer();
	corv_timeout(&sc.sc_ccbs[1]); /* Phase 2 CMD_RESET dropped because 0x11 is queued */
	while (emu_irq_asserted() > 0)
		assert(corv_intr(&sc) == 1);
	assert(!sc.sc_ldn[0].ldn_busy && !sc.sc_ldn[1].ldn_busy);

	/* Reuse LDN 1 with hung target: DMA map MUST remain loaded (no stale 0xA1!) */
	xs_high.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_high);
	emu_set_ldn_hung(1, 1);
	corv_timeout(&sc.sc_ccbs[1]); /* Phase 1 ABORT ignored */
	assert(corv_intr(&sc) == 0);
	assert(sc.sc_ldn[1].ldn_busy && sc.sc_ccbs[1].ccb_dmamap->loaded);
	/* Cleanly recover via Phase 2 Device Reset */
	emu_set_fault_ignore_abort(0);
	corv_timeout(&sc.sc_ccbs[1]);
	assert(corv_intr(&sc) == 1);
	assert(xs_high.error == XS_TIMEOUT && !sc.sc_ldn[1].ldn_busy);
	printf("[PASS] I20 (H3a/H4a): Queued CHECK CONDITION abort race preserves peer; Phase 2 CMD_RESET race protects DMA\n");

	/* ---- I21 (F7): Live transient 0x3F -> 0x0F POST sequence during BCR reset recovers online + dual-bus I/O ---- */
	emu_set_fault_transient_post_3f(1);
	mutex_enter(&sc.sc_lock);
	corv_hba_reset_locked(&sc, CORV_LDN_HBA);
	mutex_exit(&sc.sc_lock);
	emu_set_fault_transient_post_3f(0);
	assert(!sc.sc_offline && !sc.sc_post_fault_pending);

	/* Verify immediate I/O on BOTH scsibus0 (target 4) and scsibus1 (target 4) after 0x3F -> 0x0F recovery */
	xs_low.error = 0;
	corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_low);
	drive_async_completion(&sc);
	assert(xs_low.error == XS_NOERROR);

	struct scsipi_xfer xs_b1;
	memset(&xs_b1, 0, sizeof(xs_b1));
	xs_b1.xs_periph = &p_b1_t4;
	xs_b1.xs_control = XS_CTL_DATA_IN;
	xs_b1.cmdlen = 10;
	xs_b1.cmd[0] = 0x28;
	xs_b1.cmd[8] = 1;
	xs_b1.data = buf_b;
	xs_b1.datalen = 512;
	corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs_b1);
	drive_async_completion(&sc);
	assert(xs_b1.error == XS_NOERROR);
	int post_mismatches = -1;
	mutex_enter(&sc.sc_lock);
	assert(corv_audit_ldn_map_locked(&sc, &post_mismatches) == 0 && post_mismatches == 0);
	mutex_exit(&sc.sc_lock);
	printf("[PASS] I21 (F7/F9): Transient 0x3F->0x0F POST recovery stays online + dual-bus R/W + LDN audit=0\n");

	/* ---- I22: End-to-end corv_fill_telemetry_locked() -> corvstat_render_frame() verification ---- */
	{
		struct corv_telemetry ct_live;
		char cs_frame[6144];
		struct scsipi_xfer xs_w0, xs_w1;

		/* Issue 2-byte short write on Bus 0 target 4 + 512B write on Bus 1 target 4 */
		memset(&xs_w0, 0, sizeof(xs_w0));
		xs_w0.xs_periph = &p4;
		xs_w0.xs_control = XS_CTL_DATA_OUT;
		xs_w0.cmdlen = 6;
		xs_w0.cmd[0] = 0x15; /* MODE SELECT(6) */
		xs_w0.cmd[4] = 2;
		xs_w0.data = buf_a;
		xs_w0.datalen = 2;
		corv_scsipi_request(&sc.sc_chan[0], ADAPTER_REQ_RUN_XFER, &xs_w0);
		drive_async_completion(&sc);

		memset(&xs_w1, 0, sizeof(xs_w1));
		xs_w1.xs_periph = &p_b1_t4;
		xs_w1.xs_control = XS_CTL_DATA_OUT;
		xs_w1.cmdlen = 10;
		xs_w1.cmd[0] = 0x2a; /* WRITE(10) */
		xs_w1.cmd[8] = 1;
		xs_w1.data = buf_a;
		xs_w1.datalen = 512;
		corv_scsipi_request(&sc.sc_chan[1], ADAPTER_REQ_RUN_XFER, &xs_w1);
		drive_async_completion(&sc);
		assert(xs_w1.error == XS_NOERROR);

		int i22_mis = -1;
		mutex_enter(&sc.sc_lock);
		assert(corv_audit_ldn_map_locked(&sc, &i22_mis) == 0 && i22_mis == 0);
		corv_fill_telemetry_locked(&sc, &ct_live);
		mutex_exit(&sc.sc_lock);

		assert(ct_live.ct_version == CORV_TELEMETRY_VERSION);
		assert(ct_live.ct_mca_id == CORV_MCA_ID_CORVETTE && ct_live.ct_fw_rev == 0x077);
		assert((ct_live.ct_flags & (CORV_TFLAG_IS_CORVETTE | CORV_TFLAG_IS_32BIT_DMA |
		    CORV_TFLAG_SEPARATE_BUS | CORV_TFLAG_AUDIT_VALID)) ==
		    (CORV_TFLAG_IS_CORVETTE | CORV_TFLAG_IS_32BIT_DMA |
		     CORV_TFLAG_SEPARATE_BUS | CORV_TFLAG_AUDIT_VALID));
		assert(ct_live.ct_audit_mismatches == 0);
		assert(ct_live.ct_bus_read_bytes[0] >= 512 && ct_live.ct_bus_write_bytes[0] >= 2);
		assert(ct_live.ct_bus_read_bytes[1] >= 512 && ct_live.ct_bus_write_bytes[1] >= 512);
		assert(ct_live.ct_sg_hist[0] >= 3);
		assert(ct_live.ct_short_writes >= 1);

		size_t flen = corvstat_render_frame(cs_frame, sizeof(cs_frame),
		    "corv0", &ct_live, NULL, 0, false, false, false, NULL);
		assert(flen > 200 && flen < sizeof(cs_frame) - 1);
		assert(strstr(cs_frame, "corv0 [MCA 0x8efc Rev 0x077]") != NULL);
		assert(strstr(cs_frame, "ONLINE 32b Zero-Copy") != NULL);
		assert(strstr(cs_frame, "VPD1 IBM SCSI-2 F/W CORVETTE REV77") != NULL);
		assert(strstr(cs_frame, "audit=0 (100% HW/SW parity)") != NULL);
		assert(strstr(cs_frame, "b0:04.0  [8004 OK ]") != NULL);
		assert(strstr(cs_frame, "b1:04.0  [8104 OK ]") != NULL);

		/* Verify every rendered line fits <= 79 columns */
		const char *p = cs_frame;
		while (*p != '\0') {
			const char *nl = strchr(p, '\n');
			size_t ll = nl ? (size_t)(nl - p) : strlen(p);
			assert(ll <= 79);
			if (!nl)
				break;
			p = nl + 1;
		}
	}
	printf("[PASS] I22: End-to-end corv_telemetry + corvstat 80x24 frame verified (dual-bus/17-SG/0x1C2A parity)\n");

	/* Cleanup allocated stub DMA maps */
	bus_dmamap_destroy(sc.sc_dmat, sc.sc_pool_map);
	for (i = 0; i < CORV_LDN_MAX; i++)
		bus_dmamap_destroy(sc.sc_data_dmat, sc.sc_ccbs[i].ccb_dmamap);
	emu_close();

	printf("ALL 22 COMBINED DRIVER-EMULATOR INTEGRATION TESTS PASSED.\n");
	return 0;
}
