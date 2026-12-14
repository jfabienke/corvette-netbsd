/*
 * 86Box Stage 2 Emulator: IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (MCA 0x8EFC)
 *
 * Forked from 86Box src/scsi/scsi_spock.c with Corvette-specific deltas:
 *  - MCA Adapter ID 0x8EFC (POS0=0xFC, POS1=0x8E) + extended POS (@8EFC.ADF)
 *  - 32-bit CIR I/O access + 20 MB/s Fast/Wide Dual-Bus (Separate / Combined)
 *  - 15 target LDNs (0x0..0xE) with Corvette 32-bit IM_ASSIGN_IMM_CMD (0x040E)
 *  - IM_GET_POS_INFO (0x1C0A) returning full 28-byte Corvette POS info block
 *  - IM_LONG_SCB (0x40) with Send Other SCSI Command (0x241F) + S/G lists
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
#include "scsi_corvette.h"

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
#define CMD_ASSIGN              0x040e
#define CMD_ABORT               0x040f
#define CMD_GET_POS_INFO        0x1c0a
#define CMD_SEND_OTHER_SCSI     0x241f

#define IRQ_TYPE_NONE           0x00
#define IRQ_TYPE_SCB_COMPLETE   0x10
#define IRQ_TYPE_HW_FAILURE     0x70
#define IRQ_TYPE_IMM_COMPLETE   0xa0
#define IRQ_TYPE_CMD_FAIL       0xc0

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

typedef struct {
    int     bus;
    int     target;
    int     lun;
    int     mapped;
    int     active;
    uint8_t irq_req;
} corv_ldn_state_t;

typedef struct {
    uint8_t  pos_regs[8];
    uint16_t io_base;
    int      irq;
    int      adapter_id;
    int      separate_bus;

    uint8_t  bus[2];
    uint8_t  basic_ctrl;
    uint8_t  status;
    uint8_t  irq_status;
    uint32_t cir;

    corv_ldn_state_t ldn[CORV_LDN_MAX + 1];
    int              active_count;

    /* Fault-injection toggles */
    int fault_erratum_trap;
    int fault_check_cond;
    int fault_busy;
    int fault_irq_storm;
} corvette_t;

static void
corv_rethink_irqs(corvette_t *c)
{
    if (c->status & STATUS_IRQ)
        return;

    for (int i = 0; i <= CORV_LDN_MAX; i++) {
        if (c->ldn[i].irq_req != IRQ_TYPE_NONE) {
            c->irq_status = (uint8_t)(c->ldn[i].irq_req | (i & 0x0f));
            c->ldn[i].irq_req = IRQ_TYPE_NONE;
            c->status |= STATUS_IRQ;
            if (c->basic_ctrl & CTRL_IRQ_ENA)
                picintlevel(1 << c->irq, NULL);
            return;
        }
    }
}

static void
corv_raise_irq(corvette_t *c, int ldn, uint8_t event)
{
    c->ldn[ldn & 0x0f].irq_req = event;
    corv_rethink_irqs(c);
}

static void
corv_exec_get_pos_info(corvette_t *c, const corv_scb_t *scb)
{
    corv_pos_info_t pi;
    memset(&pi, 0, sizeof(pi));

    pi.pos_id         = 0x8efc;
    pi.pos_2          = c->pos_regs[2];
    pi.pos_3a         = c->pos_regs[3];
    pi.pos_4a         = c->pos_regs[4];
    pi.pos_4b         = c->separate_bus ? 0x08 : 0x00;
    pi.pos_5          = c->pos_regs[5];
    pi.pos_6          = c->pos_regs[6];
    pi.int_level      = (uint8_t)c->irq;
    pi.connector_size = 0x0000; /* 0 = 32-bit MCA slot; 0x1000 = 16-bit */
    pi.num_luns       = 8;
    pi.num_puns       = c->separate_bus ? 16 : 8;
    pi.num_ldns       = CORV_LDN_MAX;
    pi.num_bus        = c->separate_bus ? 2 : 1;

    uint32_t n = scb->buf_len < sizeof(pi) ? scb->buf_len : (uint32_t)sizeof(pi);
    dma_bm_write(scb->buf_addr, (uint8_t *)&pi, n, 4);
    corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_SCB_COMPLETE);
}

