/*
 * Production-code host regression harness for harness/stage2-corvette/scsi_corvette.c.
 * Compiles and executes the REAL production emulator functions against
 * lightweight 86Box stubs to verify H1 (READ CAPACITY -> READ(10) buffer_length
 * reset and short DATA OUT guard), H2 (64 KB S/G BUSY residual = 65536),
 * and C2 (pending SCB completion followed by ABORT IMM_OK).
 */
#include <assert.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal 86Box stubs for compiling production scsi_corvette.c ---- */
#define SCSI_PHASE_DATA_IN	0x01
#define SCSI_PHASE_DATA_OUT	0x00
#define SCSI_PHASE_STATUS	0x03
#define SCSI_STATUS_OK		0x00
#define SCSI_BUS_MAX		2
#define DEVICE_MCA		0x01
#define TIMER_USEC		1ULL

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

typedef struct { uint8_t temp_buffer[65536]; uint8_t fill_byte; } scsi_common_t;
typedef struct {
	int present;
	int phase;
	int status;
	int32_t buffer_length;
	uint8_t last_lun;
	scsi_common_t *sc;
} scsi_device_t;

static scsi_device_t scsi_devices[SCSI_BUS_MAX][16];
static uint8_t g_next_bus;
static uint8_t g_ram[256 * 1024];
static int g_phase1_calls;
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
static void scsi_device_identify(scsi_device_t *d, uint8_t lun) { d->last_lun = lun; }
static void timer_add(pc_timer_t *t, void (*cb)(void *), void *p, int start) {
	t->cb = cb; t->priv = p; t->active = start;
}
static void timer_disable(pc_timer_t *t) { t->active = 0; }
static void timer_set_delay_u64(pc_timer_t *t, uint64_t d) { (void)d; t->active = 1; }
static void timer_advance_u64(pc_timer_t *t, uint64_t d) { (void)d; t->active = 1; }

static void dma_bm_read(uint32_t addr, uint8_t *buf, uint32_t len, int sz) {
	(void)sz; memcpy(buf, g_ram + addr, len);
}
static void dma_bm_write(uint32_t addr, const uint8_t *buf, uint32_t len, int sz) {
	(void)sz; memcpy(g_ram + addr, buf, len);
}

/* Upstream 86Box scsi_disk_set_buf_len() semantics (scsi_disk.c:963-972) */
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
	dev->status = SCSI_STATUS_OK;
	if (cdb[0] == 0x25) { /* READ CAPACITY (8 bytes) */
		int32_t len = 8;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_IN;
		memset(dev->sc->temp_buffer, 0x33, (size_t)len);
	} else if (cdb[0] == 0x28) { /* READ(10), 1 sector = 512 bytes */
		int32_t len = 512;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_IN;
		memset(dev->sc->temp_buffer,
		    dev->sc->fill_byte ? dev->sc->fill_byte : 0x77, (size_t)len);
	} else if (cdb[0] == 0x2a) { /* WRITE(10), 1 sector = 512 bytes */
		int32_t len = 512;
		stub_set_buf_len(&dev->buffer_length, &len);
		dev->phase = SCSI_PHASE_DATA_OUT;
	} else {
		dev->phase = SCSI_PHASE_STATUS;
	}
}

static void
scsi_device_command_phase1(scsi_device_t *dev)
{
	(void)dev;
	g_phase1_calls++;
}

/* Neutralize 86Box header includes and compile REAL production scsi_corvette.c */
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

