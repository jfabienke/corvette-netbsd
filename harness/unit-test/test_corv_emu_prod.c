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
} device_t;

typedef struct { uint8_t temp_buffer[65536]; } scsi_common_t;
typedef struct {
	int present;
	int phase;
	int status;
	int32_t buffer_length;
	uint8_t last_lun;
	scsi_common_t *sc;
} scsi_device_t;

static scsi_device_t scsi_devices[2][16];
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
static uint8_t scsi_get_bus(void) { return 0; }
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
		memset(dev->sc->temp_buffer, 0x77, (size_t)len);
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
	static scsi_common_t disk_sc, disk5_sc;
	memset(&scsi_devices, 0, sizeof(scsi_devices));
	memset(g_ram, 0, sizeof(g_ram));
	scsi_devices[0][4].present = 1;
	scsi_devices[0][4].sc = &disk_sc;
	scsi_devices[0][5].present = 1;
	scsi_devices[0][5].sc = &disk5_sc;

	corvette_t *c = (corvette_t *)corv_init(&corvette_device);
	corv_mca_write(2, 0x01, c); /* Enable MCA slot (POS2 bit 0) */
	corv_io_writeb(5, CTRL_RESET, c);
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	assert(corv_io_readb(6, c) == CORV_LDN_HBA);
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);

	/* Map LDN 0 -> target 4, lun 2 */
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

	/* ---- E4: Pending SCB completion + ABORT sequences 0x10 then 0xA0 ---- */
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
	corv_timer_callback(c); /* 0x10 pending */
	corv_io_writel(0, CMD_ABORT, c);
	corv_io_writeb(4, ATTN_IMM_CMD | 0, c); /* 0xA0 queued behind 0x10 */
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	printf("[PASS] E4 (C2): Production emulator sequences pending 0x10 then delayed 0xA0\n");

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

	/* Re-enable slot & reset; verify BCR DMA=0 alone also prevents DMA execution */
	corv_mca_write(2, 0x01, c);
	corv_io_writeb(5, CTRL_RESET, c);
	corv_io_writeb(5, CTRL_DMA_ENA | CTRL_IRQ_ENA, c);
	assert(corv_io_readb(6, c) == CORV_LDN_HBA);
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

	/* ---- E9 (R8b): REMOVE_LDN against active command preserves mapping until completion ---- */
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

	/* REMOVE_LDN (bit 23 = 1) against active LDN 0 must be rejected */
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_CMD_FAIL | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[0].mapped == 1 && c->ldn[0].target == 4 && c->ldn[0].active == 1);

	/* Pending command completes cleanly, then REMOVE_LDN succeeds */
	corv_timer_callback(c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_SCB_COMPLETE | 0));
	corv_io_writeb(4, ATTN_EOI | 0, c);
	corv_io_writel(0, CMD_ASSIGN | (0u << 16) | (1u << 23), c);
	corv_io_writeb(4, ATTN_IMM_CMD | CORV_LDN_HBA, c);
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | CORV_LDN_HBA));
	corv_io_writeb(4, ATTN_EOI | CORV_LDN_HBA, c);
	assert(c->ldn[0].mapped == 0);
	printf("[PASS] E9 (R8b): REMOVE_LDN against active cmd rejected; succeeds after completion\n");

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

	/* ---- E11 (R16): Queued SCB completion behind another LDN preserved when ABORT arrives ---- */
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
	/* Followed in order by LDN 1's ABORT IMM_COMPLETE (0xA1) */
	assert(corv_io_readb(6, c) == (IRQ_TYPE_IMM_COMPLETE | 1));
	corv_io_writeb(4, ATTN_EOI | 1, c);
	assert(!(c->status & STATUS_IRQ) && g_irq_level == 0);
	printf("[PASS] E11 (R16): Queued LDN 1 completion (0x11) preserved ahead of ABORT ack (0xA1)\n");

	corv_close(c);
	printf("ALL 11 PRODUCTION EMULATOR REGRESSION TESTS PASSED.\n");
	return 0;
}
