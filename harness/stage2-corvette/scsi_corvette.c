/*
 * 86Box Stage 2 Emulator: IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (MCA 0x8EFC)
 *
 * Forked from 86Box src/scsi/scsi_spock.c with Corvette-specific deltas:
 *  - MCA Adapter ID 0x8EFC (POS0=0xFC, POS1=0x8E) + extended POS (@8EFC.ADF)
 *  - 8/16/32-bit CIR I/O access + 20 MB/s Fast/Wide SCSI-2 bus
 *  - 15 target LDNs (0x0..0xE) with Corvette 32-bit IM_ASSIGN_IMM_CMD (0x040E)
 *  - IM_GET_POS_INFO (0x1C0A) returning 26-byte Corvette POS info block
 *  - Asynchronous timer-driven IM_LONG_SCB (0x40) + Send Other SCSI (0x241F)
 *    with bounded direct/S-G DMA, residual accounting, LUN patching, and ABORT
 *  - Fault injection & 1/2/3-byte concurrent write erratum assertion trap
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <86box/86box.h>
#include <86box/io.h>
#include <86box/timer.h>
#include <86box/dma.h>
#include <86box/pic.h>
#include <86box/mca.h>
#include <86box/mem.h>
#include <86box/device.h>
#include <86box/scsi.h>
#include <86box/scsi_device.h>
#include <86box/scsi_corvette.h>

#define CORV_LDN_MAX            15
#define CORV_LDN_HBA            0x0f

#define CTRL_RESET              (1 << 7)
#define CTRL_DMA_ENA            (1 << 1)
#define CTRL_IRQ_ENA            (1 << 0)

#define STATUS_CMD_FULL         (1 << 3)
#define STATUS_CMD_EMPTY        (1 << 2)
#define STATUS_IRQ              (1 << 1)
#define STATUS_BUSY             (1 << 0)

#define ATTN_IMM_CMD            0x10
#define ATTN_SCB                0x30
#define ATTN_LONG_SCB           0x40
#define ATTN_EOI                0xe0

#define ENABLE_RD               0x8000
#define ENABLE_PT               0x1000

#define CMD_RESET               0x0400
#define CMD_FEATURE_CTRL        0x040c
#define CMD_DMA_PACING          0x040d
#define CMD_ASSIGN              0x040e
#define CMD_ABORT               0x040f
#define CMD_GET_COMPLETE        0x1c07
#define CMD_GET_POS_INFO        0x1c0a
#define CMD_GET_LDN_MAP         0x1c2a
#define CMD_SEND_OTHER_SCSI     0x241f
#define CMD_FLAG_NO_SYNC        0x0040

#define CORV_MAX_SG             17      /* Rev 0x77 hard S/G limit (0x88 B) */
#define CORV_MAX_XFER_24BIT     0x00ffffffULL /* Cutlass 24-bit xfer limit */
#define CORV_SLOT16_DMA_LIMIT   0x01000000ULL /* 16-bit MCA 24-bit addr limit */

#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
static inline uint16_t corv_le16(uint16_t v) { return __builtin_bswap16(v); }
static inline uint32_t corv_le32(uint32_t v) { return __builtin_bswap32(v); }
#else
static inline uint16_t corv_le16(uint16_t v) { return v; }
static inline uint32_t corv_le32(uint32_t v) { return v; }
#endif

#define IRQ_TYPE_NONE           0x00
#define IRQ_TYPE_SCB_COMPLETE   0x10
#define IRQ_TYPE_BUS_FAULT      0x30
#define IRQ_TYPE_HW_FAILURE     0x70
#define IRQ_TYPE_IMM_COMPLETE   0xa0
#define IRQ_TYPE_CMD_FAIL       0xc0
#define IRQ_TYPE_CMD_ERR        0xe0
#define IRQ_TYPE_SEQ_ERR        0xf0

#ifndef SCSI_BUS_MAX
#define SCSI_BUS_MAX            9
#endif

#pragma pack(push, 1)
typedef struct {
    uint32_t addr;
    uint32_t len;
} corv_sge_t;

typedef struct {
    uint16_t command;
    uint16_t enable;
    uint32_t lba_or_cdblen;
    uint32_t buf_addr;
    uint32_t buf_len;
    uint32_t tsb_addr;
    uint32_t chain_addr;
    union {
        struct {
            uint16_t count;
            uint16_t length;
        } blk;
        uint8_t cdb[12];
    } u2;
} corv_scb_t;

typedef struct {
    uint16_t end_status;
    uint16_t retry_count;
    uint32_t residual_byte_count;
    uint32_t sg_list_element_addr;
    uint16_t status_len;
    uint8_t  dev_status;
    uint8_t  cmd_status;
    uint8_t  dev_error;
    uint8_t  cmd_error;
    uint16_t reserved2;
    uint16_t reserved3;
    uint32_t last_scb_addr;
} corv_tsb_t;

typedef struct {
    uint16_t pos_id;
    uint8_t  pos_3a;
    uint8_t  pos_2;
    uint8_t  int_level;
    uint8_t  pos_4a;
    uint16_t connector_size;
    uint8_t  num_luns;
    uint8_t  num_puns;
    uint8_t  pacing_factor;
    uint8_t  num_ldns;
    uint8_t  eoi_off;
    uint8_t  max_busy;
    uint16_t cache_stat;
    uint16_t retry_stat;
    uint8_t  pos_4b;
    uint8_t  pos_3b;
    uint8_t  pos_6;
    uint8_t  pos_5;
    uint16_t max_overlap;
    uint16_t num_bus;
} corv_pos_info_t;
#pragma pack(pop)

#define CORV_IRQ_QUEUE_SIZE 64

typedef struct {
    int        bus;
    int        target;
    int        lun;
    int        mapped;
    int        active;
    int        hung;
    uint16_t   timeout;
    int        pending_bus;
    int        pending_target;
    int        pending_lun;
    uint32_t   pending_scb_addr;
    corv_scb_t pending_scb;
} corv_ldn_state_t;

typedef struct {
    uint8_t    pos_regs[8];
    uint16_t   io_base;
    int        irq;
    int        adapter_id[2];
    int        separate_bus;
    int        is_16bit_slot;

    uint8_t    bus_id[2];
    uint8_t    basic_ctrl;
    uint8_t    status;
    uint8_t    irq_status;
    uint8_t    irq_state;
    uint32_t   cir;

    uint8_t    irq_queue[CORV_IRQ_QUEUE_SIZE];
    int        irq_q_head;
    int        irq_q_tail;
    int        irq_q_count;

    corv_ldn_state_t ldn[CORV_LDN_MAX + 1];
    int              active_count;
    int              next_ldn;
    pc_timer_t       callback_timer;

    /* Rev 0x77 feature control, DMA pacing & per-target sync state */
    uint16_t   global_timeout;
    uint8_t    ext_sync_rate;
    uint8_t    pacing_factor;
    uint8_t    sync_negotiated[2][16];
    uint8_t    last_cmd_error;
    corv_tsb_t hba_tsb;

    /* Fault-injection toggles */
    int      fault_erratum_trap;
    int      fault_check_cond;
    int      fault_busy;
    int      fault_ignore_abort;
    int      fault_ignore_dev_reset;
    int      fault_transient_post_3f;
    int      fault_inject_live;
    uint32_t fault_t4_io_count;
} corvette_t;

