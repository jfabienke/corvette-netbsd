/*
 * Combined Integration Suite (Emulator TU):
 * Compiles the REAL production harness/stage2-corvette/scsi_corvette.c with
 * strict upstream-matching PIC level-IRQ accounting (non-NULL uint8_t *state)
 * and a RAM-backed multi-sector SCSI disk backend, exposing a clean C bridge
 * for test_corv_integration.c (which compiles the REAL driver/corv_mca.c).
 */
#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SCSI_PHASE_DATA_IN	0x01
#define SCSI_PHASE_DATA_OUT	0x00
#define SCSI_PHASE_STATUS	0x03
#define SCSI_STATUS_OK		0x00
#define SCSI_BUS_MAX		2
#define DEVICE_MCA		0x01
#define TIMER_USEC		1ULL

#define SIM_RAM_SIZE		(18 * 1024 * 1024)
#define SIM_DISK_SECTORS	256
#define SIM_SECTOR_SIZE		512

typedef struct { int active; void (*cb)(void *); void *priv; } pc_timer_t;
typedef struct _device_t {
	const char *name;
	const char *internal_name;
	uint32_t flags;
	uint32_t local;
	void *(*init)(const struct _device_t *);
	void (*close)(void *);
	void (*reset)(void *);
	int (*available)(void);
	void (*speed_changed)(void *);
	void (*force_redraw)(void *);
	const void *config;
	const char *short_name;
	uint32_t (*scsi_buses)(const struct _device_t *);
} device_t;

typedef struct {
	uint8_t temp_buffer[65536];
	uint8_t sectors[SIM_DISK_SECTORS * SIM_SECTOR_SIZE];
	uint32_t cur_lba;
	uint32_t cur_len;
	uint8_t cur_cmd;
	uint8_t last_lun;
	int mode_select_writes;
} scsi_common_t;

typedef struct {
	int present;
	int phase;
	int status;
	int32_t buffer_length;
	scsi_common_t *sc;
} scsi_device_t;

static scsi_device_t scsi_devices[SCSI_BUS_MAX][16];
static uint8_t g_next_bus;
static scsi_common_t g_disk4;
static scsi_common_t g_disk11;
static scsi_common_t g_bus1_disk4;
static scsi_common_t g_bus1_disk7;
static uint8_t *g_sim_ram;
static int g_irq_level;

static void pclog(const char *fmt, ...) { (void)fmt; }
static void picintlevel(uint16_t num, uint8_t *state) {
	(void)num;
	assert(state != NULL);
	if (*state == 0) {
		*state = 1;
		g_irq_level++;
	}
}
static void picintclevel(uint16_t num, uint8_t *state) {
	(void)num;
	assert(state != NULL);
	if (*state != 0) {
		*state = 0;
		if (g_irq_level > 0)
			g_irq_level--;
	}
}
static void io_sethandler(uint16_t b, int s, void *rb, void *rw, void *rl,
    void *wb, void *ww, void *wl, void *p) {
	(void)b; (void)s; (void)rb; (void)rw; (void)rl; (void)wb; (void)ww; (void)wl; (void)p;
}
static void io_removehandler(uint16_t b, int s, void *rb, void *rw, void *rl,
    void *wb, void *ww, void *wl, void *p) {
	(void)b; (void)s; (void)rb; (void)rw; (void)rl; (void)wb; (void)ww; (void)wl; (void)p;
}
static void mca_add(void *r, void *w, void *f, void *rst, void *p) {
	(void)r; (void)w; (void)f; (void)rst; (void)p;
}
static uint8_t scsi_get_bus(void) { return g_next_bus < SCSI_BUS_MAX ? g_next_bus++ : 0xff; }
static void scsi_bus_set_speed(uint8_t b, double s) { (void)b; (void)s; }
static int scsi_device_present(scsi_device_t *d) { return d->present; }
static void scsi_device_identify(scsi_device_t *d, uint8_t lun) {
	if (d->sc)
		d->sc->last_lun = lun;
}
static void timer_add(pc_timer_t *t, void (*cb)(void *), void *p, int start) {
	t->cb = cb; t->priv = p; t->active = start;
}
static void timer_disable(pc_timer_t *t) { t->active = 0; }
static void timer_set_delay_u64(pc_timer_t *t, uint64_t d) { (void)d; t->active = 1; }
static void timer_advance_u64(pc_timer_t *t, uint64_t d) { (void)d; t->active = 1; }