int
main(void)
{
	static scsi_common_t disk_sc, disk5_sc, bus1_disk4_sc;
	memset(&scsi_devices, 0, sizeof(scsi_devices));
	memset(g_ram, 0, sizeof(g_ram));
	g_next_bus = 0;
	disk_sc.fill_byte = 0x77;
	bus1_disk4_sc.fill_byte = 0xbb;
	scsi_devices[0][4].present = 1;
	scsi_devices[0][4].sc = &disk_sc;
	scsi_devices[0][5].present = 1;
	scsi_devices[0][5].sc = &disk5_sc;
	scsi_devices[1][4].present = 1;
	scsi_devices[1][4].sc = &bus1_disk4_sc;

	corvette_t *c = (corvette_t *)corv_init(&corvette_device);
	assert(corvette_device.scsi_buses(&corvette_device) == 2);
	assert(c->bus_id[0] == 0 && c->bus_id[1] == 1);
	corv_mca_write(2, 0x01, c); /* Enable MCA slot (POS2 bit 0) */
	corv_io_writeb(5, CTRL_RESET, c);
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	assert(corv_io_readb(6, c) == CORV_LDN_HBA);
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* Clear default LDNs with single REMOVE_ALL (Bit 23 = 1) */
	corv_io_writel(0, CMD_ASSIGN | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* Map LDN 0 -> Bus 0, target 4, lun 2 */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (4u << 20) | (2u << 24), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* ---- E1 (H1a): READ CAPACITY (8B) followed by READ(10) (512B) ---- */
	corv_scb_t scb;
	corv_tsb_t tsb;
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400; /* SUPPRESS_SHORT -> buffer_length = -1 */
	scb.buf_addr = 0x10000;
	scb.buf_len = 8;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x25; /* READ CAPACITY */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(tsb.residual_byte_count == 0);
	assert(scsi_devices[0][4].last_lun == 2); /* Verify LUN patched & identified */

	/* Now READ(10) 512 bytes: must NOT inherit 8-byte buffer_length! */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400;
	scb.buf_addr = 0x11000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28; /* READ(10) */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(tsb.residual_byte_count == 0);
	assert(g_ram[0x11000] == 0x77 && g_ram[0x111ff] == 0x77);
	printf("[PASS] E1 (H1a): READ CAPACITY (8B) -> READ(10) (512B) transfers full 512B (resid=0)\n");

	/* ---- E2 (H2): 64 KB (17-segment) S/G command returns BUSY -> resid == 65536 ---- */
	corv_sge_t sge[17];
	uint32_t paddr = 0x20000;
	for (int i = 0; i < 17; i++) {
		uint32_t len = (i == 0 || i == 16) ? 2048 : 4096;
		sge[i].addr = paddr;
		sge[i].len = len;
		paddr += len;
	}
	memcpy(g_ram + 0x3000, sge, sizeof(sge));
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | ENABLE_PT;
	scb.buf_addr = 0x3000;
	scb.buf_len = sizeof(sge); /* 136 bytes descriptor list, 65536 payload */
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	c->fault_busy = 1;
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(tsb.dev_status == 0x08 && tsb.residual_byte_count == 65536);
	c->fault_busy = 0;
	printf("[PASS] E2 (H2): 64 KB S/G BUSY reports payload residual=65536 (not 136)\n");

	/* ---- E3 (H1b): Short DATA OUT never commits via phase1 ---- */
	g_phase1_calls = 0;
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = 0x0400; /* WRITE, buffer_length=-1 -> device expects 512B */
	scb.buf_addr = 0x12000;
	scb.buf_len = 256; /* Host only supplies 256 bytes! */
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x2a; /* WRITE(10) */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(g_phase1_calls == 0);
	assert(tsb.cmd_error == 0x22 && tsb.residual_byte_count == 256);
	printf("[PASS] E3 (H1b): Short DATA OUT (256B < 512B) rejected without phase1 commit\n");

	/* ---- E4 (F5): Pending SCB completion + ABORT silently dropped (single IRQ) ---- */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400;
	scb.buf_addr = 0x11000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c); /* 0x10 pending in ISR */
	corv_io_writel(0, CMD_ABORT, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c); /* Rev 0x77: silently dropped! */
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	/* NO second 0xA0 interrupt may be pending! */
	assert(!(c->status & STATUS_IRQ) && g_irq_level == 0);
	printf("[PASS] E4 (F5): Pending 0x10 + IM_ABORT emits 1 IRQ only (0xA0 silently dropped)\n");

	/* ---- E5 (R3): Short DATA OUT WITHOUT SUPPRESS_SHORT never commits ---- */
	g_phase1_calls = 0;
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = 0x0000; /* WRITE, SUPPRESS_SHORT CLEAR */
	scb.buf_addr = 0x12000;
	scb.buf_len = 256; /* Host supplies 256B for 512B WRITE(10) */
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x2a; /* WRITE(10) */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(g_phase1_calls == 0);
	assert(tsb.cmd_error == 0x22 && tsb.residual_byte_count == 256);
	printf("[PASS] E5 (R3): Short DATA OUT without SUPPRESS_SHORT rejected without phase1 commit\n");

	/* ---- E6: Busy LDN receiving a second SCB preserves original pending command ---- */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400;
	scb.buf_addr = 0x11000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28; /* READ(10) */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(c->ldn[0].active == 1 && c->active_count == 1);

	/* Second SCB submitted to busy LDN 0 must fail with IRQ_TYPE_SEQ_ERR */
	corv_scb_t scb2;
	memset(&scb2, 0, sizeof(scb2));
	scb2.command = CMD_SEND_OTHER_SCSI;
	scb2.enable = 0x0400;
	scb2.buf_addr = 0x12000;
	scb2.buf_len = 512;
	scb2.tsb_addr = 0x2100;
	scb2.u2.cdb[0] = 0x2a; /* WRITE(10) */
	memcpy(g_ram + 0x180, &scb2, sizeof(scb2));
	corv_io_writel(0, 0x180, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SEQ_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2100, sizeof(tsb));
	assert(tsb.cmd_error == 0x13 && tsb.last_scb_addr == 0x180);
	assert(c->ldn[0].active == 1 && c->active_count == 1);
	assert(c->ldn[0].pending_scb_addr == 0x100 && c->ldn[0].pending_scb.u2.cdb[0] == 0x28);

	/* Original pending READ(10) still completes cleanly */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(tsb.last_scb_addr == 0x100 && tsb.residual_byte_count == 0);
	assert(c->ldn[0].active == 0 && c->active_count == 0);
	printf("[PASS] E6: Busy LDN rejects second SCB with SEQ_ERR (0xF0) and preserves pending cmd\n");

	/* ---- E7 (R7): Disable POS2 / BCR DMA with pending read -> zero guest memory writes ---- */
	g_phase1_calls = 0;
	memset(g_ram + 0x15000, 0x00, 512);
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400;
	scb.buf_addr = 0x15000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28; /* READ(10) fills 0x77 if executed */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(c->callback_timer.active == 1 && c->ldn[0].active == 1);

	/* Clear BCR DMA enable AND POS2 Card Enable */
	corv_io_writeb(5, 0, c);
	corv_mca_write(2, 0x00, c);
	assert(c->callback_timer.active == 0 && c->active_count == 0);
	assert(c->ldn[0].active == 0 && g_irq_level == 0);
	/* Even a spurious callback invocation must NOT modify guest RAM or invoke phase1 */
	corv_timer_callback(c);
	assert(g_ram[0x15000] == 0x00 && g_ram[0x151ff] == 0x00 && g_phase1_calls == 0);

	/* Re-enable slot & reset; clear default LDNs via REMOVE_ALL before ASSIGN */
	corv_mca_write(2, 0x01, c);
	corv_io_writeb(5, CTRL_RESET, c);
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	assert(corv_io_readb(6, c) == CORV_LDN_HBA);
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	corv_io_writel(0, CMD_ASSIGN | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (4u << 20) | (0u << 24), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_io_writeb(5, 0, c); /* BCR DMA disabled while POS2 still enabled */
	corv_timer_callback(c);
	assert(g_ram[0x15000] == 0x00 && g_ram[0x151ff] == 0x00 && g_phase1_calls == 0);
	/* Cleanly abort & re-enable DMA/IRQ for E8/E9 */
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	corv_io_writel(0, CMD_ABORT, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	printf("[PASS] E7 (R7): POS2 disable & BCR DMA=0 halt pending DMA with zero guest RAM writes\n");

	/* ---- E8 (R8a): SET_LDN against active write preserves original target ---- */
	memset(g_ram + 0x16000, 0x42, 512);
	memset(disk_sc.temp_buffer, 0x00, 512);
	memset(disk5_sc.temp_buffer, 0x00, 512);
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = 0x0400; /* WRITE(10) */
	scb.buf_addr = 0x16000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x2a;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(c->ldn[0].active == 1);

	/* Attempt to redirect active LDN 0 from target 4 -> target 5 */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (5u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[0].mapped == 1 && c->ldn[0].target == 4);

	/* Complete queued write: must hit target 4, NEVER target 5 */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(disk_sc.temp_buffer[0] == 0x42 && disk_sc.temp_buffer[511] == 0x42);
	assert(disk5_sc.temp_buffer[0] == 0x00 && disk5_sc.temp_buffer[511] == 0x00);
	printf("[PASS] E8 (R8a): SET_LDN against active write rejected; original target 4 preserved\n");

	/* ---- E9 (F2): REMOVE_ALL fails 0xCF while ANY LDN active; wipes ALL 0..14 when idle ---- */
	/* Also map LDN 1 -> target 5 so we verify REMOVE_ALL wipes multiple LDNs */
	corv_io_writel(0, CMD_ASSIGN | (1u << 16) | (5u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	/* Duplicate (bus 0, target 4, lun 0) on LDN 2 must fail 0xEF */
	corv_io_writel(0, CMD_ASSIGN | (2u << 16) | (4u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	/* Own adapter ID (7) must fail 0xEF; reserved bits 30:29 must fail 0xCF */
	corv_io_writel(0, CMD_ASSIGN | (2u << 16) | (7u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	corv_io_writel(0, CMD_ASSIGN | (2u << 16) | (3u << 20) | 0x20000000u, c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | 0x0400;
	scb.buf_addr = 0x11000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(c->ldn[0].active == 1);

	/* REMOVE_ALL (bit 23 = 1) even naming idle LDN 1 MUST fail 0xCF while LDN 0 active! */
	corv_io_writel(0, CMD_ASSIGN | (1u << 16) | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[0].mapped == 1 && c->ldn[1].mapped == 1 && c->ldn[0].active == 1);

	/* Direct SET overwrite on idle LDN 1 while LDN 0 is active MUST succeed (0xAF) */
	corv_io_writel(0, CMD_ASSIGN | (1u << 16) | (5u << 20) | (1u << 24), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[1].mapped == 1 && c->ldn[1].target == 5 && c->ldn[1].lun == 1);

	/* Pending command completes cleanly, then REMOVE_ALL wipes BOTH LDN 0 and LDN 1 */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[0].mapped == 0 && c->ldn[1].mapped == 0);
	printf("[PASS] E9 (F2): REMOVE_ALL rejected (0xCF) while busy, wipes 0..14 when idle; direct overwrite OK\n");

	/* ---- E10 (R15): Three-LDN interrupt fairness (FIFO prevents LDN 2 starvation) ---- */
	corv_raise_irq(c, 0, IRQ_TYPE_SCB_COMPLETE);
	corv_raise_irq(c, 1, IRQ_TYPE_SCB_COMPLETE);
	corv_raise_irq(c, 2, IRQ_TYPE_SCB_COMPLETE);
	int ldn_hits[3] = { 0, 0, 0 };
	int ldn2_first_eoi = -1;
	for (int k = 0; k < 1000; k++) {
		assert(c->status & STATUS_IRQ);
		uint8_t isr = corv_io_readb(6, c);
		int ldn = isr & 0x0f;
		assert((isr & 0xf0) == IRQ_TYPE_SCB_COMPLETE && ldn >= 0 && ldn <= 2);
		ldn_hits[ldn]++;
		if (ldn == 2 && ldn2_first_eoi < 0)
			ldn2_first_eoi = k;
		corv_io_writeb(4, (uint8_t)(ATTN_EOI | ldn), c);
		/* Continuously replenish lower LDNs 0 and 1 on every EOI */
		if (ldn == 0 || ldn == 1)
			corv_raise_irq(c, ldn, IRQ_TYPE_SCB_COMPLETE);
	}
	/* Drain the 2 remaining replenished completions (LDN 0 and LDN 1) */
	while (c->status & STATUS_IRQ) {
		uint8_t isr = corv_io_readb(6, c);
		corv_io_writeb(4, (uint8_t)(ATTN_EOI | (isr & 0x0f)), c);
	}
	assert(ldn2_first_eoi == 2 && ldn_hits[2] == 1 && g_irq_level == 0);
	printf("[PASS] E10 (R15): Three-LDN FIFO interrupt delivery serves LDN 2 on EOI #2 (zero starvation)\n");

	/* ---- E11 (F5): Queued SCB completion behind another LDN silently drops late ABORT ---- */
	corv_raise_irq(c, 0, IRQ_TYPE_SCB_COMPLETE); /* Active in irq_status */
	corv_raise_irq(c, 1, IRQ_TYPE_SCB_COMPLETE); /* Queued behind LDN 0 */
	/* Submit ABORT on LDN 1 while LDN 1's 0x11 completion is still queued */
	corv_io_writel(0, CMD_ABORT, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 1, c);
	/* First active interrupt is still LDN 0 */
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	/* Next MUST be LDN 1's original SCB_COMPLETE (0x11), NOT overwritten by 0xA1 */
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 1));
	corv_io_writeb(4, ATTN_EOI | 1, c);
	/* Rev 0x77: NO trailing 0xA1 queued; interrupt line deasserted cleanly */
	assert(!(c->status & STATUS_IRQ) && g_irq_level == 0);
	printf("[PASS] E11 (F5): Queued LDN 1 completion (0x11) preserved & late ABORT silently dropped\n");

	/* ---- E12 (F1): GET_POS_INFO returns exact Rev 0x77 layout ---- */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_POS_INFO;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0x5000;
	scb.buf_len = 256;
	scb.tsb_addr = 0x2000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	corv_pos_info_t pi;
	memcpy(&pi, g_ram + 0x5000, sizeof(pi));
	assert(pi.pos_id == 0x8efc && pi.int_level == 0x0e &&
	    pi.connector_size == 0x0077 && pi.num_luns == 0x20 &&
	    pi.num_puns == 0x1e && pi.pacing_factor == 0x64 &&
	    pi.num_ldns == 0x10 && pi.eoi_off == 0x01 && pi.max_busy == 0x1e &&
	    pi.cache_stat == 0xffff && pi.pos_4b == 0x08 &&
	    pi.max_overlap == 0x00fa && pi.num_bus == 0x0001);
	printf("[PASS] E12 (F1): GET_POS_INFO returns exact Rev 0x77 constants (conn=0x0077, luns=32, puns=30)\n");

	/* ---- E13 (F3): 18-segment S/G rejected with ISR 0xE0 (no TSB); 17-segment succeeds ---- */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (4u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(g_ram + 0x2000, 0xaa, sizeof(tsb)); /* Sentinel: TSB must NOT be written */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD | ENABLE_PT;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x3000;
	scb.buf_len = 18 * (uint32_t)sizeof(corv_sge_t); /* 144 > 0x88! */
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(g_ram[0x2000] == 0xaa); /* No TSB written */

	/* 17-segment S/G (136 bytes = 0x88) succeeds cleanly */
	scb.buf_len = 17 * (uint32_t)sizeof(corv_sge_t);
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	printf("[PASS] E13 (F3): 18-seg S/G rejected (ISR 0xE0, no TSB); 17-seg S/G succeeds\n");

	/* ---- E14 (F4): Dual-bus Bit 28 routes Bus 0 target 4 vs Bus 1 target 4 independently ---- */
	corv_io_writel(0, CMD_ASSIGN | (1u << 16) | (4u << 20) | (1u << 28), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x14000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c); /* Bus 0 target 4 -> 0x77 */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(g_ram[0x14000] == 0x77);

	scb.buf_addr = 0x14800;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 1, c); /* Bus 1 target 4 -> 0xBB */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 1));
	corv_io_writeb(4, ATTN_EOI | 1, c);
	assert(g_ram[0x14800] == 0xbb);
	printf("[PASS] E14 (F4): Dual-bus ASSIGN bit 28 isolates Bus 0 (0x77) vs Bus 1 (0xBB) target 4\n");

	/* ---- E15 (F6): 0x241F rejects CDB > 12, odd CDB len, and Group 2 with cdb_len == 0 ---- */
	memset(g_ram + 0x2000, 0xcc, sizeof(tsb));
	scb.lba_or_cdblen = 16; /* > 12 */
	scb.u2.cdb[0] = 0x88;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);

	scb.lba_or_cdblen = 7; /* Odd explicit CDB length */
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);

	scb.lba_or_cdblen = 0; /* Group 2 opcode (0x40..0x5F) with cdb_len == 0 */
	scb.u2.cdb[0] = 0x43;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(g_ram[0x2000] == 0xcc); /* No TSB written on any 0xE0 rejection */
	printf("[PASS] E15 (F6): 0x241F rejects CDB>12, odd CDB len, and Group 2 cdb_len=0 (ISR 0xE0, no TSB)\n");

	/* ---- E16 (Tier 1): CMD_RESET (0x0400) on target LDN & LDN 0xF (Soft Adapter Reset) ---- */
	/* Unassigned LDN 5 -> 0xC5 with last_cmd_error=0x0A */
	c->last_cmd_error = 0;
	corv_io_writel(0, CMD_RESET, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 5, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | 5));
	corv_io_writeb(4, ATTN_EOI | 5, c);
	assert(c->last_cmd_error == 0x0a);

	/* Map LDN 2 -> Bus 0 target 5; establish sync_negotiated on target 4 and target 5 */
	corv_io_writel(0, CMD_ASSIGN | (2u << 16) | (5u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI; /* NO_SYNC clear -> sets sync_negotiated */
	scb.enable = ENABLE_RD;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x14000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 2, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 2));
	corv_io_writeb(4, ATTN_EOI | 2, c);
	assert(c->sync_negotiated[0][4] == 1 && c->sync_negotiated[0][5] == 1);

	/* Queue active SCBs on BOTH LDN 0 and LDN 2; Device Reset LDN 0 only */
	memset(g_ram + 0x2000, 0x55, sizeof(tsb)); /* Sentinel: Device Reset writes NO TSB */
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 2, c);
	assert(c->active_count == 2 && c->ldn[0].active && c->ldn[2].active);

	corv_io_writel(0, CMD_RESET, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(!c->ldn[0].active && c->ldn[2].active && c->active_count == 1);
	assert(c->sync_negotiated[0][4] == 0 && c->sync_negotiated[0][5] == 1);
	assert(g_ram[0x2000] == 0x55); /* No TSB written */

	/* LDN 2 still completes normally */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 2));
	corv_io_writeb(4, ATTN_EOI | 2, c);
	assert(c->active_count == 0);

	/* Now test Soft Adapter Reset (0x0400 on LDN 0xF): cancels all, clears irq_queue, keeps mappings */
	c->sync_negotiated[0][4] = 1;
	c->sync_negotiated[0][5] = 1;
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 2, c);
	corv_raise_irq(c, 1, IRQ_TYPE_SCB_COMPLETE); /* Pending ISR + queued IRQ to flush */
	corv_raise_irq(c, 3, IRQ_TYPE_SCB_COMPLETE);
	assert(c->active_count == 2 && c->irq_q_count == 1);

	corv_io_writel(0, CMD_RESET, c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	assert(c->irq_q_count == 0);
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(!(c->status & STATUS_IRQ) && g_irq_level == 0);
	assert(!c->ldn[0].active && !c->ldn[2].active && c->active_count == 0);
	assert(!c->callback_timer.active);
	assert(c->sync_negotiated[0][4] == 0 && c->sync_negotiated[0][5] == 0);
	assert(c->ldn[0].mapped == 1 && c->ldn[0].target == 4 &&
	       c->ldn[2].mapped == 1 && c->ldn[2].target == 5);
	printf("[PASS] E16 (Tier 1): CMD_RESET (0x0400) single-LDN & Soft Adapter Reset (0xAF) verified\n");

	/* ---- E17 (Tier 1): CMD_FEATURE_CTRL (0x040C) sync clear, Separate reject 0xEF & Combined clamp ---- */
	/* Establish sync_negotiated on target 4 */
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(c->sync_negotiated[0][4] == 1);

	/* Separate Mode with pos4b & 0x04 == 0: ext_rate=0 (<3) MUST reject with 0xEF */
	assert(c->separate_bus == 1 && (c->pos_regs[7] & 0x04) == 0);
	corv_io_writel(0, CMD_FEATURE_CTRL | (60u << 16) | (0u << 29), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->sync_negotiated[0][4] == 1); /* Rejected cmd did not mutate state */

	/* Separate Mode with ext_rate=3: succeeds (0xAF), updates timeouts, clears sync_negotiated */
	corv_io_writel(0, CMD_FEATURE_CTRL | (60u << 16) | (3u << 29), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->global_timeout == 60 && c->ldn[0].timeout == 60 &&
	       c->ext_sync_rate == 3 && c->sync_negotiated[0][4] == 0);

	/* Combined Mode (pos4b = 0x00): ext_rate=1 (<3) clamps to 3, clears sync, posts 0xAF */
	c->sync_negotiated[0][4] = 1;
	corv_mca_write(7, 0x00, c);
	corv_io_writel(0, CMD_FEATURE_CTRL | (50u << 16) | (1u << 29), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->global_timeout == 50 && c->ext_sync_rate == 3 &&
	       c->sync_negotiated[0][4] == 0);

	/* Per-LDN FEATURE_CTRL on LDN 0 updates only LDN 0 timeout and posts 0xA0 */
	corv_io_writel(0, CMD_FEATURE_CTRL | (90u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(c->ldn[0].timeout == 90 && c->global_timeout == 50);
	printf("[PASS] E17 (Tier 1): CMD_FEATURE_CTRL (0x040C) sync clear, Separate 0xEF reject & Combined clamp\n");

	/* ---- E18 (Tier 2): GET_POS_INFO VPD1 + SCB 0x07 HBA TSB readback on rejected ASSIGN/FEATURE_CTRL ---- */
	corv_mca_write(7, 0x08, c); /* Restore Separate Mode */
	memset(g_ram + 0x5000, 0xaa, 256);
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_POS_INFO;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0x5000;
	scb.buf_len = 256;
	scb.tsb_addr = 0x2000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	static const char expected_vpd[] = "VPD1 IBM SCSI-2 F/W CORVETTE REV77";
	assert(memcmp(g_ram + 0x5020, expected_vpd, sizeof(expected_vpd) - 1) == 0);
	for (size_t off = 0x20 + sizeof(expected_vpd) - 1; off < 256; off++)
		assert(g_ram[0x5000 + off] == 0);

	/* Rejected self-ID ASSIGN (target 7 -> 0xEF) populates hba_tsb with cmd_error=0x09 */
	corv_io_writel(0, CMD_ASSIGN | (3u << 16) | (7u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(g_ram + 0x6000, 0, sizeof(tsb));
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_COMPLETE;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0x6000;
	scb.buf_len = sizeof(corv_tsb_t);
	scb.tsb_addr = 0x6000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	memcpy(&tsb, g_ram + 0x6000, sizeof(tsb));
	assert(tsb.cmd_error == 0x09 && tsb.end_status != 0 && tsb.reserved2 != 0);

	/* Verify buf_addr == 0 falls back to tsb_addr and LDN 0xF ASSIGN records cmd_error=0x13 */
	corv_io_writel(0, CMD_ASSIGN | (0xfu << 16) | (4u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(g_ram + 0x6100, 0, sizeof(tsb));
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_COMPLETE;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0;
	scb.tsb_addr = 0x6100;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	memcpy(&tsb, g_ram + 0x6100, sizeof(tsb));
	assert(tsb.cmd_error == 0x13 && tsb.end_status != 0 && tsb.reserved2 != 0);

	/* Verify rejected Separate Mode fast FEATURE_CTRL records cmd_error=0x01 */
	corv_io_writel(0, CMD_FEATURE_CTRL | (45u << 16) | (0u << 29), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(g_ram + 0x6200, 0, sizeof(tsb));
	scb.buf_addr = 0x6200;
	scb.buf_len = sizeof(corv_tsb_t);
	scb.tsb_addr = 0x6200;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	memcpy(&tsb, g_ram + 0x6200, sizeof(tsb));
	assert(tsb.cmd_error == 0x01 && tsb.end_status != 0 && tsb.reserved2 != 0);
	printf("[PASS] E18 (Tier 2): GET_POS_INFO VPD1 & SCB 0x07 HBA TSB readback (0x09/0x13/0x01) verified\n");

	/* ---- E19 (Tier 3): CMD_DMA_PACING (0x040D) + GET_POS_INFO +0x0A + CMD_GET_LDN_MAP (0x2A) ---- */
	/* Verify default pacing_factor == 0x64 (100%) in struct and GET_POS_INFO +0x0A */
	assert(c->pacing_factor == 0x64);
	memset(g_ram + 0x5000, 0xaa, 256);
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_POS_INFO;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0x5000;
	scb.buf_len = 256;
	scb.tsb_addr = 0x2000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(g_ram[0x5000 + 0x0a] == 0x64);

	/* Out-of-range DMA_PACING (< 0x19 and > 0x64) rejected with 0xEF & hba_tsb cmd_error=0x01 */
	corv_io_writel(0, CMD_DMA_PACING | (0x18u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->pacing_factor == 0x64 && c->hba_tsb.cmd_error == 0x01);

	corv_io_writel(0, CMD_DMA_PACING | (0x65u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->pacing_factor == 0x64 && c->hba_tsb.cmd_error == 0x01);

	/* Valid DMA_PACING (50 = 0x32, 25 = 0x19, 100 = 0x64) -> 0xAF & reflected at GET_POS_INFO +0x0A */
	corv_io_writel(0, CMD_DMA_PACING | (0x32u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->pacing_factor == 0x32 && c->hba_tsb.cmd_error == 0x00);

	memset(g_ram + 0x5000, 0xaa, 256);
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(g_ram[0x5000 + 0x0a] == 0x32);

	corv_io_writel(0, CMD_DMA_PACING | (0x19u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->pacing_factor == 0x19);

	corv_io_writel(0, CMD_DMA_PACING | (0x64u << 16), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->pacing_factor == 0x64);

	/* CMD_GET_LDN_MAP (0x1c2a): bad buf_len (!= 32) & PT=1 rejected with 0xEF, no TSB written */
	memset(g_ram + 0x2000, 0x5a, sizeof(corv_tsb_t));
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_GET_LDN_MAP;
	scb.enable = ENABLE_RD;
	scb.buf_addr = 0x5200;
	scb.buf_len = 30; /* != 32 */
	scb.tsb_addr = 0x2000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	for (size_t k = 0; k < sizeof(corv_tsb_t); k++)
		assert(g_ram[0x2000 + k] == 0x5a);

	scb.buf_len = 34; /* != 32 */
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	scb.enable = ENABLE_RD | ENABLE_PT;
	scb.buf_len = 32;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* Clear all LDNs, assign Bus 0 & Bus 1 Wide/LUN mappings, and verify exact 32-byte LE layout */
	corv_io_writel(0, CMD_ASSIGN | (1u << 23), c); /* REMOVE ALL */
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* LDN 0 -> Bus 0, target 4, LUN 0 */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (4u << 20) | (0u << 24), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* LDN 2 -> Bus 0, target 11 (8+3), LUN 3 */
	corv_io_writel(0, CMD_ASSIGN | (2u << 16) | (3u << 20) | (3u << 24) | (1u << 27), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* LDN 14 -> Bus 1, target 12 (8+4), LUN 5 */
	corv_io_writel(0, CMD_ASSIGN | (14u << 16) | (4u << 20) | (5u << 24) | (1u << 27) | (1u << 28), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	memset(g_ram + 0x5200, 0xaa, 32);
	scb.enable = ENABLE_RD;
	scb.buf_len = 32;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_SCB | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	uint16_t map_out[16];
	for (int k = 0; k < 16; k++)
		map_out[k] = (uint16_t)(g_ram[0x5200 + k * 2] |
		    ((uint16_t)g_ram[0x5200 + k * 2 + 1] << 8));
	assert(map_out[0] == (0x8000u | 4u));
	assert(map_out[1] == 0x0000u);
	assert(map_out[2] == (0x8000u | (3u << 4) | 11u));
	for (int k = 3; k < 14; k++)
		assert(map_out[k] == 0x0000u);
	assert(map_out[14] == (0x8000u | 0x0100u | (5u << 4) | 12u));
	assert(map_out[15] == (uint16_t)(0x8000u | 0x00f0u | (c->adapter_id[0] & 0x0f)));
	printf("[PASS] E19 (Tier 3): CMD_DMA_PACING validation/GET_POS_INFO +0x0A & CMD_GET_LDN_MAP (0x2A) verified\n");

	/* ---- E20 (H4a/c): Pending target IRQ drops late CMD_RESET & pre-EOI SCB submissions ---- */
	corv_raise_irq(c, 0, IRQ_TYPE_SCB_COMPLETE); /* 0x10 in ISR */
	corv_raise_irq(c, 2, IRQ_TYPE_SCB_COMPLETE); /* 0x12 queued in FIFO */
	/* Late CMD_RESET on LDN 2 while 0x12 is queued must be silently dropped */
	corv_io_writel(0, CMD_RESET, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 2, c);
	/* Pre-EOI SCB submission on LDN 0 while 0x10 is held must also be silently dropped */
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x11000;
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(!c->ldn[0].active);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 2));
	corv_io_writeb(4, ATTN_EOI | 2, c);
	assert(!(c->status & STATUS_IRQ) && g_irq_level == 0);
	printf("[PASS] E20 (H4a/c): Pending target IRQ drops late CMD_RESET & pre-EOI SCB (zero duplicate 0xA0)\n");

	/* ---- E21 (H4b): 64-bit S/G wraparound / >=16MB xfer & 16-bit slot >=16MB DMA rejected (0xE0) ---- */
	g_phase1_calls = 0;
	corv_sge_t wrap_sge[2] = {
		{ .addr = 0x10000, .len = 0x80000100u },
		{ .addr = 0x10200, .len = 0x80000100u } /* u64=0x100000200, u32 wraps to 512 */
	};
	memcpy(g_ram + 0x3000, wrap_sge, sizeof(wrap_sge));
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_PT;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x3000;
	scb.buf_len = sizeof(wrap_sge);
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x2a;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0) && g_phase1_calls == 0);
	corv_io_writeb(4, ATTN_EOI | 0, c);

	/* 16-bit MCA slot rejects >=16MB buffer address with 0xE0 & last_cmd_error=0x0c */
	c->is_16bit_slot = 1;
	c->last_cmd_error = 0;
	memset(&scb, 0, sizeof(scb));
	scb.command = CMD_SEND_OTHER_SCSI;
	scb.enable = ENABLE_RD;
	scb.lba_or_cdblen = 10;
	scb.buf_addr = 0x01000000u; /* 16 MB boundary */
	scb.buf_len = 512;
	scb.tsb_addr = 0x2000;
	scb.u2.cdb[0] = 0x28;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0) && c->last_cmd_error == 0x0c);
	corv_io_writeb(4, ATTN_EOI | 0, c);
	c->is_16bit_slot = 0;
	printf("[PASS] E21 (H4b): 64-bit S/G wraparound/>=16MB & 16-bit slot >=16MB DMA rejected (0xE0)\n");

	/* ---- E22 (H4c): Mismatched ATTN_EOI, shared-tsb_addr 0xF0 protection & CMD_ASSIGN non-HBA reject ---- */
	/* CMD_ASSIGN on target LDN 0 (not 0xF) rejected with 0xE0 */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (4u << 20), c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);

	/* Duplicate SCB sharing tsb_addr=0x2000 raises 0xF0 WITHOUT clobbering active TSB */
	memset(g_ram + 0x2000, 0x00, sizeof(corv_tsb_t));
	scb.buf_addr = 0x11000;
	memcpy(g_ram + 0x100, &scb, sizeof(scb));
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	corv_io_writel(0, 0x100, c);
	corv_io_writeb(4, ATTN_LONG_SCB | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SEQ_ERR | 0));
	memcpy(&tsb, g_ram + 0x2000, sizeof(tsb));
	assert(tsb.cmd_error == 0x00); /* Active TSB untouched! */
	/* Wrong-LDN EOI (LDN 5) must NOT pop LDN 0's 0xF0 */
	corv_io_writeb(4, ATTN_EOI | 5, c);
	assert((c->status & STATUS_IRQ) && corv_io_readb(6, c) == (IRQ_TYPE_SEQ_ERR | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	printf("[PASS] E22 (H4c): Wrong-LDN EOI ignored, shared-TSB 0xF0 protected & non-HBA ASSIGN rejected\n");

	/* ---- E23 (F7): Transient 0x3F -> 0x0F POST FIFO sequence on BCR hardware reset ---- */
	c->fault_transient_post_3f = 1;
	corv_io_writeb(5, CTRL_RESET, c);
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	assert((c->status & STATUS_IRQ) && corv_io_readb(6, c) == (IRQ_TYPE_BUS_FAULT | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert((c->status & STATUS_IRQ) && corv_io_readb(6, c) == (IRQ_TYPE_NONE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(!(c->status & STATUS_IRQ));
	c->fault_transient_post_3f = 0;
	printf("[PASS] E23 (F7): Transient 0x3F -> 0x0F POST FIFO sequence verified across EOI\n");

	corv_close(c);
	printf("ALL 23 PRODUCTION EMULATOR REGRESSION TESTS PASSED.\n");
	return 0;
}