static int
corv_dma_range_ok(const corvette_t *c, uint32_t addr, uint32_t len)
{
    uint64_t end = (uint64_t)addr + (uint64_t)len;
    if (end > 0x100000000ULL)
        return 0;
    if (c->is_16bit_slot && (len > 0 ? end > CORV_SLOT16_DMA_LIMIT :
        (uint64_t)addr >= CORV_SLOT16_DMA_LIMIT))
        return 0;
    return 1;
}

static void
corv_dma_read_scb(uint32_t addr, corv_scb_t *scb)
{
    dma_bm_read(addr, (uint8_t *)scb, sizeof(*scb), 4);
    scb->command       = corv_le16(scb->command);
    scb->enable        = corv_le16(scb->enable);
    scb->lba_or_cdblen = corv_le32(scb->lba_or_cdblen);
    scb->buf_addr      = corv_le32(scb->buf_addr);
    scb->buf_len       = corv_le32(scb->buf_len);
    scb->tsb_addr      = corv_le32(scb->tsb_addr);
    scb->chain_addr    = corv_le32(scb->chain_addr);
}

static void
corv_dma_read_sge(uint32_t addr, corv_sge_t *sge)
{
    dma_bm_read(addr, (uint8_t *)sge, sizeof(*sge), 4);
    sge->addr = corv_le32(sge->addr);
    sge->len  = corv_le32(sge->len);
}

static void
corv_serialize_tsb(const corv_tsb_t *src, corv_tsb_t *wire)
{
    *wire = *src;
    wire->end_status           = corv_le16(src->end_status);
    wire->retry_count          = corv_le16(src->retry_count);
    wire->residual_byte_count  = corv_le32(src->residual_byte_count);
    wire->sg_list_element_addr = corv_le32(src->sg_list_element_addr);
    wire->status_len           = corv_le16(src->status_len);
    wire->reserved2            = corv_le16(src->reserved2);
    wire->reserved3            = corv_le16(src->reserved3);
    wire->last_scb_addr        = corv_le32(src->last_scb_addr);
}

static void
corv_dma_write_tsb(uint32_t addr, const corv_tsb_t *tsb)
{
    corv_tsb_t wire;
    corv_serialize_tsb(tsb, &wire);
    dma_bm_write(addr, (const uint8_t *)&wire, sizeof(wire), 4);
}

static void
corv_irq_queue_clear(corvette_t *c)
{
    c->irq_q_head = 0;
    c->irq_q_tail = 0;
    c->irq_q_count = 0;
}

static void
corv_set_hba_tsb_error(corvette_t *c, uint8_t cmd_error, uint16_t trace)
{
    memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
    c->hba_tsb.end_status = 0x0010;
    c->hba_tsb.status_len = 0x000e;
    c->hba_tsb.cmd_error  = cmd_error;
    c->hba_tsb.reserved2  = trace;
    c->last_cmd_error     = cmd_error;
}

static void
corv_rethink_irqs(corvette_t *c)
{
    if (!(c->pos_regs[2] & 0x01))
        return;

    if (c->status & STATUS_IRQ)
        return;

    if (c->irq_q_count > 0) {
        c->irq_status = c->irq_queue[c->irq_q_head];
        c->irq_q_head = (c->irq_q_head + 1) % CORV_IRQ_QUEUE_SIZE;
        c->irq_q_count--;
        c->status |= STATUS_IRQ;
        if (c->basic_ctrl & CTRL_IRQ_ENA)
            picintlevel(1 << c->irq, &c->irq_state);
    }
}

static void
corv_raise_irq(corvette_t *c, int ldn, uint8_t event)
{
    if (!(c->pos_regs[2] & 0x01))
        return;

    uint8_t entry = (uint8_t)((event & 0xf0) | (ldn & 0x0f));
    if (!(c->status & STATUS_IRQ) && c->irq_q_count == 0) {
        c->irq_status = entry;
        c->status |= STATUS_IRQ;
        if (c->basic_ctrl & CTRL_IRQ_ENA)
            picintlevel(1 << c->irq, &c->irq_state);
        return;
    }

    if (c->irq_q_count < CORV_IRQ_QUEUE_SIZE) {
        c->irq_queue[c->irq_q_tail] = entry;
        c->irq_q_tail = (c->irq_q_tail + 1) % CORV_IRQ_QUEUE_SIZE;
        c->irq_q_count++;
    }
    corv_rethink_irqs(c);
}

static int
corv_ldn_has_pending_irq(const corvette_t *c, int ldn)
{
    uint8_t target_ldn = (uint8_t)(ldn & 0x0f);
    if ((c->status & STATUS_IRQ) && (c->irq_status & 0x0f) == target_ldn)
        return 1;
    for (int i = 0; i < c->irq_q_count; i++) {
        int idx = (c->irq_q_head + i) % CORV_IRQ_QUEUE_SIZE;
        if ((c->irq_queue[idx] & 0x0f) == target_ldn)
            return 1;
    }
    return 0;
}

static void
corv_exec_get_pos_info(corvette_t *c, const corv_scb_t *scb)
{
    if (!(c->pos_regs[2] & 0x01) || !(c->basic_ctrl & CTRL_DMA_ENA))
        return;

    /* Rev 0x77 constraints: PT prohibited, buf_len in 1..256, valid DMA addr */
    if ((scb->enable & ENABLE_PT) || scb->buf_len == 0 || scb->buf_len > 256 ||
        !corv_dma_range_ok(c, scb->buf_addr, scb->buf_len)) {
        if (!corv_dma_range_ok(c, scb->buf_addr, scb->buf_len))
            c->last_cmd_error = 0x0c;
        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
        return;
    }

    uint8_t resp[256];
    memset(resp, 0, sizeof(resp));

    corv_pos_info_t pi;
    memset(&pi, 0, sizeof(pi));

    /* Exact IBM Corvette Microcode Rev 0x77 GET_POS_INFO layout */
    pi.pos_id         = corv_le16(0x8efc);
    pi.pos_3a         = c->pos_regs[3];
    pi.pos_2          = c->pos_regs[2];
    pi.int_level      = (uint8_t)c->irq;
    pi.pos_4a         = (uint8_t)((c->adapter_id[1] << 3) & 0x7e);
    pi.connector_size = corv_le16(c->is_16bit_slot ? 0x1077 : 0x0077);
    pi.num_luns       = 0x20;   /* 32 (Rev 0x77 literal constant) */
    pi.num_puns       = 0x1e;   /* 30 (15 targets x 2 buses) */
    pi.pacing_factor  = c->pacing_factor; /* DMA pacing factor (25..100%) */
    pi.num_ldns       = 0x10;   /* 16 Locate Mode LDNs */
    pi.eoi_off        = 0x01;
    pi.max_busy       = 0x1e;
    pi.cache_stat     = corv_le16(0xffff);
    pi.pos_4b         = (uint8_t)((c->pos_regs[7] & ~0x08u) |
                        (c->separate_bus ? 0x08u : 0x00u));
    pi.pos_3b         = 0x00;
    pi.pos_6          = c->pos_regs[6];
    pi.pos_5          = c->pos_regs[5];
    pi.max_overlap    = corv_le16(0x00fa); /* 250 Move Mode slots */
    pi.num_bus        = corv_le16(0x0001); /* Move Mode capability word (NOT bus count) */

    memcpy(resp, &pi, sizeof(pi));
    if (scb->buf_len > 0x20) {
        static const char vpd1[] = "VPD1 IBM SCSI-2 F/W CORVETTE REV77";
        memcpy(resp + 0x20, vpd1, sizeof(vpd1) - 1);
    }
    dma_bm_write(scb->buf_addr, resp, scb->buf_len, 4);
    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_SCB_COMPLETE);
}