static void dma_bm_read(uint32_t addr, uint8_t *buf, uint32_t len, int sz) {
	(void)sz;
	assert(g_sim_ram != NULL && (uint64_t)addr + len <= SIM_RAM_SIZE);
	memcpy(buf, g_sim_ram + addr, len);
}
static void dma_bm_write(uint32_t addr, const uint8_t *buf, uint32_t len, int sz) {
	(void)sz;
	assert(g_sim_ram != NULL && (uint64_t)addr + len <= SIM_RAM_SIZE);
	memcpy(g_sim_ram + addr, buf, len);
}

static void
stub_set_buf_len(int32_t *BufLen, int32_t *src_len)
{
	if (*BufLen == -1)
		*BufLen = *src_len;
	else {
		if (*src_len < *BufLen)
			*BufLen = *src_len;
		*src_len = *BufLen;
	}
}

static void
scsi_device_command_phase0(scsi_device_t *dev, uint8_t *cdb)
{
	scsi_common_t *sc = dev->sc;
	dev->status = SCSI_STATUS_OK;
	sc->cur_cmd = cdb[0];

	if (cdb[0] == 0x25) { /* READ CAPACITY(10) */
		int32_t len = 8;
		uint32_t last_lba = SIM_DISK_SECTORS - 1;
		uint32_t blk_sz = SIM_SECTOR_SIZE;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_IN;
		sc->temp_buffer[0] = (uint8_t)(last_lba >> 24);
		sc->temp_buffer[1] = (uint8_t)(last_lba >> 16);
		sc->temp_buffer[2] = (uint8_t)(last_lba >> 8);
		sc->temp_buffer[3] = (uint8_t)(last_lba);
		sc->temp_buffer[4] = (uint8_t)(blk_sz >> 24);
		sc->temp_buffer[5] = (uint8_t)(blk_sz >> 16);
		sc->temp_buffer[6] = (uint8_t)(blk_sz >> 8);
		sc->temp_buffer[7] = (uint8_t)(blk_sz);
	} else if (cdb[0] == 0x28) { /* READ(10) */
		uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
		    ((uint32_t)cdb[4] << 8) | (uint32_t)cdb[5];
		uint32_t blks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
		int32_t len = (int32_t)(blks * SIM_SECTOR_SIZE);
		assert(lba + blks <= SIM_DISK_SECTORS && len <= (int32_t)sizeof(sc->temp_buffer));
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_IN;
		memcpy(sc->temp_buffer, sc->sectors + lba * SIM_SECTOR_SIZE, (size_t)len);
	} else if (cdb[0] == 0x2a) { /* WRITE(10) */
		uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16) |
		    ((uint32_t)cdb[4] << 8) | (uint32_t)cdb[5];
		uint32_t blks = ((uint32_t)cdb[7] << 8) | (uint32_t)cdb[8];
		int32_t len = (int32_t)(blks * SIM_SECTOR_SIZE);
		assert(lba + blks <= SIM_DISK_SECTORS && len <= (int32_t)sizeof(sc->temp_buffer));
		sc->cur_lba = lba;
		sc->cur_len = (uint32_t)len;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_OUT;
	} else if (cdb[0] == 0x15) { /* MODE SELECT(6) — small 1/2/3-byte write */
		int32_t len = cdb[4];
		sc->cur_len = (uint32_t)len;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_OUT;
	} else {
		dev->phase = SCSI_PHASE_STATUS;
	}
}

static void
scsi_device_command_phase1(scsi_device_t *dev)
{
	scsi_common_t *sc = dev->sc;
	if (sc->cur_cmd == 0x2a) {
		memcpy(sc->sectors + sc->cur_lba * SIM_SECTOR_SIZE,
		    sc->temp_buffer, sc->cur_len);
	} else if (sc->cur_cmd == 0x15) {
		sc->mode_select_writes++;
	}
}

