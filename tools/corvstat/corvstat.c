/*	$NetBSD$	*/

/*-
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * corvstat(8) -- Live 80x24 console & serial telemetry monitor for the
 * IBM "Corvette" SCSI-2 Fast/Wide Adapter/A (corv(4), MCA ID 0x8EFC) and
 * IBM "Spock" (0x8EFF / 0x8EFE).
 *
 * Build targets:
 *   1. Native NetBSD host:
 *        cc -O2 -Wall -Wextra -Werror -Idriver tools/corvstat/corvstat.c -o corvstat
 *   2. Zero-destdir standalone static NetBSD/i386 binary (for ISO/floppy/VM):
 *        i486--netbsdelf-gcc -O2 -Wall -Wextra -Werror -static -nostdlib \
 *          -fno-builtin -DCORV_STANDALONE_I386 -Idriver -e _start \
 *          tools/corvstat/corvstat.c -o corvstat
 *   3. Portable Linux/macOS host (--demo & unit-test inclusion):
 *        cc -O2 -Wall -Wextra -Werror -Idriver tools/corvstat/corvstat.c -o corvstat
 */

#ifdef CORV_STANDALONE_I386

typedef __UINT8_TYPE__   uint8_t;
typedef __UINT16_TYPE__  uint16_t;
typedef __INT16_TYPE__   int16_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __INT32_TYPE__   int32_t;
typedef __UINT64_TYPE__  uint64_t;
typedef __INT64_TYPE__   int64_t;
typedef __SIZE_TYPE__    size_t;
typedef __INTPTR_TYPE__  ssize_t;
typedef __UINTPTR_TYPE__ uintptr_t;
typedef _Bool            bool;
#define true  1
#define false 0
#define NULL  ((void *)0)

/*
 * Provide _SYS_TYPES_H_ guard so driver/corvreg.h skips <sys/types.h> when
 * compiled with -nostdlib without a NetBSD destdir.
 */
#define CORV_FREESTANDING_TYPES
#ifndef __packed
#define __packed __attribute__((__packed__))
#endif

#include "corvreg.h"

/* NetBSD ELF note required by kernel exec_elf32 */
static const struct {
	uint32_t namesz;
	uint32_t descsz;
	uint32_t type;
	char     name[8];
	uint32_t version;
} netbsd_ident __attribute__((section(".note.netbsd.ident"), used)) = {
	7, 4, 1, "NetBSD\0", 1199001100U
};

/* Freestanding memory primitives (GCC -O2 may emit implicit calls) */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);

void *
memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	for (size_t i = 0; i < n; i++)
		d[i] = s[i];
	return dst;
}

void *
memset(void *dst, int c, size_t n)
{
	uint8_t *d = (uint8_t *)dst;
	for (size_t i = 0; i < n; i++)
		d[i] = (uint8_t)c;
	return dst;
}

/* NetBSD/i386 syscall numbers (sys/kern/syscalls.master) */
#define NB_SYS_exit		1
#define NB_SYS_read		3
#define NB_SYS_write		4
#define NB_SYS_ioctl		54
#define NB_SYS___sysctl		202
#define NB_SYS_poll		209
#define NB_SYS_clock_gettime50	427
#define NB_SYS_nanosleep50	430

#define NB_CTL_HW		6
#define NB_CTL_QUERY		(-2)
#define NB_SYSCTL_VERSION	0x01000000U
#define NB_CLOCK_MONOTONIC	3
#define NB_POLLIN		0x0001

#define NB_ECHO			0x00000008U
#define NB_ICANON		0x00000100U
#define NB_VMIN			16
#define NB_VTIME		17
#define NB_NCCS			20
#define NB_TIOCGETA		0x402c7413UL
#define NB_TIOCSETA		0x802c7414UL

struct nb_termios {
	uint32_t c_iflag;
	uint32_t c_oflag;
	uint32_t c_cflag;
	uint32_t c_lflag;
	uint8_t  c_cc[NB_NCCS];
	int32_t  c_ispeed;
	int32_t  c_ospeed;
};
_Static_assert(sizeof(struct nb_termios) == 44, "NetBSD termios size");

struct nb_timespec {
	int64_t  tv_sec;
	int32_t  tv_nsec;
};
_Static_assert(sizeof(struct nb_timespec) == 12, "NetBSD/i386 timespec size");

struct nb_pollfd {
	int32_t  fd;
	int16_t  events;
	int16_t  revents;
};
_Static_assert(sizeof(struct nb_pollfd) == 8, "NetBSD pollfd size");

struct nb_sysctlnode {
	uint32_t sysctl_flags;
	int32_t  sysctl_num;
	char     sysctl_name[32];
	uint32_t sysctl_ver;
	uint32_t __rsvd;
	uint8_t  sysctl_rest[48];
};
_Static_assert(sizeof(struct nb_sysctlnode) == 96, "NetBSD sysctlnode size");

static int32_t
nb_syscall3(uint32_t num, uint32_t a1, uint32_t a2, uint32_t a3)
{
	int32_t ret;
	uint8_t err = 0;

	__asm__ volatile (
	    "pushl %4\n\t"
	    "pushl %3\n\t"
	    "pushl %2\n\t"
	    "pushl $0\n\t"
	    "int $0x80\n\t"
	    "setc %1\n\t"
	    "addl $16, %%esp\n\t"
	    : "=a"(ret), "=q"(err)
	    : "r"(a1), "r"(a2), "r"(a3), "0"(num)
	    : "memory", "cc", "edx"
	);
	return err ? -ret : ret;
}

static int32_t
nb_syscall6(uint32_t num, const uint32_t args[6])
{
	int32_t ret;
	uint8_t err = 0;

	__asm__ volatile (
	    "pushl 20(%%esi)\n\t"
	    "pushl 16(%%esi)\n\t"
	    "pushl 12(%%esi)\n\t"
	    "pushl 8(%%esi)\n\t"
	    "pushl 4(%%esi)\n\t"
	    "pushl 0(%%esi)\n\t"
	    "pushl $0\n\t"
	    "int $0x80\n\t"
	    "setc %1\n\t"
	    "addl $28, %%esp\n\t"
	    : "=a"(ret), "=q"(err)
	    : "S"(args), "0"(num)
	    : "memory", "cc", "edx"
	);
	return err ? -ret : ret;
}

