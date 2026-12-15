/*
 * corv_shortwrite.c -- NetBSD Stage 2 erratum verification tool.
 *
 * Issues genuine 1-, 2-, and 3-byte SCSI DATA OUT transfers via SCIOCCOMMAND
 * (MODE SELECT(6) with parameter list lengths 1, 2, and 3) directly to a raw
 * SCSI disk device so corv_mca.c's 1/2/3-byte concurrent-write serialization
 * path and scsi_corvette.c's erratum trap are exercised for real (rather than
 * relying on FFS file writes that get aggregated into filesystem blocks).
 *
 * Build on NetBSD host:
 *   cc -O2 -Wall -Wextra -Werror corv_shortwrite.c -o corv_shortwrite
 *
 * Zero-destdir cross-build with NetBSD/i386 tools:
 *   i486--netbsdelf-gcc -O2 -Wall -Wextra -Werror -static -nostdlib \
 *     -DCORV_STANDALONE_I386 -e _start \
 *     harness/stage2-corvette/vm/corv_shortwrite.c -o corv_shortwrite
 */
#ifdef CORV_STANDALONE_I386

typedef __UINT8_TYPE__   uint8_t;
typedef __UINT32_TYPE__  uint32_t;
typedef __INT32_TYPE__   int32_t;
typedef __UINTPTR_TYPE__ uintptr_t;

#define SENSEBUFLEN	48
#define SCCMD_WRITE	0x00000002UL
#define SCCMD_TIMEOUT	0x01
#define SCCMD_UNKNOWN	0x04
#define O_RDWR		2

typedef struct scsireq {
	uint32_t flags;
	uint32_t timeout;
	uint8_t  cmd[16];
	uint8_t  cmdlen;
	uint8_t  _pad[3];
	void    *databuf;
	uint32_t datalen;
	uint32_t datalen_used;
	uint8_t  sense[SENSEBUFLEN];
	uint8_t  senselen;
	uint8_t  senselen_used;
	uint8_t  status;
	uint8_t  retsts;
	int32_t  error;
} scsireq_t;

_Static_assert(sizeof(scsireq_t) == 96, "NetBSD/i386 scsireq_t must be 96 bytes");

/* _IOWR('Q', 1, scsireq_t) = 0xC0000000 | (96 << 16) | ('Q' << 8) | 1 */
#define SCIOCCOMMAND	0xC0605101UL

static const struct {
	uint32_t namesz;
	uint32_t descsz;
	uint32_t type;
	char     name[8];
	uint32_t version;
} netbsd_ident __attribute__((section(".note.netbsd.ident"), used)) = {
	7, 4, 1, "NetBSD\0", 1199001100U
};

