/*
 * ioctl_passthrough_probe.c - live sample of ioctl codes reaching the host unchanged.
 *
 * Guest-side (Linux ABI, runs under mldr trap). For each code: ioctl(fd, code, buf)
 * on /dev/null (no per-command handling) and on stdout when it is a tty.
 * Direction bits come from the code itself (_IOC_DIR: IOC_IN=0x80000000,
 * IOC_OUT=0x40000000), so the buffer is sized as the kernel would copy it:
 * a code with neither bit takes no argument.
 *
 * One line per code:
 *   IOCTL fd=<name> code=0x<hex> rc=<n> errno=<n>(<str>) answer=<ENOTTY|OK|ERR|OTHER>
 *
 * answer: ENOTTY = host has no command for this number; OK = rc==0;
 *         ERR = another errno (host knows the command, refused it);
 *         OTHER = rc>=0 but not 0 (interpreted reply).
 *
 * Build (FreeBSD host, flat SDK of the slot):
 *   clang -target x86_64-apple-macos10.12 -nostdinc -D__DARWIN_ONLY_UNIX_CONFORMANCE=1 \
 *     -I<sdk-flat>/usr/include -O1 -w -c ioctl-passthrough-probe.c -o probe.o
 *   ld64.lld -arch x86_64 -platform_version macos 10.12 10.12 -syslibroot <overlay> -Z \
 *     -o ioctl-passthrough-probe-macho probe.o <overlay>/usr/lib/libSystem.B.dylib
 * Run: DARLING_TEST_BINARY=ioctl-passthrough-probe-macho launch-dynamic
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define IOC_IN_BIT  0x80000000u
#define IOC_OUT_BIT 0x40000000u

struct entry {
	unsigned int code;
	const char *why;
};

/* codes from build-freebsd/ioctl-passthrough-sample.txt (group A: Linux-encoded) */
static const struct entry codes[] = {
	{0x5401, "linux TCGETS"},
	{0x5402, "linux TCSETS"},
	{0x5413, "linux TIOCGWINSZ"},
	{0x5414, "linux TIOCSWINSZ"},
	{0x5411, "linux TIOCGSTT"},
	{0x540E, "linux TIOCSCTTY"},
	{0x541B, "linux FIONREAD"},
	{0x5421, "linux FIONBIO"},
	{0x5452, "linux FIOASYNC"},
	{0x5451, "linux FIOSETOWN"},
	{0x5450, "linux FIOGETOWN"},
	{0x8903, "linux SIOCGOWN"},
	{0x8901, "linux SIOCSOWN"},
	{0x40045431, "linux TIOCSPTLCK"},
	{0x80045430, "linux TIOCGPTN"},
	{0x2000746F, "linux TIOCSTOP"},
	{0x2000746E, "linux TIOCSTART"},
	/* group B: macOS/BSD-encoded from guest libraries */
	{0x40087468, "BSD TIOCGWINSZ"},
	{0x80087467, "BSD TIOCSWINSZ"},
	{0x20007461, "BSD TIOCSCTTY"},
	{0x4004667A, "BSD FIODTYPE"},
	{0x40047463, "BSD TIOCGPGRP"},
	{0x20007454, "BSD TIOCNOTTY"},
	{0x20007452, "BSD TIOCEXCL"},
	{0x20006802, "BSD TCGETATTR-ish"},
	{0x40807453, "BSD TIOCGPTN-ish"},
	{0x80086804, "BSD TCSEQ-ish"},
	{0x40047307, "BSD TIOCSIG-ish"},
	{0x64746803, "BSD DTRACE-ish"},
	{0x20000000, "encoder sentinel"},
	{0x40000000, "encoder sentinel"},
	{0x80000000, "encoder sentinel"},
};

static unsigned long argbuf[64];

static void one(int fd, const char *name, unsigned int code, const char *why)
{
	int rc, err;
	const char *ans;

	errno = 0;
	if ((code & (IOC_IN_BIT | IOC_OUT_BIT)) == 0) {
		rc = ioctl(fd, code, 0);
	} else {
		memset(argbuf, 0, sizeof(argbuf));
		rc = ioctl(fd, code, argbuf);
	}
	err = errno;
	if (rc == 0)
		ans = "OK";
	else if (err == ENOTTY)
		ans = "ENOTTY";
	else if (rc >= 0)
		ans = "OTHER";
	else
		ans = "ERR";
	printf("IOCTL fd=%s code=0x%x rc=%d errno=%d(%s) answer=%s why=%s\n",
	    name, code, rc, err, strerror(err), ans, why);
}

int main(void)
{
	size_t i;
	int nul = open("/dev/null", O_RDWR);
	if (nul < 0) {
		printf("IOCTL-PROBE FAIL open /dev/null errno=%d(%s)\n", errno, strerror(errno));
		return 1;
	}
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
		one(nul, "null", codes[i].code, codes[i].why);
		if (isatty(1))
			one(1, "tty", codes[i].code, codes[i].why);
	}
	close(nul);
	printf("IOCTL-PROBE DONE codes=%zu tty=%d\n", sizeof(codes) / sizeof(codes[0]), isatty(1) ? 1 : 0);
	return 0;
}