static void
corv_exec_get_ldn_map(corvette_t *c, const corv_scb_t *scb)
{
    if (!(c->pos_regs[2] & 0x01) || !(c->basic_ctrl & CTRL_DMA_ENA))
        return;

    /* Rev 0x77 constraints: PT prohibited, exact 32-byte buffer, valid DMA addr */
    if ((scb->enable & ENABLE_PT) || scb->buf_len != 32u ||
        !corv_dma_range_ok(c, scb->buf_addr, 32u)) {
        if (!corv_dma_range_ok(c, scb->buf_addr, 32u))
            c->last_cmd_error = 0x0c;
        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
        return;
    }

    uint8_t map_bytes[32];
    for (int i = 0; i < CORV_LDN_MAX; i++) {
        uint16_t ent = 0;
        if (c->ldn[i].mapped) {
            ent = (uint16_t)(0x8000u |
                  (c->ldn[i].bus ? 0x0100u : 0x0000u) |
                  (((uint16_t)(c->ldn[i].lun & 0x0f)) << 4) |
                  ((uint16_t)(c->ldn[i].target & 0x0f)));
        }
        map_bytes[i * 2]     = (uint8_t)(ent & 0xffu);
        map_bytes[i * 2 + 1] = (uint8_t)(ent >> 8);
    }
    uint16_t hba_ent = (uint16_t)(0x8000u | 0x00f0u |
                       (uint16_t)(c->adapter_id[0] & 0x0f));
    map_bytes[CORV_LDN_HBA * 2]     = (uint8_t)(hba_ent & 0xffu);
    map_bytes[CORV_LDN_HBA * 2 + 1] = (uint8_t)(hba_ent >> 8);

    dma_bm_write(scb->buf_addr, map_bytes, sizeof(map_bytes), 4);
    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_SCB_COMPLETE);
}

static uint64_t
corv_calc_payload_len64(const corv_scb_t *scb)
{
    if (!(scb->enable & ENABLE_PT))
        return (uint64_t)scb->buf_len;

    uint32_t n_sge = scb->buf_len / (uint32_t)sizeof(corv_sge_t);
    uint64_t total = 0;
    for (uint32_t i = 0; i < n_sge; i++) {
        corv_sge_t sge;
        corv_dma_read_sge(scb->buf_addr + i * (uint32_t)sizeof(sge), &sge);
        total += (uint64_t)sge.len;
    }
    return total;
}