#define EMU_86BOX_H
#define EMU_IO_H
#define EMU_TIMER_H
#define EMU_DMA_H
#define EMU_PIC_H
#define EMU_MCA_H
#define EMU_MEM_H
#define EMU_DEVICE_H
#define EMU_SCSI_H
#define EMU_SCSI_DEVICE_H

#include "../../harness/stage2-corvette/scsi_corvette.c"

/* ---- Bridge API consumed by test_corv_integration.c (Driver TU) ---- */
static corvette_t *g_corv;
static int g_hw_reset_count;
static int g_abort_cmd_count;
static int g_dev_reset_count;
static int g_soft_reset_count;
static int g_feature_ctrl_count;
static int g_get_complete_count;
static int g_dma_pacing_count;
static int g_get_ldn_map_count;

uint8_t *emu_ram_base(void) { return g_sim_ram; }
size_t emu_ram_size(void) { return SIM_RAM_SIZE; }

void
emu_init(void)
{
	if (g_corv != NULL) {
		corv_close(g_corv);
		g_corv = NULL;
	}
	if (g_sim_ram == NULL) {
		g_sim_ram = calloc(1, SIM_RAM_SIZE);
		assert(g_sim_ram != NULL);
	} else {
		memset(g_sim_ram, 0, SIM_RAM_SIZE);
	}
	memset(&scsi_devices, 0, sizeof(scsi_devices));
	memset(&g_disk4, 0, sizeof(g_disk4));
	memset(&g_disk11, 0, sizeof(g_disk11));
	memset(&g_bus1_disk4, 0, sizeof(g_bus1_disk4));
	memset(&g_bus1_disk7, 0, sizeof(g_bus1_disk7));
	g_next_bus = 0;
	g_irq_level = 0;

	scsi_devices[0][4].present = 1;
	scsi_devices[0][4].sc = &g_disk4;
	scsi_devices[0][11].present = 1;
	scsi_devices[0][11].sc = &g_disk11;
	scsi_devices[1][4].present = 1;
	scsi_devices[1][4].sc = &g_bus1_disk4;
	scsi_devices[1][7].present = 1;
	scsi_devices[1][7].sc = &g_bus1_disk7;

	g_corv = (corvette_t *)corv_init(&corvette_device);
	/* PS/2 POST configures POS2 bit 0 (Card Enable) + I/O 0x3540 */
	corv_mca_write(2, 0x01, g_corv);
}

void
emu_close(void)
{
	if (g_corv != NULL) {
		corv_close(g_corv);
		g_corv = NULL;
	}
	free(g_sim_ram);
	g_sim_ram = NULL;
}