static void
corv_exec_scb(corvette_t *c, int ldn, uint32_t scb_addr)
{
    corv_scb_t scb;
    corv_tsb_t tsb;
    memset(&tsb, 0, sizeof(tsb));

    dma_bm_read(scb_addr, (uint8_t *)&scb, sizeof(scb), 4);

    if (ldn == CORV_LDN_HBA && scb.command == CMD_GET_POS_INFO) {
        corv_exec_get_pos_info(c, &scb);
        return;
    }

    if (ldn >= CORV_LDN_MAX || !c->ldn[ldn].mapped) {
        tsb.cmd_error = 0x10; /* selection timeout */
        if (scb.tsb_addr)
            dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    /*
     * 1/2/3-Byte Concurrent Write Erratum Trap:
     * Flag if a write < 4 bytes is issued while another LDN is active.
     */
    int is_write = !(scb.enable & ENABLE_RD);
    if (c->fault_erratum_trap && is_write &&
        scb.buf_len > 0 && scb.buf_len < 4 && c->active_count > 0) {
        pclog("CORVETTE ERRATUM TRAP: %u-byte write on LDN %d with %d active!\n",
              scb.buf_len, ldn, c->active_count);
        tsb.cmd_error = 0xff;
        if (scb.tsb_addr)
            dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);
        corv_raise_irq(c, ldn, IRQ_TYPE_HW_FAILURE);
        return;
    }

    /* Fault injection: BUSY / CHECK CONDITION */
    if (c->fault_busy) {
        tsb.dev_status = 0x08; /* SCSI_BUSY */
        if (scb.tsb_addr)
            dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }
    if (c->fault_check_cond) {
        tsb.dev_status = 0x02; /* SCSI_CHECK */
        if (scb.tsb_addr)
            dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    /* Dispatch raw CDB to 86Box scsi_device_t on the mapped bus/target */
    int bus_idx = c->separate_bus ? (c->ldn[ldn].bus & 1) : 0;
    scsi_device_t *dev = &scsi_devices[c->bus[bus_idx]][c->ldn[ldn].target];
    if (!scsi_device_present(dev)) {
        tsb.cmd_error = 0x10;
        if (scb.tsb_addr)
            dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);
        corv_raise_irq(c, ldn, IRQ_TYPE_CMD_FAIL);
        return;
    }

    c->ldn[ldn].active = 1;
    c->active_count++;

    scsi_device_command_phase0(dev, scb.u2.cdb);
    if (dev->phase == SCSI_PHASE_DATA_IN || dev->phase == SCSI_PHASE_DATA_OUT) {
        uint32_t xfer = scb.buf_len;
        if (scb.enable & ENABLE_PT) {
            /* Scatter-gather list */
            uint32_t n_sge = scb.buf_len / sizeof(corv_sge_t);
            uint32_t off = 0;
            for (uint32_t i = 0; i < n_sge; i++) {
                corv_sge_t sge;
                dma_bm_read(scb.buf_addr + i * sizeof(sge),
                            (uint8_t *)&sge, sizeof(sge), 4);
                if (dev->phase == SCSI_PHASE_DATA_IN)
                    dma_bm_write(sge.addr, dev->sc->temp_buffer + off, sge.len, 4);
                else
                    dma_bm_read(sge.addr, dev->sc->temp_buffer + off, sge.len, 4);
                off += sge.len;
            }
        } else if (xfer > 0) {
            if (dev->phase == SCSI_PHASE_DATA_IN)
                dma_bm_write(scb.buf_addr, dev->sc->temp_buffer, xfer, 4);
            else
                dma_bm_read(scb.buf_addr, dev->sc->temp_buffer, xfer, 4);
        }
        scsi_device_command_phase1(dev);
    }

    c->ldn[ldn].active = 0;
    c->active_count--;

    tsb.dev_status = dev->status;
    tsb.last_scb_addr = scb_addr;
    if (scb.tsb_addr)
        dma_bm_write(scb.tsb_addr, (uint8_t *)&tsb, sizeof(tsb), 4);

    corv_raise_irq(c, ldn, (dev->status == SCSI_STATUS_OK) ?
                   IRQ_TYPE_SCB_COMPLETE : IRQ_TYPE_CMD_FAIL);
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
                c->status &= ~STATUS_IRQ;
                picintclevel(1 << c->irq, NULL);
                corv_rethink_irqs(c);
            } else if (req == ATTN_IMM_CMD) {
                uint16_t cmd = (uint16_t)(c->cir & 0xffff);
                if (cmd == CMD_ASSIGN) {
                    int a_ldn = (c->cir >> 16) & 0x0f;
                    int a_pun = ((c->cir >> 20) & 0x07) |
                                ((c->cir >> 24) & 0x08);
                    int a_rem = (c->cir >> 23) & 0x01;
                    int a_lun = (c->cir >> 24) & 0x07;
                    if (a_ldn >= CORV_LDN_MAX) {
                        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_FAIL);
                    } else if (a_rem) {
                        c->ldn[a_ldn].mapped = 0;
                        c->ldn[a_ldn].target = -1;
                        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_IMM_COMPLETE);
                    } else if (a_pun == c->adapter_id) {
                        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_CMD_FAIL);
                    } else {
                        c->ldn[a_ldn].target = a_pun;
                        c->ldn[a_ldn].lun    = a_lun;
                        c->ldn[a_ldn].bus    = 0;
                        c->ldn[a_ldn].mapped = 1;
                        corv_raise_irq(c, CORV_LDN_HBA, IRQ_TYPE_IMM_COMPLETE);
                    }
                } else if (cmd == CMD_RESET || cmd == CMD_ABORT) {
                    corv_raise_irq(c, ldn, IRQ_TYPE_IMM_COMPLETE);
                }
            } else if (req == ATTN_SCB || req == ATTN_LONG_SCB) {
                corv_exec_scb(c, ldn, c->cir);
            }
            break;
        }
        case 5: { /* Basic Control */
            uint8_t prev = c->basic_ctrl;
            c->basic_ctrl = val;
            if (val & CTRL_RESET) {
                c->status = STATUS_BUSY;
                c->irq_status = 0;
                picintclevel(1 << c->irq, NULL);
            } else if (prev & CTRL_RESET) {
                /* Falling edge of HW_RESET: default LDNs 0..6 + reset IRQ 0x0F */
                memset(c->ldn, 0, sizeof(c->ldn));
                for (int i = 0; i < 7; i++) {
                    c->ldn[i].target = i;
                    c->ldn[i].lun    = 0;
                    c->ldn[i].mapped = 1;
                }
                c->status = STATUS_CMD_EMPTY | STATUS_IRQ;
                c->irq_status = CORV_LDN_HBA;
                if (c->basic_ctrl & CTRL_IRQ_ENA)
                    picintlevel(1 << c->irq, NULL);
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

    if (c->io_base)
        io_removehandler(c->io_base, 8, corv_io_readb, corv_io_readw, corv_io_readl,
                         corv_io_writeb, corv_io_writew, corv_io_writel, c);

    c->pos_regs[idx] = val;
    c->adapter_id    = ((c->pos_regs[3] >> 5) & 0x07) |
                       ((c->pos_regs[3] & 0x10) >> 1);
    c->separate_bus  = (c->pos_regs[7] & 0x08) ? 1 : 0;

    if (c->pos_regs[2] & 0x01) {
        c->io_base = (uint16_t)(0x3540 + (((c->pos_regs[2] >> 1) & 7) << 3));
        io_sethandler(c->io_base, 8, corv_io_readb, corv_io_readw, corv_io_readl,
                      corv_io_writeb, corv_io_writew, corv_io_writel, c);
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
    c->status = STATUS_CMD_EMPTY;
    c->irq_status = 0;
    c->basic_ctrl = 0;
    c->active_count = 0;
    memset(c->ldn, 0, sizeof(c->ldn));
}

static void *
corv_init(const device_t *info)
{
    (void)info;
    corvette_t *c = calloc(1, sizeof(corvette_t));
    c->bus[0] = scsi_get_bus();
    c->bus[1] = scsi_get_bus();
    scsi_bus_set_speed(c->bus[0], 20000000.0);
    scsi_bus_set_speed(c->bus[1], 20000000.0);

    c->irq = 14;
    c->adapter_id = 7;
    c->separate_bus = 1;
    c->fault_erratum_trap = 1;

    c->pos_regs[0] = 0xfc; /* MCA ID 0x8EFC */
    c->pos_regs[1] = 0x8e;
    c->pos_regs[4] = 0x3c; /* ID 7 + Move Mode */
    c->pos_regs[7] = 0x08; /* Separate bus mode */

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
    .short_name    = "IBM Corvette"
};