static void
corv_complete_ldn(corvette_t *c, int ldn)
{
    if (!(c->pos_regs[2] & 0x01) || !(c->basic_ctrl & CTRL_DMA_ENA))
        return;

    corv_scb_t *scb = &c->ldn[ldn].pending_scb;
    uint32_t scb_addr = c->ldn[ldn].pending_scb_addr;
    int bus = c->ldn[ldn].pending_bus;
    int target = c->ldn[ldn].pending_target;
    int lun = c->ldn[ldn].pending_lun;
    corv_tsb_t tsb;
    memset(&tsb, 0, sizeof(tsb));

    c->ldn[ldn].active = 0;
    if (c->active_count > 0)
        c->active_count--;

    uint64_t req64 = corv_calc_payload_len64(scb);
    uint32_t requested = (req64 > 0xffffffffULL) ? 0xffffffffu : (uint32_t)req64;

    if (c->fault_inject_live && bus == 0 && target == 4 &&
        (scb->u2.cdb[0] == 0x08 || scb->u2.cdb[0] == 0x0a ||
         scb->u2.cdb[0] == 0x28 || scb->u2.cdb[0] == 0x2a)) {
        if (c->fault_t4_io_count == 8) {
            pclog("CORVETTE FAULT INJECT: one-shot SCSI_BUSY on target 4 (ldn %d)\n", ldn);
            tsb.dev_status = 0x08; /* SCSI_BUSY */
            tsb.residual_byte_count = requested;
            if (scb->tsb_addr)
                corv_dma_write_tsb(scb->tsb_addr, &tsb);
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
            return;
        }
        if (c->fault_t4_io_count == 12) {
            pclog("CORVETTE FAULT INJECT: one-shot CHECK CONDITION on target 4 (ldn %d)\n", ldn);
            c->sync_negotiated[bus][target] = 0;
            tsb.dev_status = 0x02; /* SCSI_CHECK */
            tsb.residual_byte_count = requested;
            if (scb->tsb_addr)
                corv_dma_write_tsb(scb->tsb_addr, &tsb);
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
            return;
        }
    }

    if (c->fault_busy) {
        tsb.dev_status = 0x08; /* SCSI_BUSY */
        tsb.residual_byte_count = requested;
        if (scb->tsb_addr)
            corv_dma_write_tsb(scb->tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }
    if (c->fault_check_cond) {
        if (bus >= 0 && bus < 2 && target >= 0 && target < 16)
            c->sync_negotiated[bus][target] = 0;
        tsb.dev_status = 0x02; /* SCSI_CHECK */
        tsb.residual_byte_count = requested;
        if (scb->tsb_addr)
            corv_dma_write_tsb(scb->tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    uint8_t scsi_bus = (bus >= 0 && bus < 2) ? c->bus_id[bus] : 0xff;
    scsi_device_t *dev = (scsi_bus < SCSI_BUS_MAX && target >= 0 && target < 16) ?
                         &scsi_devices[scsi_bus][target] : NULL;
    if (dev == NULL || !scsi_device_present(dev)) {
        tsb.dev_error = 0x10; /* Selection timeout (Rev 0x77 spec) */
        tsb.cmd_error = 0x00;
        tsb.residual_byte_count = requested;
        tsb.last_scb_addr = scb_addr;
        if (scb->tsb_addr)
            corv_dma_write_tsb(scb->tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    /* Patch assigned LUN into CDB[1] bits 7:5 (matching scsi_spock.c) */
    uint8_t cdb[12];
    memcpy(cdb, scb->u2.cdb, sizeof(cdb));
    cdb[1] = (uint8_t)((cdb[1] & 0x1f) | ((lun & 7) << 5));

    /*
     * Always initialize dev->buffer_length to -1 before phase0 so the SCSI
     * device reports its true required transfer length (preventing 86Box's
     * scsi_disk_set_buf_len() from silently clamping DATA OUT down to a
     * short host buffer when SUPPRESS_SHORT is clear).
     */
    dev->buffer_length = -1;
    scsi_device_identify(dev, cdb[1] >> 5);
    scsi_device_command_phase0(dev, cdb);

    uint32_t transferred = 0;

    if (dev->phase == SCSI_PHASE_DATA_IN || dev->phase == SCSI_PHASE_DATA_OUT) {
        uint32_t dev_avail = (dev->buffer_length > 0) ?
                             (uint32_t)dev->buffer_length : 0;

        /*
         * Guard against committing a truncated DATA OUT write: if the host
         * supplied fewer bytes than the device expects, fail without calling
         * scsi_device_command_phase1().
         */
        if (dev->phase == SCSI_PHASE_DATA_OUT && requested < dev_avail) {
            tsb.cmd_error = 0x22; /* data underrun / short write */
            tsb.residual_byte_count = requested;
            tsb.last_scb_addr = scb_addr;
            if (scb->tsb_addr)
                corv_dma_write_tsb(scb->tsb_addr, &tsb);
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
            return;
        }

        if (scb->enable & ENABLE_PT) {
            uint32_t n_sge = scb->buf_len / (uint32_t)sizeof(corv_sge_t);
            uint32_t off = 0;
            for (uint32_t i = 0; i < n_sge; i++) {
                corv_sge_t sge;
                corv_dma_read_sge(scb->buf_addr + i * (uint32_t)sizeof(sge), &sge);
                if (off < dev_avail) {
                    uint32_t chunk = sge.len;
                    if (chunk > dev_avail - off)
                        chunk = dev_avail - off;
                    if (dev->phase == SCSI_PHASE_DATA_IN)
                        dma_bm_write(sge.addr, dev->sc->temp_buffer + off,
                                     chunk, 4);
                    else
                        dma_bm_read(sge.addr, dev->sc->temp_buffer + off,
                                    chunk, 4);
                    off += chunk;
                }
            }
            transferred = off;
        } else {
            uint32_t chunk = (requested < dev_avail) ? requested : dev_avail;
            if (chunk > 0) {
                if (dev->phase == SCSI_PHASE_DATA_IN)
                    dma_bm_write(scb->buf_addr, dev->sc->temp_buffer, chunk, 4);
                else
                    dma_bm_read(scb->buf_addr, dev->sc->temp_buffer, chunk, 4);
            }
            transferred = chunk;
        }
        scsi_device_command_phase1(dev);
    }

    if (bus >= 0 && bus < 2 && target >= 0 && target < 16) {
        if (dev->status == SCSI_STATUS_OK) {
            if (!(scb->command & CMD_FLAG_NO_SYNC))
                c->sync_negotiated[bus][target] = 1;
        } else if (dev->status == 0x02) {
            c->sync_negotiated[bus][target] = 0;
        }
    }

    tsb.dev_status = dev->status;
    tsb.residual_byte_count = (requested > transferred) ?
                              (requested - transferred) : 0;
    tsb.last_scb_addr = scb_addr;
    if (scb->tsb_addr)
        corv_dma_write_tsb(scb->tsb_addr, &tsb);

    corv_raise_irq(c, ldn, (dev->status == SCSI_STATUS_OK) ?
                   IRQ_TYPE_SCB_COMPLETE : IRQ_TYPE_CMD_FAIL);
}

static void
corv_timer_callback(void *priv)
{
    corvette_t *c = (corvette_t *)priv;

    if (!(c->pos_regs[2] & 0x01) || !(c->basic_ctrl & CTRL_DMA_ENA)) {
        timer_disable(&c->callback_timer);
        return;
    }

    int runnable = 0;
    for (int n = 0; n < CORV_LDN_MAX; n++) {
        int i = (c->next_ldn + n) % CORV_LDN_MAX;
        if (c->ldn[i].active && !c->ldn[i].hung) {
            c->next_ldn = (i + 1) % CORV_LDN_MAX;
            corv_complete_ldn(c, i);
            break;
        }
    }

    for (int i = 0; i < CORV_LDN_MAX; i++) {
        if (c->ldn[i].active && !c->ldn[i].hung) {
            runnable = 1;
            break;
        }
    }

    if (runnable && (c->pos_regs[2] & 0x01) &&
        (c->basic_ctrl & CTRL_DMA_ENA))
        timer_advance_u64(&c->callback_timer, 50 * TIMER_USEC);
    else
        timer_disable(&c->callback_timer);
}

static void
corv_submit_scb(corvette_t *c, int ldn, uint32_t scb_addr)
{
    corv_scb_t scb;
    corv_tsb_t tsb;
    memset(&tsb, 0, sizeof(tsb));

    if (!(c->pos_regs[2] & 0x01) || !(c->basic_ctrl & CTRL_DMA_ENA))
        return;

    /*
     * Rev 0x77 Sequencing Rule 2: host must write EOI for an LDN's presented
     * or queued interrupt before submitting a new SCB; submissions prior to
     * EOI are silently dropped.
     */
    if (ldn < CORV_LDN_MAX && corv_ldn_has_pending_irq(c, ldn))
        return;

    if (!corv_dma_range_ok(c, scb_addr, (uint32_t)sizeof(scb))) {
        c->last_cmd_error = 0x0c;
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
        return;
    }

    corv_dma_read_scb(scb_addr, &scb);

    if (ldn == CORV_LDN_HBA && scb.command == CMD_GET_POS_INFO) {
        corv_exec_get_pos_info(c, &scb);
        return;
    }

    if (ldn == CORV_LDN_HBA &&
        (scb.command == CMD_GET_COMPLETE || (scb.command & 0x003fu) == 0x07u)) {
        uint32_t dst = scb.buf_addr ? scb.buf_addr : scb.tsb_addr;
        uint32_t len = (scb.buf_addr && scb.buf_len > 0 &&
                        scb.buf_len < (uint32_t)sizeof(c->hba_tsb)) ?
                       scb.buf_len : (uint32_t)sizeof(c->hba_tsb);
        if (dst) {
            corv_tsb_t wire;
            if (!corv_dma_range_ok(c, dst, len)) {
                c->last_cmd_error = 0x0c;
                corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
                return;
            }
            corv_serialize_tsb(&c->hba_tsb, &wire);
            dma_bm_write(dst, (const uint8_t *)&wire, len, 4);
        }
        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_SCB_COMPLETE);
        return;
    }

    if (ldn == CORV_LDN_HBA &&
        (scb.command == CMD_GET_LDN_MAP || (scb.command & 0x003fu) == 0x2au)) {
        corv_exec_get_ldn_map(c, &scb);
        return;
    }

    if (scb.tsb_addr &&
        !corv_dma_range_ok(c, scb.tsb_addr, (uint32_t)sizeof(tsb))) {
        c->last_cmd_error = 0x0c;
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
        return;
    }

    if (ldn >= CORV_LDN_MAX || !c->ldn[ldn].mapped) {
        tsb.cmd_error = 0x10; /* selection timeout */
        if (scb.tsb_addr)
            corv_dma_write_tsb(scb.tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    if (c->ldn[ldn].active) {
        tsb.cmd_error = 0x13; /* command sequence error: LDN already busy */
        tsb.last_scb_addr = scb_addr;
        /* Never clobber the active command's TSB when sharing tsb_addr */
        if (scb.tsb_addr && scb.tsb_addr != c->ldn[ldn].pending_scb.tsb_addr)
            corv_dma_write_tsb(scb.tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_SEQ_ERR);
        return;
    }

    /*
     * Rev 0x77 Scatter-Gather & 24-bit (< 16 MB) transfer/slot DMA limits:
     *  - PT=1: buf_len non-zero, multiple of 8, <= 17 * 8 (0x88 = 136B);
     *    total 64-bit byte sum must be in 1..0x00FFFFFF (< 16 MB).
     *  - PT=0: buf_len <= 0x00FFFFFF (< 16 MB).
     *  - 16-bit MCA slot: all buffer/SGE addresses must lie below 16 MB.
     */
    uint64_t xfer_len64 = 0;
    if (scb.enable & ENABLE_PT) {
        if (scb.buf_len == 0 || (scb.buf_len & 7u) != 0 ||
            scb.buf_len > CORV_MAX_SG * (uint32_t)sizeof(corv_sge_t) ||
            !corv_dma_range_ok(c, scb.buf_addr, scb.buf_len)) {
            if (!corv_dma_range_ok(c, scb.buf_addr, scb.buf_len))
                c->last_cmd_error = 0x0c;
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
            return;
        }
        uint32_t n_sge = scb.buf_len / (uint32_t)sizeof(corv_sge_t);
        for (uint32_t i = 0; i < n_sge; i++) {
            corv_sge_t sge;
            corv_dma_read_sge(scb.buf_addr + i * (uint32_t)sizeof(sge), &sge);
            if (!corv_dma_range_ok(c, sge.addr, sge.len)) {
                c->last_cmd_error = 0x0c;
                corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
                return;
            }
            xfer_len64 += (uint64_t)sge.len;
            if (xfer_len64 > CORV_MAX_XFER_24BIT) {
                corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
                return;
            }
        }
        if (xfer_len64 == 0) {
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
            return;
        }
    } else {
        if (scb.buf_len > CORV_MAX_XFER_24BIT ||
            (scb.buf_len > 0 &&
             !corv_dma_range_ok(c, scb.buf_addr, scb.buf_len))) {
            if (scb.buf_len <= CORV_MAX_XFER_24BIT)
                c->last_cmd_error = 0x0c;
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
            return;
        }
        xfer_len64 = scb.buf_len;
    }

    /*
     * Rev 0x77 CDB length / group validation for Send Other SCSI (0x241F):
     *  - cdb_len == 0: auto-decodes ONLY Group 0 (6B), 1 (10B), 5 (12B);
     *    Group 2 and vendor groups rejected with ISR 0xE0 | ldn (no TSB).
     *  - cdb_len != 0: reject > 12 or odd lengths with ISR 0xE0 | ldn (no TSB).
     */
    if ((scb.command & ~0x00c0u) == CMD_SEND_OTHER_SCSI) {
        uint32_t cdb_len = scb.lba_or_cdblen & 0xffu;
        if (cdb_len == 0) {
            uint8_t grp = (uint8_t)(scb.u2.cdb[0] >> 5);
            if (grp != 0 && grp != 1 && grp != 5) {
                corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
                return;
            }
        } else if (cdb_len > 12u || (cdb_len & 1u) != 0) {
            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
            return;
        }
    }

    /*
     * 1/2/3-Byte Concurrent Write Erratum Trap:
     * With asynchronous timer execution, c->active_count > 0 reflects real
     * concurrent in-flight SCBs on other LDNs.
     */
    int is_write = !(scb.enable & ENABLE_RD);
    uint32_t write_len = (uint32_t)xfer_len64;
    if (c->fault_erratum_trap && is_write &&
        write_len > 0 && write_len < 4 && c->active_count > 0) {
        pclog("CORVETTE ERRATUM TRAP: %u-byte write on LDN %d with %d active!\n",
              write_len, ldn, c->active_count);
        tsb.cmd_error = 0xff;
        if (scb.tsb_addr)
            corv_dma_write_tsb(scb.tsb_addr, &tsb);
        corv_raise_irq(c, ldn, IRQ_TYPE_HW_FAILURE);
        return;
    } else if (is_write && write_len > 0 && write_len < 4) {
        pclog("CORVETTE SHORT-WRITE SERIALIZED: %u-byte DATA OUT on LDN %d (active=%d)\n",
              write_len, ldn, c->active_count);
    }

    /* Queue SCB asynchronously so concurrent in-flight SCBs & ABORT work */
    int had_runnable = 0;
    for (int i = 0; i < CORV_LDN_MAX; i++) {
        if (c->ldn[i].active && !c->ldn[i].hung) {
            had_runnable = 1;
            break;
        }
    }
    c->ldn[ldn].pending_scb = scb;
    c->ldn[ldn].pending_scb_addr = scb_addr;
    c->ldn[ldn].pending_bus = c->ldn[ldn].bus;
    c->ldn[ldn].pending_target = c->ldn[ldn].target;
    c->ldn[ldn].pending_lun = c->ldn[ldn].lun;
    c->ldn[ldn].active = 1;
    c->ldn[ldn].hung = 0;
    if (c->fault_inject_live && c->ldn[ldn].bus == 0 && c->ldn[ldn].target == 4 &&
        (scb.u2.cdb[0] == 0x08 || scb.u2.cdb[0] == 0x0a ||
         scb.u2.cdb[0] == 0x28 || scb.u2.cdb[0] == 0x2a)) {
        c->fault_t4_io_count++;
        if (c->fault_t4_io_count == 16) {
            c->ldn[ldn].hung = 1;
            pclog("CORVETTE FAULT INJECT: one-shot TIMEOUT hang on target 4 (ldn %d, awaiting ABORT)\n",
                  ldn);
        }
    }
    c->active_count++;
    if (!c->ldn[ldn].hung && !had_runnable)
        timer_set_delay_u64(&c->callback_timer, 50 * TIMER_USEC);
}

static uint8_t
corv_io_readb(uint16_t port, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    switch (port & 7) {
        case 0: case 1: case 2: case 3:
            return (uint8_t)(c->cir >> ((port & 3) * 8));
        case 5:
            return c->basic_ctrl;
        case 6:
            return c->irq_status;
        case 7:
            return c->status;
        default:
            return 0xff;
    }
}

static void
corv_io_writeb(uint16_t port, uint8_t val, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    switch (port & 7) {
        case 0: case 1: case 2: case 3: {
            int shift = (port & 3) * 8;
            c->cir = (c->cir & ~(0xffu << shift)) | ((uint32_t)val << shift);
            break;
        }
        case 4: { /* Attention */
            uint8_t req = val & 0xf0;
            int ldn = val & 0x0f;
            if (req == ATTN_EOI) {
                /*
                 * Rev 0x77 Rule 3: EOI must match the LDN holding the
                 * presented ISR. Mismatched EOI keeps the real head ISR
                 * presented and faults an active wrongly-EOI'd LDN with 0xF0.
                 */
                if (c->status & STATUS_IRQ) {
                    if ((c->irq_status & 0x0f) == ldn) {
                        c->status &= ~STATUS_IRQ;
                        picintclevel(1 << c->irq, &c->irq_state);
                        corv_rethink_irqs(c);
                    } else if (ldn < CORV_LDN_MAX && c->ldn[ldn].active) {
                        c->ldn[ldn].active = 0;
                        c->ldn[ldn].hung = 0;
                        if (c->active_count > 0)
                            c->active_count--;
                        corv_raise_irq(c, ldn, IRQ_TYPE_SEQ_ERR);
                    }
                }
            } else if (req == ATTN_IMM_CMD) {
                uint16_t cmd = (uint16_t)(c->cir & 0xffff);
                if (cmd == CMD_ASSIGN) {
                    if (ldn != CORV_LDN_HBA) {
                        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
                        break;
                    }
                    int a_rem = (c->cir >> 23) & 0x01;
                    if (a_rem) {
                        /*
                         * Rev 0x77 Bit 23 = 1: REMOVE ALL LDNs 0..14 globally.
                         * Fails with 0xCF if ANY LDN 0..14 is active.
                         */
                        int any_active = 0;
                        for (int i = 0; i < CORV_LDN_MAX; i++) {
                            if (c->ldn[i].active) {
                                any_active = 1;
                                break;
                            }
                        }
                        if (any_active) {
                            corv_set_hba_tsb_error(c, 0x08, 0x8101);
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_FAIL);
                        } else {
                            for (int i = 0; i < CORV_LDN_MAX; i++) {
                                c->ldn[i].mapped = 0;
                                c->ldn[i].target = -1;
                                c->ldn[i].bus    = 0;
                                c->ldn[i].lun    = 0;
                            }
                            memset(c->sync_negotiated, 0,
                                   sizeof(c->sync_negotiated));
                            memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_IMM_COMPLETE);
                        }
                    } else {
                        int a_ldn = (c->cir >> 16) & 0x0f;
                        int a_bus = (c->cir >> 28) & 0x01;
                        int a_pun = ((c->cir >> 20) & 0x07) |
                                    (c->separate_bus ? ((c->cir >> 24) & 0x08) : 0);
                        int a_lun = (c->cir >> 24) & 0x07;
                        int own_id = c->separate_bus ? c->adapter_id[a_bus] : c->adapter_id[0];

                        if (a_ldn >= CORV_LDN_MAX) {
                            /* Invalid LDN (0xF) -> 0xCF, cmd_error=0x13 */
                            corv_set_hba_tsb_error(c, 0x13, 0x8102);
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_FAIL);
                        } else if (c->ldn[a_ldn].active ||
                                   (c->cir & 0x60000000u) != 0) {
                            /* Active LDN or reserved bits 30:29 -> 0xCF, cmd_error=0x08 */
                            corv_set_hba_tsb_error(c, 0x08, 0x8103);
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_FAIL);
                        } else if (a_pun == own_id) {
                            /* Own adapter ID on selected bus -> 0xEF, cmd_error=0x09 */
                            corv_set_hba_tsb_error(c, 0x09, 0x8104);
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
                        } else {
                            int dup = 0;
                            for (int j = 0; j < CORV_LDN_MAX; j++) {
                                if (j != a_ldn && c->ldn[j].mapped &&
                                    c->ldn[j].bus == a_bus &&
                                    c->ldn[j].target == a_pun &&
                                    c->ldn[j].lun == a_lun) {
                                    dup = 1;
                                    break;
                                }
                            }
                            if (dup) {
                                /* Duplicate (bus, pun, lun) mapping -> 0xEF, cmd_error=0x09 */
                                corv_set_hba_tsb_error(c, 0x09, 0x8105);
                                corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
                            } else {
                                /* Directly overwrite idle LDN -> 0xAF */
                                c->ldn[a_ldn].bus    = a_bus;
                                c->ldn[a_ldn].target = a_pun;
                                c->ldn[a_ldn].lun    = a_lun;
                                c->ldn[a_ldn].mapped = 1;
                                if (a_bus >= 0 && a_bus < 2 &&
                                    a_pun >= 0 && a_pun < 16)
                                    c->sync_negotiated[a_bus][a_pun] = 0;
                                memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                                corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_IMM_COMPLETE);
                            }
                        }
                    }
                } else if (cmd == CMD_ABORT) {
                    if (ldn < CORV_LDN_MAX && corv_ldn_has_pending_irq(c, ldn)) {
                        /*
                         * Rev 0x77 single-interrupt race guarantee: if this LDN
                         * already has an ISR presented or queued in irq_queue,
                         * silently drop CMD_ABORT (do NOT enqueue 0xA0 | ldn).
                         */
                    } else if (ldn < CORV_LDN_MAX && c->ldn[ldn].active) {
                        if (c->ldn[ldn].hung && c->fault_ignore_abort) {
                            /* Fault injection: ignore ABORT so driver escalates */
                        } else {
                            if (c->ldn[ldn].hung)
                                pclog("CORVETTE FAULT INJECT: ABORT received on hung LDN %d\n", ldn);
                            c->ldn[ldn].active = 0;
                            c->ldn[ldn].hung = 0;
                            if (c->active_count > 0)
                                c->active_count--;
                            if (c->active_count == 0)
                                timer_disable(&c->callback_timer);
                            corv_raise_irq(c, ldn, IRQ_TYPE_IMM_COMPLETE);
                        }
                    } else {
                        corv_raise_irq(c, ldn, IRQ_TYPE_IMM_COMPLETE);
                    }
                } else if (cmd == CMD_RESET) {
                    if (ldn == CORV_LDN_HBA) {
                        /*
                         * Soft Adapter Reset (0x0400 on LDN 0xF):
                         * Cancel all active LDNs 0..14 without emitting
                         * per-LDN error IRQs, clear irq_queue and pending ISR,
                         * clear per-LDN sync_negotiated flags, preserve LDN
                         * mappings, and post 0xAF.
                         */
                        timer_disable(&c->callback_timer);
                        c->active_count = 0;
                        for (int i = 0; i < CORV_LDN_MAX; i++) {
                            c->ldn[i].active = 0;
                            c->ldn[i].hung = 0;
                        }
                        corv_irq_queue_clear(c);
                        c->status &= ~STATUS_IRQ;
                        c->irq_status = 0;
                        picintclevel(1 << c->irq, &c->irq_state);
                        memset(c->sync_negotiated, 0, sizeof(c->sync_negotiated));
                        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_IMM_COMPLETE);
                    } else if (ldn < CORV_LDN_MAX) {
                        /* Device Reset (0x0400 on target LDN 0..14) */
                        if (corv_ldn_has_pending_irq(c, ldn)) {
                            /*
                             * Rev 0x77 single-interrupt guarantee: if this LDN
                             * already completed into ISR/irq_queue, drop late
                             * CMD_RESET so no duplicate 0xA0 | ldn is queued.
                             */
                        } else if (!c->ldn[ldn].mapped) {
                            c->last_cmd_error = 0x0a; /* Unassigned LDN */
                            corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
                        } else if (c->ldn[ldn].active && c->ldn[ldn].hung &&
                                   c->fault_ignore_dev_reset) {
                            /* Fault injection: ignore Device Reset so driver escalates */
                        } else {
                            if (c->ldn[ldn].active) {
                                c->ldn[ldn].active = 0;
                                c->ldn[ldn].hung = 0;
                                if (c->active_count > 0)
                                    c->active_count--;
                                int runnable = 0;
                                for (int i = 0; i < CORV_LDN_MAX; i++) {
                                    if (c->ldn[i].active && !c->ldn[i].hung) {
                                        runnable = 1;
                                        break;
                                    }
                                }
                                if (!runnable)
                                    timer_disable(&c->callback_timer);
                            }
                            int b = c->ldn[ldn].bus;
                            int t = c->ldn[ldn].target;
                            if (b >= 0 && b < 2 && t >= 0 && t < 16)
                                c->sync_negotiated[b][t] = 0;
                            corv_raise_irq(c, ldn, IRQ_TYPE_IMM_COMPLETE);
                        }
                    }
                } else if (cmd == CMD_FEATURE_CTRL) {
                    uint16_t timeout_s = (uint16_t)((c->cir >> 16) & 0x1fffu);
                    uint8_t  ext_rate  = (uint8_t)((c->cir >> 29) & 0x07u);
                    if (ldn == CORV_LDN_HBA) {
                        uint8_t pos4b = (uint8_t)((c->pos_regs[7] & ~0x08u) |
                                        (c->separate_bus ? 0x08u : 0x00u));
                        if (ext_rate < 3 && !(pos4b & 0x04u)) {
                            if (pos4b & 0x08u) {
                                /* Separate Mode: reject fast external rate */
                                corv_set_hba_tsb_error(c, 0x01, 0x8106);
                                corv_raise_irq(c, CORV_LDN_HBA,
                                               IRQ_TYPE_CMD_ERR);
                            } else {
                                /* Combined Mode: clamp to 3 (200 ns / 5 MB/s) */
                                ext_rate = 3;
                                c->global_timeout = timeout_s;
                                for (int i = 0; i < CORV_LDN_MAX; i++)
                                    c->ldn[i].timeout = timeout_s;
                                memset(c->sync_negotiated, 0,
                                       sizeof(c->sync_negotiated));
                                c->ext_sync_rate = ext_rate;
                                memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                                corv_raise_irq(c, CORV_LDN_HBA,
                                               IRQ_TYPE_IMM_COMPLETE);
                            }
                        } else {
                            c->global_timeout = timeout_s;
                            for (int i = 0; i < CORV_LDN_MAX; i++)
                                c->ldn[i].timeout = timeout_s;
                            memset(c->sync_negotiated, 0,
                                   sizeof(c->sync_negotiated));
                            c->ext_sync_rate = ext_rate;
                            memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                            corv_raise_irq(c, CORV_LDN_HBA,
                                           IRQ_TYPE_IMM_COMPLETE);
                        }
                    } else if (ldn < CORV_LDN_MAX) {
                        c->ldn[ldn].timeout = timeout_s;
                        corv_raise_irq(c, ldn, IRQ_TYPE_IMM_COMPLETE);
                    }
                } else if (cmd == CMD_DMA_PACING) {
                    if (ldn == CORV_LDN_HBA) {
                        uint8_t pct = (uint8_t)((c->cir >> 16) & 0xffu);
                        if (pct < 0x19u || pct > 0x64u) {
                            corv_set_hba_tsb_error(c, 0x01, 0x8107);
                            corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_ERR);
                        } else {
                            c->pacing_factor = pct;
                            memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                            corv_raise_irq(c, CORV_LDN_HBA,
                                           IRQ_TYPE_IMM_COMPLETE);
                        }
                    } else {
                        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_ERR);
                    }
                }
            } else if (req == ATTN_SCB || req == ATTN_LONG_SCB) {
                corv_submit_scb(c, ldn, c->cir);
            }
            break;
        }
        case 5: { /* Basic Control */
            uint8_t prev = c->basic_ctrl;
            c->basic_ctrl = val;
            if (val & CTRL_RESET) {
                timer_disable(&c->callback_timer);
                c->active_count = 0;
                for (int i = 0; i <= CORV_LDN_MAX; i++)
                    c->ldn[i].active = 0;
                corv_irq_queue_clear(c);
                c->status = STATUS_BUSY;
                c->irq_status = 0;
                picintclevel(1 << c->irq, &c->irq_state);
            } else if (prev & CTRL_RESET) {
                memset(c->ldn, 0, sizeof(c->ldn));
                memset(c->sync_negotiated, 0, sizeof(c->sync_negotiated));
                c->global_timeout = 45;
                c->ext_sync_rate = (c->pos_regs[7] & 0x04) ? 0 : 3;
                c->pacing_factor = 0x64;
                c->last_cmd_error = 0;
                memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
                for (int i = 0; i < CORV_LDN_MAX; i++)
                    c->ldn[i].timeout = 45;
                corv_irq_queue_clear(c);
                for (int i = 0; i < 8; i++) {
                    if (i == c->adapter_id[0])
                        continue;
                    c->ldn[i].bus    = 0;
                    c->ldn[i].target = i;
                    c->ldn[i].lun    = 0;
                    c->ldn[i].mapped = 1;
                }
                c->status = STATUS_CMD_EMPTY;
                if (c->fault_transient_post_3f) {
                    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_BUS_FAULT);
                    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_NONE);
                } else {
                    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_NONE);
                }
            } else {
                if (!(val & CTRL_DMA_ENA))
                    timer_disable(&c->callback_timer);
                else if (!(prev & CTRL_DMA_ENA) && c->active_count > 0 &&
                         (c->pos_regs[2] & 0x01))
                    timer_set_delay_u64(&c->callback_timer, 50 * TIMER_USEC);

                if (!(val & CTRL_IRQ_ENA))
                    picintclevel(1 << c->irq, &c->irq_state);
                else if (!(prev & CTRL_IRQ_ENA) && (c->status & STATUS_IRQ) &&
                         (c->pos_regs[2] & 0x01))
                    picintlevel(1 << c->irq, &c->irq_state);
            }
            break;
        }
        default:
            break;
    }
}