static int32_t
nb_syscall3(uint32_t num, uint32_t a1, uint32_t a2, uint32_t a3)
{
	int32_t ret;
	uint8_t err = 0;

	/* NetBSD/i386 int $0x80 expects [esp+0]=retaddr(dummy), [esp+4..12]=args */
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

static void __attribute__((noreturn))
nb_exit(int code)
{
	nb_syscall3(1, (uint32_t)code, 0, 0);
	for (;;)
		;
}

static void
nb_puts(int fd, const char *s)
{
	uint32_t n = 0;
	while (s[n] != '\0')
		n++;
	nb_syscall3(4, (uint32_t)fd, (uint32_t)(uintptr_t)s, n);
}

static void
nb_bzero(void *p, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (uint32_t i = 0; i < n; i++)
		b[i] = 0;
}

static int
issue_short_write(int fd, uint32_t len)
{
	scsireq_t req;
	uint8_t buf[4] = { 0, 0, 0, 0 };

	nb_bzero(&req, sizeof(req));
	req.cmd[0] = 0x15; /* MODE SELECT(6) */
	req.cmd[1] = 0x10; /* PF=1 */
	req.cmd[4] = (uint8_t)len;
	req.cmdlen = 6;
	req.databuf = buf;
	req.datalen = len;
	req.timeout = 10000;
	req.flags = SCCMD_WRITE;
	req.senselen = SENSEBUFLEN;

	if (nb_syscall3(54, (uint32_t)fd, SCIOCCOMMAND,
	    (uint32_t)(uintptr_t)&req) < 0)
		return -1;

	if (req.retsts == SCCMD_TIMEOUT || req.retsts == SCCMD_UNKNOWN)
		return -1;
	return 0;
}

static void __attribute__((used))
run_main(int argc, char **argv)
{
	const char *dev = (argc > 1 && argv[1] && argv[1][0]) ?
	    argv[1] : "/dev/rsd1d";
	int rounds = 5;
	if (argc > 2 && argv[2] && argv[2][0] >= '1' && argv[2][0] <= '9')
		rounds = argv[2][0] - '0';

	int fd = nb_syscall3(5, (uint32_t)(uintptr_t)dev, O_RDWR, 0);
	if (fd < 0) {
		nb_puts(2, "corv_shortwrite: open failed\n");
		nb_exit(1);
	}

	for (int r = 0; r < rounds; r++) {
		for (uint32_t len = 1; len <= 3; len++) {
			if (issue_short_write(fd, len) != 0) {
				nb_puts(2, "corv_shortwrite: SCIOCCOMMAND failed\n");
				nb_syscall3(6, (uint32_t)fd, 0, 0);
				nb_exit(1);
			}
		}
	}

	nb_syscall3(6, (uint32_t)fd, 0, 0);
	nb_puts(1, "CORV_SHORTWRITE_OK dev=");
	nb_puts(1, dev);
	nb_puts(1, " lengths=1,2,3\n");
	nb_exit(0);
}

void __attribute__((naked, noreturn))
_start(void)
{
	/* NetBSD/i386 initial stack: [esp]=argc, [esp+4]=argv[0]... */
	__asm__ volatile (
	    "movl (%%esp), %%eax\n\t"
	    "leal 4(%%esp), %%edx\n\t"
	    "andl $-16, %%esp\n\t"
	    "subl $8, %%esp\n\t"
	    "pushl %%edx\n\t"
	    "pushl %%eax\n\t"
	    "call run_main\n\t"
	    "ud2\n\t"
	    ::: "memory"
	);
}

#else /* Hosted NetBSD build */

#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/scsiio.h>
#include <unistd.h>

static int
issue_short_write(int fd, size_t len)
{
	scsireq_t req;
	uint8_t buf[4] = { 0, 0, 0, 0 };

	memset(&req, 0, sizeof(req));
	req.cmd[0] = 0x15; /* MODE SELECT(6) */
	req.cmd[1] = 0x10; /* PF=1 */
	req.cmd[4] = (uint8_t)len;
	req.cmdlen = 6;
	req.databuf = buf;
	req.datalen = (u_long)len;
	req.timeout = 10000;
	req.flags = SCCMD_WRITE;
	req.senselen = SENSEBUFLEN;

	if (ioctl(fd, SCIOCCOMMAND, &req) < 0)
		return -1;
	if (req.retsts == SCCMD_TIMEOUT || req.retsts == SCCMD_UNKNOWN)
		return -1;
	return 0;
}

int
main(int argc, char **argv)
{
	const char *dev = (argc > 1) ? argv[1] : "/dev/rsd1d";
	int rounds = (argc > 2) ? atoi(argv[2]) : 5;
	int fd, r;

	if (rounds <= 0)
		rounds = 5;
	fd = open(dev, O_RDWR);
	if (fd < 0)
		err(1, "open %s", dev);
	for (r = 0; r < rounds; r++) {
		for (size_t len = 1; len <= 3; len++) {
			if (issue_short_write(fd, len) != 0) {
				close(fd);
				return 1;
			}
		}
	}
	close(fd);
	printf("CORV_SHORTWRITE_OK dev=%s lengths=1,2,3\n", dev);
	return 0;
}

#endif