uint8_t emu_io_read1(uint16_t reg) {
	if (!(g_corv->pos_regs[2] & 0x01))
		return 0xff;
	return corv_io_readb(reg, g_corv);
}
void emu_io_write1(uint16_t reg, uint8_t val) {
	if (!(g_corv->pos_regs[2] & 0x01))
		return;
	if ((reg & 7) == 5 && (val & CTRL_RESET))
		g_hw_reset_count++;
	if ((reg & 7) == 4 && (val & 0xf0) == ATTN_IMM_CMD) {
		uint16_t cmd = (uint16_t)(g_corv->cir & 0xffff);
		int ldn = val & 0x0f;
		if (cmd == CMD_ABORT)
			g_abort_cmd_count++;
		else if (cmd == CMD_RESET) {
			if (ldn == CORV_LDN_HBA)
				g_soft_reset_count++;
			else
				g_dev_reset_count++;
		} else if (cmd == CMD_FEATURE_CTRL)
			g_feature_ctrl_count++;
		else if (cmd == CMD_DMA_PACING)
			g_dma_pacing_count++;
	} else if ((reg & 7) == 4 && (val & 0xf0) == ATTN_SCB &&
	    (val & 0x0f) == CORV_LDN_HBA &&
	    (uint64_t)g_corv->cir + 2 <= SIM_RAM_SIZE) {
		uint16_t scb_cmd;
		memcpy(&scb_cmd, g_sim_ram + g_corv->cir, sizeof(scb_cmd));
		if (scb_cmd == CMD_GET_COMPLETE)
			g_get_complete_count++;
		else if (scb_cmd == CMD_GET_LDN_MAP)
			g_get_ldn_map_count++;
	}
	corv_io_writeb(reg, val, g_corv);
}
void emu_io_write4(uint16_t reg, uint32_t val) {
	if (!(g_corv->pos_regs[2] & 0x01))
		return;
	corv_io_writel(reg, val, g_corv);
}
uint8_t emu_mca_read(uint16_t reg) { return corv_mca_read(reg, g_corv); }
void emu_mca_write(uint16_t reg, uint8_t val) { corv_mca_write(reg, val, g_corv); }
int emu_timer_pending(void) { return g_corv->callback_timer.active; }
void emu_step_timer(void) {
	if (g_corv->callback_timer.active)
		corv_timer_callback(g_corv);
}
int emu_irq_asserted(void) { return g_irq_level; }
void emu_set_fault_check_cond(int en) { g_corv->fault_check_cond = en; }
void emu_set_ldn_hung(int ldn, int hung) {
	if (ldn >= 0 && ldn < CORV_LDN_MAX)
		g_corv->ldn[ldn].hung = hung;
}
void emu_set_fault_ignore_abort(int en) { g_corv->fault_ignore_abort = en; }
void emu_set_fault_ignore_dev_reset(int en) { g_corv->fault_ignore_dev_reset = en; }
void emu_set_fault_transient_post_3f(int en) { g_corv->fault_transient_post_3f = en; }
int emu_get_sync_negotiated(int bus, int target) {
	if (bus < 0 || bus >= 2 || target < 0 || target >= 16)
		return 0;
	return g_corv->sync_negotiated[bus][target];
}
void emu_reset_cmd_counters(void) {
	g_hw_reset_count = 0;
	g_abort_cmd_count = 0;
	g_dev_reset_count = 0;
	g_soft_reset_count = 0;
	g_feature_ctrl_count = 0;
	g_get_complete_count = 0;
	g_dma_pacing_count = 0;
	g_get_ldn_map_count = 0;
}
int emu_hw_reset_count(void) { return g_hw_reset_count; }
int emu_abort_cmd_count(void) { return g_abort_cmd_count; }
int emu_dev_reset_count(void) { return g_dev_reset_count; }
int emu_soft_reset_count(void) { return g_soft_reset_count; }
int emu_feature_ctrl_count(void) { return g_feature_ctrl_count; }
int emu_get_complete_count(void) { return g_get_complete_count; }
int emu_dma_pacing_count(void) { return g_dma_pacing_count; }
int emu_get_ldn_map_count(void) { return g_get_ldn_map_count; }
uint8_t emu_get_pacing_factor(void) { return g_corv->pacing_factor; }
uint16_t emu_get_global_timeout(void) { return g_corv->global_timeout; }
void emu_perturb_ldn(int ldn, int mapped, int bus, int target, int lun) {
	if (ldn >= 0 && ldn < CORV_LDN_MAX) {
		g_corv->ldn[ldn].mapped = mapped;
		g_corv->ldn[ldn].bus = bus;
		g_corv->ldn[ldn].target = target;
		g_corv->ldn[ldn].lun = lun;
	}
}
void emu_set_separate_bus(int en) {
	corv_mca_write(7, en ? 0x08 : 0x00, g_corv);
}
void emu_set_bus1_adapter_id(int id) {
	corv_mca_write(4, (uint8_t)(((id & 0x0f) << 3) | 0x04), g_corv);
}
uint8_t emu_disk11_last_lun(void) { return g_disk11.last_lun; }
int emu_disk11_mode_select_writes(void) { return g_disk11.mode_select_writes; }
const uint8_t *emu_disk4_sectors(void) { return g_disk4.sectors; }
const uint8_t *emu_disk11_sectors(void) { return g_disk11.sectors; }
const uint8_t *emu_bus1_disk4_sectors(void) { return g_bus1_disk4.sectors; }
const uint8_t *emu_bus1_disk7_sectors(void) { return g_bus1_disk7.sectors; }