static uint16_t
corv_io_readw(uint16_t port, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    switch (port & 7) {
        case 0:
            return (uint16_t)(c->cir & 0xffffu);
        case 2:
            return (uint16_t)((c->cir >> 16) & 0xffffu);
        default:
            return (uint16_t)(corv_io_readb(port, priv) |
                   ((uint16_t)corv_io_readb((uint16_t)(port + 1), priv) << 8));
    }
}

static void
corv_io_writew(uint16_t port, uint16_t val, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    switch (port & 7) {
        case 0:
            c->cir = (c->cir & 0xffff0000u) | val;
            break;
        case 2:
            c->cir = (c->cir & 0x0000ffffu) | ((uint32_t)val << 16);
            break;
        default:
            corv_io_writeb(port, (uint8_t)(val & 0xff), priv);
            corv_io_writeb((uint16_t)(port + 1), (uint8_t)(val >> 8), priv);
            break;
    }
}

static void
corv_io_writel(uint16_t port, uint32_t val, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    if ((port & 7) == 0)
        c->cir = val;
}

static uint32_t
corv_io_readl(uint16_t port, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    return ((port & 7) == 0) ? c->cir : 0xffffffffu;
}

static uint8_t
corv_mca_read(const uint16_t port, void *priv)
{
    const corvette_t *c = (const corvette_t *)priv;
    return c->pos_regs[port & 7];
}