static void __attribute__((noreturn))
cs_exit(int code)
{
	nb_syscall3(NB_SYS_exit, (uint32_t)code, 0, 0);
	for (;;)
		;
}

static ssize_t
cs_write(int fd, const void *buf, size_t len)
{
	return (ssize_t)nb_syscall3(NB_SYS_write, (uint32_t)fd,
	    (uint32_t)(uintptr_t)buf, (uint32_t)len);
}

static ssize_t
cs_read(int fd, void *buf, size_t len)
{
	return (ssize_t)nb_syscall3(NB_SYS_read, (uint32_t)fd,
	    (uint32_t)(uintptr_t)buf, (uint32_t)len);
}

static bool
cs_isatty(int fd)
{
	struct nb_termios t;
	return nb_syscall3(NB_SYS_ioctl, (uint32_t)fd, NB_TIOCGETA,
	    (uint32_t)(uintptr_t)&t) == 0;
}

static struct nb_termios g_saved_tio;
static bool g_raw_active = false;

static void
cs_tty_raw_enable(void)
{
	struct nb_termios raw;
	if (!cs_isatty(0) || !cs_isatty(1))
		return;
	if (nb_syscall3(NB_SYS_ioctl, 0, NB_TIOCGETA,
	    (uint32_t)(uintptr_t)&g_saved_tio) != 0)
		return;
	raw = g_saved_tio;
	raw.c_lflag &= ~(NB_ICANON | NB_ECHO);
	raw.c_cc[NB_VMIN] = 0;
	raw.c_cc[NB_VTIME] = 0;
	if (nb_syscall3(NB_SYS_ioctl, 0, NB_TIOCSETA,
	    (uint32_t)(uintptr_t)&raw) == 0)
		g_raw_active = true;
}

static void
cs_tty_raw_disable(void)
{
	if (g_raw_active) {
		(void)nb_syscall3(NB_SYS_ioctl, 0, NB_TIOCSETA,
		    (uint32_t)(uintptr_t)&g_saved_tio);
		g_raw_active = false;
	}
}

static int
cs_poll_key(int timeout_ms)
{
	struct nb_pollfd pfd;
	if (!g_raw_active) {
		struct nb_timespec req;
		req.tv_sec = timeout_ms / 1000;
		req.tv_nsec = (int32_t)(timeout_ms % 1000) * 1000000;
		(void)nb_syscall3(NB_SYS_nanosleep50,
		    (uint32_t)(uintptr_t)&req, 0, 0);
		return -1;
	}
	pfd.fd = 0;
	pfd.events = NB_POLLIN;
	pfd.revents = 0;
	if (nb_syscall3(NB_SYS_poll, (uint32_t)(uintptr_t)&pfd, 1,
	    (uint32_t)timeout_ms) > 0 && (pfd.revents & NB_POLLIN) != 0) {
		uint8_t ch = 0;
		if (cs_read(0, &ch, 1) == 1)
			return (int)ch;
	}
	return -1;
}

static uint64_t
cs_now_ms(void)
{
	struct nb_timespec ts;
	memset(&ts, 0, sizeof(ts));
	if (nb_syscall3(NB_SYS_clock_gettime50, NB_CLOCK_MONOTONIC,
	    (uint32_t)(uintptr_t)&ts, 0) != 0)
		return 0;
	return ((uint64_t)ts.tv_sec * 1000ULL) +
	    (uint64_t)((uint32_t)ts.tv_nsec / 1000000U);
}

static bool
cs_streq(const char *a, const char *b)
{
	size_t i = 0;
	while (a[i] != '\0' && b[i] != '\0') {
		if (a[i] != b[i])
			return false;
		i++;
	}
	return a[i] == b[i];
}

static int
nb_sysctl_raw(const int *name, uint32_t namelen, void *oldp, size_t *oldlenp,
    const void *newp, size_t newlen)
{
	uint32_t args[6];
	args[0] = (uint32_t)(uintptr_t)name;
	args[1] = namelen;
	args[2] = (uint32_t)(uintptr_t)oldp;
	args[3] = (uint32_t)(uintptr_t)oldlenp;
	args[4] = (uint32_t)(uintptr_t)newp;
	args[5] = (uint32_t)newlen;
	return (int)nb_syscall6(NB_SYS___sysctl, args);
}

static int
nb_query_child(const int *parent_mib, uint32_t parent_len, const char *child)
{
	static struct nb_sysctlnode nodes[96];
	struct nb_sysctlnode q;
	int mib[8];
	size_t sz = sizeof(nodes);

	if (parent_len >= 7)
		return -1;
	for (uint32_t i = 0; i < parent_len; i++)
		mib[i] = parent_mib[i];
	mib[parent_len] = NB_CTL_QUERY;

	memset(&q, 0, sizeof(q));
	q.sysctl_flags = NB_SYSCTL_VERSION;

	(void)nb_sysctl_raw(mib, parent_len + 1, nodes, &sz, &q, sizeof(q));
	size_t count = sz / sizeof(nodes[0]);
	if (count > 96)
		count = 96;
	for (size_t i = 0; i < count; i++) {
		nodes[i].sysctl_name[31] = '\0';
		if (cs_streq(nodes[i].sysctl_name, child))
			return nodes[i].sysctl_num;
	}
	return -1;
}

static int
cs_sysctl_hw_dev(const char *dev, const char *leaf, void *oldp, size_t *oldlenp,
    const void *newp, size_t newlen)
{
	int mib[3];
	int dev_num, leaf_num;

	mib[0] = NB_CTL_HW;
	dev_num = nb_query_child(mib, 1, dev);
	if (dev_num < 0)
		return -1;
	mib[1] = dev_num;
	leaf_num = nb_query_child(mib, 2, leaf);
	if (leaf_num < 0)
		return -1;
	mib[2] = leaf_num;
	return nb_sysctl_raw(mib, 3, oldp, oldlenp, newp, newlen);
}

#else /* !CORV_STANDALONE_I386 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifndef CORVSTAT_LIB_ONLY
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <termios.h>
#ifdef __NetBSD__
#include <sys/sysctl.h>
#endif
#endif

#ifndef __packed
#define __packed __attribute__((__packed__))
#endif

#include "corvreg.h"

#ifndef CORVSTAT_LIB_ONLY
static bool
cs_streq(const char *a, const char *b)
{
	return strcmp(a, b) == 0;
}

static ssize_t
cs_write(int fd, const void *buf, size_t len)
{
	return write(fd, buf, len);
}

static bool
cs_isatty(int fd)
{
	return isatty(fd) != 0;
}

static struct termios g_saved_tio;
static bool g_raw_active = false;

static void
cs_tty_raw_enable(void)
{
	struct termios raw;
	if (!cs_isatty(0) || !cs_isatty(1))
		return;
	if (tcgetattr(0, &g_saved_tio) != 0)
		return;
	raw = g_saved_tio;
	raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(0, TCSANOW, &raw) == 0)
		g_raw_active = true;
}

static void
cs_tty_raw_disable(void)
{
	if (g_raw_active) {
		(void)tcsetattr(0, TCSANOW, &g_saved_tio);
		g_raw_active = false;
	}
}

static int
cs_poll_key(int timeout_ms)
{
	struct pollfd pfd;
	if (!g_raw_active) {
		struct timespec req;
		req.tv_sec = timeout_ms / 1000;
		req.tv_nsec = (long)(timeout_ms % 1000) * 1000000L;
		(void)nanosleep(&req, NULL);
		return -1;
	}
	pfd.fd = 0;
	pfd.events = POLLIN;
	pfd.revents = 0;
	if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN) != 0) {
		unsigned char ch = 0;
		if (read(0, &ch, 1) == 1)
			return (int)ch;
	}
	return -1;
}