static void
corv_mca_write(const uint16_t port, const uint8_t val, void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    uint8_t idx = port & 7;
    if (idx < 2)
        return;

    if (c->io_base) {
        io_removehandler(c->io_base, 8, corv_io_readb, corv_io_readw, corv_io_readl,
                         corv_io_writeb, corv_io_writew, corv_io_writel, c);
        c->io_base = 0;
    }

    c->pos_regs[idx] = val;
    c->separate_bus  = (c->pos_regs[7] & 0x08) ? 1 : 0;
    c->adapter_id[0] = ((c->pos_regs[3] >> 5) & 0x07) |
                       (c->separate_bus ? ((c->pos_regs[3] & 0x10) >> 1) : 0);
    c->adapter_id[1] = c->separate_bus ?
                       ((c->pos_regs[4] >> 3) & 0x0f) : c->adapter_id[0];

    if (c->pos_regs[2] & 0x01) {
        c->io_base = (uint16_t)(0x3540 + (((c->pos_regs[2] >> 1) & 7) << 3));
        io_sethandler(c->io_base, 8, corv_io_readb, corv_io_readw, corv_io_readl,
                      corv_io_writeb, corv_io_writew, corv_io_writel, c);
    } else {
        /*
         * MCA POS2 bit 0 cleared: card is electrically isolated from the
         * Micro Channel bus. Halt pending DMA, cancel timer, clear active
         * commands and pending interrupts, and deassert IRQ line.
         */
        timer_disable(&c->callback_timer);
        c->active_count = 0;
        for (int i = 0; i <= CORV_LDN_MAX; i++)
            c->ldn[i].active = 0;
        corv_irq_queue_clear(c);
        c->status &= ~STATUS_IRQ;
        c->irq_status = 0;
        picintclevel(1 << c->irq, &c->irq_state);
    }
}

static uint8_t
corv_mca_feedb(void *priv)
{
    const corvette_t *c = (const corvette_t *)priv;
    return c->pos_regs[2] & 0x01;
}

static void
corv_reset(void *priv)
{
    corvette_t *c = (corvette_t *)priv;
    timer_disable(&c->callback_timer);
    picintclevel(1 << c->irq, &c->irq_state);
    c->status = STATUS_CMD_EMPTY;
    c->irq_status = 0;
    c->irq_state = 0;
    c->basic_ctrl = 0;
    c->active_count = 0;
    c->next_ldn = 0;
    c->global_timeout = 45;
    c->ext_sync_rate = (c->pos_regs[7] & 0x04) ? 0 : 3;
    c->pacing_factor = 0x64;
    c->last_cmd_error = 0;
    memset(&c->hba_tsb, 0, sizeof(c->hba_tsb));
    corv_irq_queue_clear(c);
    memset(c->ldn, 0, sizeof(c->ldn));
    memset(c->sync_negotiated, 0, sizeof(c->sync_negotiated));
    for (int i = 0; i < CORV_LDN_MAX; i++)
        c->ldn[i].timeout = 45;
}

static uint32_t
corv_scsi_buses(const device_t *dev)
{
    (void)dev;
    return 2;
}

static void *
corv_init(const device_t *info)
{
    (void)info;
    corvette_t *c = calloc(1, sizeof(corvette_t));
    c->bus_id[0] = scsi_get_bus();
    c->bus_id[1] = scsi_get_bus();
    if (c->bus_id[0] < SCSI_BUS_MAX)
        scsi_bus_set_speed(c->bus_id[0], 20000000.0);
    if (c->bus_id[1] < SCSI_BUS_MAX)
        scsi_bus_set_speed(c->bus_id[1], 10000000.0);

    c->irq = 14;
    c->adapter_id[0] = 7;
    c->adapter_id[1] = 7;
    c->separate_bus = 1;
    c->is_16bit_slot = 0;
    c->fault_erratum_trap = 1;
    const char *fi = getenv("CORV_FAULT_INJECT");
    if (fi && fi[0] == '1')
        c->fault_inject_live = 1;

    c->pos_regs[0] = 0xfc; /* MCA ID 0x8EFC */
    c->pos_regs[1] = 0x8e;
    c->pos_regs[3] = 0xec; /* Bus 0 ID 7 + arb C */
    c->pos_regs[4] = 0x3c; /* Bus 1 ID 7 + Move Mode */
    c->pos_regs[7] = 0x08; /* Separate Dual-Bus / 16-ID mode */

    timer_add(&c->callback_timer, corv_timer_callback, c, 0);
    mca_add(corv_mca_read, corv_mca_write, corv_mca_feedb, corv_reset, c);
    corv_reset(c);
    return c;
}

static void
corv_close(void *priv)
{
    free(priv);
}

const device_t corvette_device = {
    .name          = "IBM PS/2 SCSI-2 Fast/Wide Adapter/A (Corvette)",
    .internal_name = "corvette",
    .flags         = DEVICE_MCA,
    .local         = 0,
    .init          = corv_init,
    .close         = corv_close,
    .reset         = corv_reset,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL,
    .short_name    = "IBM Corvette",
    .scsi_buses    = corv_scsi_buses
};