static uint64_t
cs_now_ms(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return ((uint64_t)ts.tv_sec * 1000ULL) +
	    ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static int
cs_sysctl_hw_dev(const char *dev, const char *leaf, void *oldp, size_t *oldlenp,
    const void *newp, size_t newlen)
{
#ifdef __NetBSD__
	char path[96];
	snprintf(path, sizeof(path), "hw.%s.%s", dev, leaf);
	return sysctlbyname(path, oldp, oldlenp, newp, newlen);
#else
	(void)dev;
	(void)leaf;
	(void)oldp;
	(void)oldlenp;
	(void)newp;
	(void)newlen;
	return -1;
#endif
}
#endif /* !CORVSTAT_LIB_ONLY */

#endif /* !CORV_STANDALONE_I386 */

_Static_assert(sizeof(struct corv_ldn_telemetry) == 8,
    "corv_ldn_telemetry ABI size mismatch");
_Static_assert(sizeof(struct corv_telemetry) == 440,
    "corv_telemetry ABI size mismatch");

/*
 * 64-bit by 32-bit shift-subtract division so 32-bit i386 -nostdlib builds
 * never require libgcc's __udivdi3 / __umoddi3.
 */
static uint64_t
cs_u64_divmod(uint64_t num, uint32_t den, uint32_t *rem_out)
{
	uint64_t quot = 0;
	uint64_t rem = 0;

	if (den == 0) {
		if (rem_out != NULL)
			*rem_out = 0;
		return 0;
	}
	for (int bit = 63; bit >= 0; bit--) {
		rem = (rem << 1) | ((num >> bit) & 1ULL);
		if (rem >= (uint64_t)den) {
			rem -= (uint64_t)den;
			quot |= (1ULL << bit);
		}
	}
	if (rem_out != NULL)
		*rem_out = (uint32_t)rem;
	return quot;
}

/*
 * Minimal deterministic string builder for 80x24 screen assembly.
 */
struct cs_buf {
	char  *data;
	size_t cap;
	size_t len;
};

static void
csb_putc(struct cs_buf *b, char c)
{
	if (b->len + 1 < b->cap) {
		b->data[b->len++] = c;
		b->data[b->len] = '\0';
	}
}

static void
csb_puts(struct cs_buf *b, const char *s)
{
	if (s == NULL)
		return;
	for (size_t i = 0; s[i] != '\0'; i++)
		csb_putc(b, s[i]);
}

static void
csb_put_pad(struct cs_buf *b, const char *s, size_t width, bool right_align)
{
	size_t slen = 0;
	while (s[slen] != '\0')
		slen++;
	if (right_align) {
		while (slen < width) {
			csb_putc(b, ' ');
			width--;
		}
	}
	for (size_t i = 0; i < slen; i++)
		csb_putc(b, s[i]);
	if (!right_align) {
		while (slen < width) {
			csb_putc(b, ' ');
			slen++;
		}
	}
}

static void
csb_u64(struct cs_buf *b, uint64_t v, size_t min_width)
{
	char tmp[24];
	size_t n = 0;

	if (v == 0) {
		tmp[n++] = '0';
	} else {
		while (v > 0 && n < sizeof(tmp) - 1) {
			uint32_t rem = 0;
			v = cs_u64_divmod(v, 10U, &rem);
			tmp[n++] = (char)('0' + rem);
		}
	}
	while (n < min_width) {
		csb_putc(b, ' ');
		min_width--;
	}
	while (n > 0)
		csb_putc(b, tmp[--n]);
}

static void
csb_hex(struct cs_buf *b, uint32_t v, int digits)
{
	static const char hx[] = "0123456789abcdef";
	for (int d = digits - 1; d >= 0; d--)
		csb_putc(b, hx[(v >> (d * 4)) & 0x0fU]);
}

/* Format tenths (e.g. val_x10 = 124 -> "12.4") right-aligned to min_width */
static void
csb_tenths(struct cs_buf *b, uint64_t val_x10, size_t min_width)
{
	char tmp[28];
	struct cs_buf tb = { tmp, sizeof(tmp), 0 };
	uint32_t frac = 0;
	uint64_t whole = cs_u64_divmod(val_x10, 10U, &frac);

	tmp[0] = '\0';
	csb_u64(&tb, whole, 0);
	csb_putc(&tb, '.');
	csb_putc(&tb, (char)('0' + frac));
	csb_put_pad(b, tmp, min_width, true);
}

static uint16_t
cs_expected_hw_word(const struct corv_ldn_telemetry *lt)
{
	uint16_t w;
	if ((lt->clt_flags & CORV_LDNT_MAPPED) == 0)
		return 0;
	w = CORV_LDNMAP_ASSIGNED;
	if (lt->clt_bus == 1)
		w |= CORV_LDNMAP_BUS1;
	w |= (uint16_t)((lt->clt_lun & 0x0fU) << CORV_LDNMAP_LUN_SHIFT);
	w |= (uint16_t)(lt->clt_target & 0x0fU);
	return w;
}

static const char *
cs_tsb_fault_name(const struct corv_tsb *t, uint8_t evt)
{
	switch (t->tsb_dev_error) {
	case CORV_DEV_ERR_BUS_RESET:  return "BUS_RESET";
	case CORV_DEV_ERR_PARITY:     return "SCSI_PARITY";
	case CORV_DEV_ERR_TERM0:      return "TERM0_FAULT";
	case CORV_DEV_ERR_TERM1:      return "TERM1_FAULT";
	case CORV_DEV_ERR_DIFF0:      return "DIFF0_FAULT";
	case CORV_DEV_ERR_DIFF1:      return "DIFF1_FAULT";
	case CORV_DEV_ERR_SELTIMEOUT: return "SEL_TIMEOUT";
	case CORV_DEV_ERR_BUS_FREE:   return "UNEXP_BUS_FREE";
	case CORV_DEV_ERR_PHASE:      return "PHASE_ERR";
	case CORV_DEV_ERR_UNDERRUN:   return "UNDERRUN";
	default: break;
	}
	switch (t->tsb_cmd_error) {
	case CORV_CMD_ERR_ABORTED:    return "ABORTED";
	case CORV_CMD_ERR_UNASSIGNED: return "UNASSIGNED_LDN";
	case CORV_CMD_ERR_DMA_0:
	case CORV_CMD_ERR_DMA_2:      return "MCA_DMA_ERR";
	case CORV_CMD_ERR_TIMEOUT:    return "FW_WATCHDOG";
	case CORV_CMD_ERR_BUS_HUNG:   return "BUS_HUNG";
	default: break;
	}
	if (evt == CORV_ISR_HW_FAIL)
		return "HW_FAIL";
	if (evt == CORV_ISR_SCB_RETRY)
		return "RETRY_OK";
	if (t->tsb_dev_status == 0x02)
		return "CHECK_COND";
	if (t->tsb_dev_status == 0x08)
		return "SCSI_BUSY";
	return "OK";
}

/*
 * Render a complete <= 79-col x 22-row console telemetry frame into out_buf.
 * When ansi_color is true, uses VT100 P39 green-phosphor intensity attributes.
 */
static size_t
corvstat_render_frame(char *out_buf, size_t out_cap, const char *devname,
    const struct corv_telemetry *cur, const struct corv_telemetry *prev,
    uint64_t dt_ms, bool ansi_clear, bool ansi_color, bool interactive,
    const char *status_note)
{
	struct cs_buf b = { out_buf, out_cap, 0 };
	const char *c_rst  = ansi_color ? "\033[0m" : "";
	const char *c_peak = ansi_color ? "\033[1;92m" : "";
	const char *c_hi   = ansi_color ? "\033[32m" : "";
	const char *c_warn = ansi_color ? "\033[1;93m" : "";
	const char *c_err  = ansi_color ? "\033[1;91m" : "";
	const char *c_dim  = ansi_color ? "\033[2;32m" : "";

	if (out_cap == 0)
		return 0;
	out_buf[0] = '\0';

	if (ansi_clear)
		csb_puts(&b, "\033[H\033[2J");

	/* Row 1: Adapter Header & DMA/Online State */
	csb_puts(&b, c_peak);
	csb_puts(&b, devname);
	csb_puts(&b, c_rst);
	csb_puts(&b, c_hi);
	csb_puts(&b, " [MCA 0x");
	csb_hex(&b, cur->ct_mca_id, 4);
	if (cur->ct_flags & CORV_TFLAG_IS_CORVETTE) {
		csb_puts(&b, " Rev 0x");
		csb_hex(&b, cur->ct_fw_rev, 3);
	} else {
		csb_puts(&b, " Spock");
	}
	csb_puts(&b, "] slot ");
	csb_u64(&b, cur->ct_slot, 0);
	csb_puts(&b, " io 0x");
	csb_hex(&b, cur->ct_iobase, 4);
	csb_puts(&b, " irq ");
	csb_u64(&b, cur->ct_irq, 0);
	csb_puts(&b, " | ");
	if (cur->ct_flags & CORV_TFLAG_OFFLINE) {
		csb_puts(&b, c_err);
		csb_puts(&b, "OFFLINE (POS2 ISOLATED)");
	} else if (cur->ct_flags & CORV_TFLAG_RESETTING) {
		csb_puts(&b, c_warn);
		csb_puts(&b, "RECOVERING");
	} else {
		csb_puts(&b, c_peak);
		csb_puts(&b, (cur->ct_flags & CORV_TFLAG_IS_32BIT_DMA) ?
		    "ONLINE 32b Zero-Copy" : "ONLINE 24b DMA");
	}
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 2: VPD1 & Dual-Bus Topology */
	csb_puts(&b, c_dim);
	csb_puts(&b, "VPD: ");
	csb_puts(&b, c_hi);
	if (cur->ct_vpd[0] != '\0') {
		char vpd_trim[42];
		size_t vi = 0;
		while (cur->ct_vpd[vi] != '\0' && vi < 40) {
			vpd_trim[vi] = cur->ct_vpd[vi];
			vi++;
		}
		vpd_trim[vi] = '\0';
		csb_puts(&b, vpd_trim);
	} else {
		csb_puts(&b, "(Spock / standard MCA POS)");
	}
	csb_puts(&b, " | ");
	if (cur->ct_flags & CORV_TFLAG_SEPARATE_BUS) {
		csb_puts(&b, "Separate 2-Bus (IDs ");
		csb_u64(&b, cur->ct_adapter_id[0], 0);
		csb_putc(&b, '/');
		csb_u64(&b, cur->ct_adapter_id[1], 0);
		csb_putc(&b, ')');
	} else {
		csb_puts(&b, "Combined 1-Bus (ID ");
		csb_u64(&b, cur->ct_adapter_id[0], 0);
		csb_putc(&b, ')');
	}
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 3: Live sysctl Tunables */
	csb_puts(&b, c_hi);
	csb_puts(&b, "Sysctl  : pacing=");
	csb_u64(&b, cur->ct_pacing, 0);
	csb_puts(&b, "%  fw_timo=");
	csb_u64(&b, cur->ct_fw_timeout, 0);
	csb_puts(&b, "s  nosync=");
	csb_putc(&b, (cur->ct_flags & CORV_TFLAG_NOSYNC) ? '1' : '0');
	csb_puts(&b, "  nodiscon=");
	csb_putc(&b, (cur->ct_flags & CORV_TFLAG_NODISCON) ? '1' : '0');
	csb_puts(&b, "  debug=");
	csb_putc(&b, (cur->ct_flags & CORV_TFLAG_DEBUG) ? '1' : '0');
	csb_puts(&b, "  gen=");
	csb_u64(&b, cur->ct_reset_gen, 0);
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 4: Divider */
	csb_puts(&b, c_dim);
	for (int i = 0; i < 78; i++)
		csb_putc(&b, '-');
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Rows 5-6: Per-Bus Throughput, IOPS & Cumulative MiB */
	for (int bus = 0; bus < 2; bus++) {
		uint64_t r_b = cur->ct_bus_read_bytes[bus];
		uint64_t w_b = cur->ct_bus_write_bytes[bus];
		uint64_t c_n = cur->ct_bus_cmds[bus];
		uint64_t mbs_x10 = 0;
		uint64_t iops = 0;

		if (prev != NULL && dt_ms > 0) {
			uint64_t dr = (r_b >= prev->ct_bus_read_bytes[bus]) ?
			    (r_b - prev->ct_bus_read_bytes[bus]) : 0;
			uint64_t dw = (w_b >= prev->ct_bus_write_bytes[bus]) ?
			    (w_b - prev->ct_bus_write_bytes[bus]) : 0;
			uint64_t dc = (c_n >= prev->ct_bus_cmds[bus]) ?
			    (c_n - prev->ct_bus_cmds[bus]) : 0;
			uint32_t dt_u32 = (dt_ms > 0xffffffffULL) ?
			    0xffffffffU : (uint32_t)dt_ms;
			/* (bytes * 10000) / (dt_ms * 1048576) ~= bytes*10 / (dt_ms*1049) */
			uint64_t kb = cs_u64_divmod((dr + dw) * 10000ULL,
			    dt_u32, NULL);
			mbs_x10 = cs_u64_divmod(kb, 1048576U, NULL);
			iops = cs_u64_divmod(dc * 1000ULL, dt_u32, NULL);
		}

		uint64_t r_mib_x10 = cs_u64_divmod(r_b * 10ULL, 1048576U, NULL);
		uint64_t w_mib_x10 = cs_u64_divmod(w_b * 10ULL, 1048576U, NULL);

		csb_puts(&b, c_hi);
		csb_puts(&b, bus == 0 ? "scsibus0 (Int):" : "scsibus1 (Ext):");
		if (bus == 1 && cur->ct_nbus < 2) {
			csb_puts(&b, c_dim);
			csb_puts(&b, "  (merged into scsibus0 in Combined Mode)");
			csb_puts(&b, c_rst);
			csb_putc(&b, '\n');
			continue;
		}
		csb_puts(&b, c_peak);
		csb_tenths(&b, mbs_x10, 6);
		csb_puts(&b, " MB/s ");
		csb_u64(&b, iops, 5);
		csb_puts(&b, " IOPS");
		csb_puts(&b, c_hi);
		csb_puts(&b, " | R:");
		csb_tenths(&b, r_mib_x10, 7);
		csb_puts(&b, " MiB  W:");
		csb_tenths(&b, w_mib_x10, 7);
		csb_puts(&b, " MiB");
		csb_puts(&b, c_rst);
		csb_putc(&b, '\n');
	}

	/* Row 7: Queue Openings Bar, Short-Write Erratum & LRU Hit Rate */
	uint32_t act = cur->ct_active_count;
	if (act > CORV_LDN_MAX)
		act = CORV_LDN_MAX;
	uint64_t lru_tot = cur->ct_lru_hits + cur->ct_lru_misses;
	uint64_t hit_x10 = (lru_tot > 0) ?
	    cs_u64_divmod(cur->ct_lru_hits * 1000ULL,
	        (lru_tot > 0xffffffffULL) ? 0xffffffffU : (uint32_t)lru_tot,
	        NULL) : 1000ULL;

	csb_puts(&b, c_hi);
	csb_puts(&b, "Openings: ");
	csb_puts(&b, c_peak);
	csb_u64(&b, act, 2);
	csb_puts(&b, "/15 [");
	for (uint32_t i = 0; i < CORV_LDN_MAX; i++)
		csb_putc(&b, i < act ? '#' : '.');
	csb_putc(&b, ']');
	csb_puts(&b, c_hi);
	csb_puts(&b, " | ShortW(<4B):");
	csb_u64(&b, cur->ct_short_writes, 3);
	csb_puts(&b, "  LRU:");
	csb_tenths(&b, hit_x10, 5);
	csb_puts(&b, "% (");
	csb_u64(&b, cur->ct_ldn_evictions, 0);
	csb_puts(&b, " ev)");
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 8: 17-Segment Zero-Copy S/G Histogram */
	csb_puts(&b, c_hi);
	csb_puts(&b, "S/G Segs: [1]:");
	csb_u64(&b, cur->ct_sg_hist[0], 0);
	csb_puts(&b, "  [2-4]:");
	csb_u64(&b, cur->ct_sg_hist[1], 0);
	csb_puts(&b, "  [5-12]:");
	csb_u64(&b, cur->ct_sg_hist[2], 0);
	csb_puts(&b, "  [13-16]:");
	csb_u64(&b, cur->ct_sg_hist[3], 0);
	csb_puts(&b, "  [17 MAX]:");
	csb_puts(&b, c_peak);
	csb_u64(&b, cur->ct_sg_hist[4], 0);
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Rows 9-10: All 9 evcnt(9) Health & 4-Tier Recovery Counters */
	bool has_err = (cur->ct_dma_errors + cur->ct_scsi_parity +
	    cur->ct_fw_timeouts + cur->ct_hw_resets) > 0;
	csb_puts(&b, has_err ? c_warn : c_hi);
	csb_puts(&b, "Health  : retries=");
	csb_u64(&b, cur->ct_dma_retries, 0);
	csb_puts(&b, "  dma_err=");
	csb_u64(&b, cur->ct_dma_errors, 0);
	csb_puts(&b, "  scsi_parity=");
	csb_u64(&b, cur->ct_scsi_parity, 0);
	csb_puts(&b, "  fw_timeouts=");
	csb_u64(&b, cur->ct_fw_timeouts, 0);
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	csb_puts(&b, c_hi);
	csb_puts(&b, "Recovery: aborts=");
	csb_u64(&b, cur->ct_aborts, 0);
	csb_puts(&b, "   dev_rst=");
	csb_u64(&b, cur->ct_dev_resets, 0);
	csb_puts(&b, "  soft_rst=");
	csb_u64(&b, cur->ct_soft_resets, 0);
	csb_puts(&b, "     hw_rst=");
	csb_u64(&b, cur->ct_hw_resets, 0);
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 11: Latched Termination Status Block (TSB) Diagnostic */
	csb_puts(&b, c_hi);
	csb_puts(&b, "Last TSB: ");
	if ((cur->ct_flags & CORV_TFLAG_LAST_TSB_VALID) == 0) {
		csb_puts(&b, c_dim);
		csb_puts(&b, "(no SCB completions recorded yet)");
	} else {
		const struct corv_tsb *t = &cur->ct_last_tsb;
		const uint8_t *pe = (const uint8_t *)&t->tsb_end_status;
		const uint8_t *pr = (const uint8_t *)&t->tsb_retry_count;
		const uint8_t *pt = (const uint8_t *)&t->tsb_reserved2;
		uint16_t end_st = (uint16_t)pe[0] | ((uint16_t)pe[1] << 8);
		uint16_t rflags = (uint16_t)pr[0] | ((uint16_t)pr[1] << 8);
		uint16_t trace = (uint16_t)pt[0] | ((uint16_t)pt[1] << 8);
		bool is_fault = (cur->ct_flags & CORV_TFLAG_LAST_TSB_FAULT) != 0;

		csb_puts(&b, is_fault ? c_warn : c_hi);
		csb_puts(&b, "ldn=");
		csb_hex(&b, cur->ct_last_tsb_ldn, 1);
		csb_puts(&b, " evt=0x");
		csb_hex(&b, cur->ct_last_tsb_event, 2);
		csb_puts(&b, " end=0x");
		csb_hex(&b, end_st, 4);
		csb_puts(&b, " dev=0x");
		csb_hex(&b, t->tsb_dev_error, 2);
		csb_puts(&b, " cmd=0x");
		csb_hex(&b, t->tsb_cmd_error, 2);
		csb_puts(&b, " tr=0x");
		csb_hex(&b, trace, 4);
		csb_putc(&b, ' ');
		csb_puts(&b, cs_tsb_fault_name(t, cur->ct_last_tsb_event));
		if (rflags & CORV_TSB_FLAG_ERR_LOG)
			csb_puts(&b, "[LOG]");
	}
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 12: Divider */
	csb_puts(&b, c_dim);
	for (int i = 0; i < 78; i++)
		csb_putc(&b, '-');
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Row 13: 15-Slot LDN Matrix Header */
	csb_puts(&b, c_hi);
	csb_puts(&b, "15-LDN Matrix (bus:tgt.lun vs SCB 0x1C2A): ");
	if ((cur->ct_flags & CORV_TFLAG_IS_CORVETTE) == 0) {
		csb_puts(&b, c_dim);
		csb_puts(&b, "Spock mode (0x1C2A N/A)");
	} else if (cur->ct_flags & CORV_TFLAG_AUDIT_VALID) {
		if (cur->ct_audit_mismatches == 0) {
			csb_puts(&b, c_peak);
			csb_puts(&b, "audit=0 (100% HW/SW parity)");
		} else {
			csb_puts(&b, c_err);
			csb_puts(&b, "audit=");
			csb_u64(&b, cur->ct_audit_mismatches, 0);
			csb_puts(&b, " MISMATCH!");
		}
	} else {
		csb_puts(&b, c_dim);
		csb_puts(&b, "press 'a' or -a for 0x1C2A audit");
	}
	csb_puts(&b, c_rst);
	csb_putc(&b, '\n');

	/* Rows 14-18: 3x5 Grid covering LDNs 0x0..0xE (74 chars/row) */
	for (int row = 0; row < 5; row++) {
		for (int col = 0; col < 3; col++) {
			int idx = col * 5 + row;
			const struct corv_ldn_telemetry *lt = &cur->ct_ldn[idx];
			bool mapped = (lt->clt_flags & CORV_LDNT_MAPPED) != 0;
			bool busy = (lt->clt_flags & CORV_LDNT_BUSY) != 0;
			bool aborting = (lt->clt_flags & CORV_LDNT_ABORTING) != 0;
			bool sampled = (lt->clt_flags & CORV_LDNT_HW_SAMPLED) != 0;
			char mark = aborting ? '!' : (busy ? '*' :
			    ((lt->clt_flags & CORV_LDNT_NOSYNC) ? 'a' : ' '));

			if (col > 0) {
				csb_puts(&b, c_dim);
				csb_puts(&b, " | ");
			}
			csb_puts(&b, busy ? c_peak : (mapped ? c_hi : c_dim));
			csb_putc(&b, ' ');
			csb_hex(&b, (uint32_t)idx, 1);
			csb_putc(&b, ' ');
			if (mapped) {
				csb_putc(&b, 'b');
				csb_u64(&b, lt->clt_bus, 0);
				csb_putc(&b, ':');
				if (lt->clt_target < 10)
					csb_putc(&b, '0');
				csb_u64(&b, lt->clt_target, 0);
				csb_putc(&b, '.');
				csb_u64(&b, lt->clt_lun, 0);
				csb_putc(&b, mark);
			} else {
				csb_puts(&b, "(free)  ");
			}
			csb_puts(&b, " [");
			if (sampled) {
				uint16_t exp = cs_expected_hw_word(lt);
				bool ok = (lt->clt_hw_word == exp);
				csb_hex(&b, lt->clt_hw_word, 4);
				csb_putc(&b, ' ');
				if (ok) {
					csb_puts(&b, "OK ");
				} else {
					csb_puts(&b, c_err);
					csb_puts(&b, "ERR");
					csb_puts(&b, c_hi);
				}
			} else {
				csb_puts(&b, "---- -- ");
			}
			csb_putc(&b, ']');
			csb_puts(&b, c_rst);
		}
		csb_putc(&b, '\n');
	}

	/* Row 19-20: Interactive Keybar & Action Feedback */
	if (interactive) {
		csb_puts(&b, c_dim);
		for (int i = 0; i < 78; i++)
			csb_putc(&b, '-');
		csb_puts(&b, c_rst);
		csb_putc(&b, '\n');
		csb_puts(&b, c_peak);
		csb_puts(&b, "Keys: [q]uit [a]udit-0x2A [s]ync-toggle [+/-]pacing [d]ebug [r]efresh");
		if (status_note != NULL && status_note[0] != '\0') {
			csb_puts(&b, c_warn);
			csb_puts(&b, " | ");
			csb_puts(&b, status_note);
		}
		csb_puts(&b, c_rst);
		csb_putc(&b, '\n');
	}

	return b.len;
}

/*
 * Populate realistic simulated telemetry for --demo mode on hosts without a
 * physical/emulated Corvette kernel attached.
 */
static void __attribute__((unused))
corvstat_fill_demo(struct corv_telemetry *ct, uint32_t tick)
{
	static const uint8_t demo_map[11][3] = {
		{ 0,  0, 0 }, { 0,  4, 0 }, { 0, 11, 0 }, { 1,  4, 0 },
		{ 0,  6, 0 }, { 1,  9, 0 }, { 1, 12, 0 }, { 0,  2, 0 },
		{ 1, 14, 1 }, { 0, 13, 0 }, { 1,  1, 0 }
	};
	const char *vpd = "VPD1 IBM SCSI-2 F/W CORVETTE REV77";

	memset(ct, 0, sizeof(*ct));
	ct->ct_version = CORV_TELEMETRY_VERSION;
	ct->ct_flags = CORV_TFLAG_IS_CORVETTE | CORV_TFLAG_IS_32BIT_DMA |
	    CORV_TFLAG_SEPARATE_BUS | CORV_TFLAG_DEBUG |
	    CORV_TFLAG_AUDIT_VALID | CORV_TFLAG_LAST_TSB_VALID;
	ct->ct_iobase = 0x3540;
	ct->ct_mca_id = CORV_MCA_ID_CORVETTE;
	ct->ct_fw_rev = 0x077;
	ct->ct_fw_timeout = 45;
	ct->ct_slot = 4;
	ct->ct_irq = 14;
	ct->ct_pacing = 100;
	ct->ct_pos4b = 0x0c;
	ct->ct_nbus = 2;
	ct->ct_ntargets = 16;
	ct->ct_adapter_id[0] = 7;
	ct->ct_adapter_id[1] = 7;
	ct->ct_active_count = 4U + (tick % 5U);

	ct->ct_bus_cmds[0] = 1840ULL + (uint64_t)tick * 312ULL;
	ct->ct_bus_cmds[1] = 920ULL + (uint64_t)tick * 158ULL;
	ct->ct_bus_read_bytes[0] = (142ULL * 1048576ULL) +
	    (uint64_t)tick * 12600000ULL;
	ct->ct_bus_write_bytes[0] = (84ULL * 1048576ULL) +
	    (uint64_t)tick * 4200000ULL;
	ct->ct_bus_read_bytes[1] = (64ULL * 1048576ULL) +
	    (uint64_t)tick * 6100000ULL;
	ct->ct_bus_write_bytes[1] = (38ULL * 1048576ULL) +
	    (uint64_t)tick * 2400000ULL;

	ct->ct_sg_hist[0] = 412 + tick * 40;
	ct->ct_sg_hist[1] = 295 + tick * 28;
	ct->ct_sg_hist[2] = 198 + tick * 18;
	ct->ct_sg_hist[3] = 124 + tick * 12;
	ct->ct_sg_hist[4] = 196 + tick * 22;
	ct->ct_short_writes = 15;
	ct->ct_lru_hits = 2749 + tick * 470;
	ct->ct_lru_misses = 11;
	ct->ct_dma_retries = 2;
	ct->ct_aborts = 1;
	ct->ct_ldn_evictions = 11;

	ct->ct_last_tsb_ldn = 1;
	ct->ct_last_tsb_event = CORV_ISR_SCB_OK;

	for (size_t i = 0; vpd[i] != '\0' && i < sizeof(ct->ct_vpd) - 1; i++)
		ct->ct_vpd[i] = vpd[i];

	for (int i = 0; i < 11; i++) {
		struct corv_ldn_telemetry *lt = &ct->ct_ldn[i];
		lt->clt_bus = demo_map[i][0];
		lt->clt_target = demo_map[i][1];
		lt->clt_lun = demo_map[i][2];
		lt->clt_lru_rank = (uint8_t)(i + 1);
		lt->clt_flags = CORV_LDNT_MAPPED | CORV_LDNT_HW_SAMPLED |
		    (((uint32_t)i < ct->ct_active_count) ? CORV_LDNT_BUSY : 0);
		lt->clt_hw_word = cs_expected_hw_word(lt);
	}
	for (int i = 11; i < CORV_LDN_MAX; i++) {
		ct->ct_ldn[i].clt_flags = CORV_LDNT_HW_SAMPLED;
		ct->ct_ldn[i].clt_hw_word = 0;
	}
}

#ifndef CORVSTAT_LIB_ONLY

static void
cs_puts_fd(int fd, const char *s)
{
	size_t n = 0;
	while (s[n] != '\0')
		n++;
	(void)cs_write(fd, s, n);
}

static uint32_t
cs_parse_u32(const char *s)
{
	uint32_t v = 0;
	if (s == NULL || s[0] == '\0')
		return 0;
	for (size_t i = 0; s[i] >= '0' && s[i] <= '9'; i++)
		v = v * 10U + (uint32_t)(s[i] - '0');
	return v;
}

static void
cs_usage(void)
{
	cs_puts_fd(2,
	    "usage: corvstat [-1amh] [-d corvN] [-i sec] [-n count] [--demo]\n"
	    "  -1       Print a single snapshot and exit\n"
	    "  -a       Trigger live SCB 0x1C2A hardware LDN audit first\n"
	    "  -d dev   Adapter instance name (default: corv0)\n"
	    "  -i sec   Refresh interval in seconds (default: 1)\n"
	    "  -m       Monochrome plain output (disable ANSI colors)\n"
	    "  -n cnt   Exit after cnt refreshes\n"
	    "  --demo   Run with simulated Corvette Rev 0x77 telemetry\n");
}

static int
corvstat_main(int argc, char **argv)
{
	static char frame[6144];
	struct corv_telemetry cur, prev;
	bool have_prev = false;
	bool one_shot = false;
	bool do_audit = false;
	bool mono = false;
	bool demo = false;
	const char *dev = "corv0";
	uint32_t interval_s = 1;
	uint32_t max_iters = 0;
	uint32_t iter = 0;
	uint64_t prev_ms = 0;
	char note[32];

	note[0] = '\0';

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (a == NULL)
			continue;
		if (cs_streq(a, "--demo")) {
			demo = true;
		} else if (cs_streq(a, "--help") || cs_streq(a, "-h")) {
			cs_usage();
			return 0;
		} else if (a[0] == '-' && a[1] != '\0') {
			for (size_t j = 1; a[j] != '\0'; j++) {
				char f = a[j];
				if (f == '1') {
					one_shot = true;
				} else if (f == 'a') {
					do_audit = true;
				} else if (f == 'm') {
					mono = true;
				} else if (f == 'h') {
					cs_usage();
					return 0;
				} else if (f == 'd') {
					if (a[j + 1] != '\0') {
						dev = &a[j + 1];
					} else if (i + 1 < argc) {
						dev = argv[++i];
					}
					break;
				} else if (f == 'i') {
					const char *v = (a[j + 1] != '\0') ?
					    &a[j + 1] :
					    ((i + 1 < argc) ? argv[++i] : "1");
					interval_s = cs_parse_u32(v);
					if (interval_s == 0)
						interval_s = 1;
					break;
				} else if (f == 'n') {
					const char *v = (a[j + 1] != '\0') ?
					    &a[j + 1] :
					    ((i + 1 < argc) ? argv[++i] : "1");
					max_iters = cs_parse_u32(v);
					break;
				} else {
					cs_usage();
					return 1;
				}
			}
		} else {
			dev = a;
		}
	}

	bool tty_out = cs_isatty(1);
	if (!tty_out && max_iters == 0 && !one_shot)
		one_shot = true;
	if (one_shot)
		max_iters = 1;

	bool interactive = !one_shot && tty_out && cs_isatty(0);
	bool use_color = !mono && tty_out;

	if (do_audit && !demo) {
		int audit_val = 0;
		size_t alen = sizeof(audit_val);
		(void)cs_sysctl_hw_dev(dev, "ldn_audit", &audit_val, &alen,
		    NULL, 0);
	}

	if (interactive) {
		cs_tty_raw_enable();
		cs_puts_fd(1, "\033[?25l");
	}

	int exit_code = 0;
	for (;;) {
		uint64_t now_ms = cs_now_ms();
		if (demo) {
			corvstat_fill_demo(&cur, iter);
			if (iter > 0 && now_ms <= prev_ms)
				now_ms = prev_ms + (uint64_t)interval_s * 1000ULL;
		} else {
			size_t tlen = sizeof(cur);
			if (cs_sysctl_hw_dev(dev, "telemetry", &cur, &tlen,
			    NULL, 0) != 0 || tlen < sizeof(cur) ||
			    cur.ct_version != CORV_TELEMETRY_VERSION) {
				if (interactive) {
					cs_puts_fd(1, "\033[?25h");
					cs_tty_raw_disable();
				}
				cs_puts_fd(2, "corvstat: cannot query hw.");
				cs_puts_fd(2, dev);
				cs_puts_fd(2, ".telemetry (is corv(4) attached? try --demo)\n");
				return 1;
			}
		}

		uint64_t dt_ms = (have_prev && now_ms > prev_ms) ?
		    (now_ms - prev_ms) : 0;
		size_t flen = corvstat_render_frame(frame, sizeof(frame), dev,
		    &cur, have_prev ? &prev : NULL, dt_ms, !one_shot && tty_out,
		    use_color, interactive, note);
		(void)cs_write(1, frame, flen);
		note[0] = '\0';

		prev = cur;
		prev_ms = now_ms;
		have_prev = true;
		iter++;

		if (max_iters > 0 && iter >= max_iters)
			break;

		int key = cs_poll_key((int)(interval_s * 1000U));
		if (key == 'q' || key == 'Q' || key == 3) {
			break;
		} else if (key == 'a' || key == 'A') {
			if (!demo) {
				int m = 0;
				size_t mlen = sizeof(m);
				if (cs_sysctl_hw_dev(dev, "ldn_audit", &m,
				    &mlen, NULL, 0) == 0)
					memcpy(note, "0x1C2A audit OK", 16);
				else
					memcpy(note, "audit err", 10);
			} else {
				memcpy(note, "demo audit=0", 13);
			}
		} else if (key == 's' || key == 'S') {
			if (!demo) {
				bool ns = (cur.ct_flags & CORV_TFLAG_NOSYNC) == 0;
				if (cs_sysctl_hw_dev(dev, "nosync", NULL, NULL,
				    &ns, sizeof(ns)) == 0)
					memcpy(note, ns ? "nosync=1" : "nosync=0", 9);
				else
					memcpy(note, "nosync err", 11);
			}
		} else if (key == 'd' || key == 'D') {
			if (!demo) {
				bool dbg = (cur.ct_flags & CORV_TFLAG_DEBUG) == 0;
				if (cs_sysctl_hw_dev(dev, "debug", NULL, NULL,
				    &dbg, sizeof(dbg)) == 0)
					memcpy(note, dbg ? "debug=1" : "debug=0", 8);
				else
					memcpy(note, "debug err", 10);
			}
		} else if (key == '+' || key == '=' || key == '-') {
			if (!demo) {
				int p = (int)cur.ct_pacing +
				    ((key == '-') ? -5 : 5);
				if (p < 25)
					p = 25;
				if (p > 100)
					p = 100;
				if (cs_sysctl_hw_dev(dev, "pacing", NULL, NULL,
				    &p, sizeof(p)) == 0)
					memcpy(note, "pacing set", 11);
				else
					memcpy(note, "pacing err", 11);
			}
		}
	}

	if (interactive) {
		cs_puts_fd(1, "\033[?25h");
		cs_tty_raw_disable();
	}
	return exit_code;
}

#ifdef CORV_STANDALONE_I386
static void __attribute__((used, noreturn))
corvstat_entry_c(int argc, char **argv)
{
	cs_exit(corvstat_main(argc, argv));
}

void __attribute__((naked, noreturn))
_start(void)
{
	__asm__ volatile (
	    "movl (%esp), %eax\n\t"
	    "leal 4(%esp), %edx\n\t"
	    "andl $-16, %esp\n\t"
	    "subl $8, %esp\n\t"
	    "pushl %edx\n\t"
	    "pushl %eax\n\t"
	    "call corvstat_entry_c\n\t"
	    "ud2\n\t"
	);
}
#else
int
main(int argc, char **argv)
{
	return corvstat_main(argc, argv);
}
#endif

#endif /* !CORVSTAT_LIB_ONLY */
