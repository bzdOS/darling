/* forwarding-root-class-probe: a root stub class (no NSObject ancestor) that receives an
 * unknown method must not recurse forever inside ___forwarding___; the child must die
 * SIGABRT with a named line on stderr, not SIGSEGV from stack overflow. Each case runs in
 * a forked child with stderr in a pipe so the probe itself survives to print its lines on
 * the trunk before the fix.
 * Prints "FORWARDING-ROOT <case> ok|FAIL: ..." and
 * "PROBE-OK forwarding-root-class: N cases" / "PROBE-FAIL forwarding-root-class: F of N cases failed";
 * exit 0 / 1. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

typedef void *id;
typedef void *SEL;
typedef void *Class;
typedef void *Method;

static void *msg;
static Class (*allocClassPair)(Class, const char *, unsigned long);
static void (*registerClassPair)(Class);
static id (*createInstance)(Class, unsigned long);
static Class (*getClass)(const char *);
static SEL (*selector)(const char *);
static Method (*getClassMethod)(Class, SEL);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int bad, total;

static void res(const char *name, int ok, const char *fmt, ...)
{
	va_list ap;
	printf("FORWARDING-ROOT %s %s: ", name, ok ? "ok" : "FAIL");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
	total++;
	if (!ok)
		bad++;
}

static void *need(void *lib, const char *name)
{
	void *p = dlsym(lib, name);
	if (!p) {
		printf("PROBE-FAIL forwarding-root-class: cannot find %s: %s\n", name, dlerror());
		exit(1);
	}
	return p;
}

static int run_child(void (*fn)(void), char *errbuf, size_t errsz)
{
	int fds[2];
	pid_t pid;
	int status;
	ssize_t n;

	if (errsz > 0) errbuf[0] = '\0';
	if (pipe(fds) < 0) return -1;

	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}

	if (pid == 0) {
		close(fds[0]);
		dup2(fds[1], STDERR_FILENO);
		close(fds[1]);
		fn();
		_exit(0);
	}

	close(fds[1]);
	if (errsz > 1) {
		n = read(fds[0], errbuf, errsz - 1);
		if (n > 0) errbuf[n] = '\0';
	}
	close(fds[0]);

	waitpid(pid, &status, 0);
	return status;
}

static void test_class_method(void)
{
	Class root = allocClassPair(0, "RootOnly", 0);
	registerClassPair(root);
	SEND(id)(root, S("description"));
	_exit(0);
}

static void test_instance_method(void)
{
	Class root = allocClassPair(0, "RootOnlyInst", 0);
	registerClassPair(root);
	id obj = createInstance(root, 0);
	if (!obj) {
		fprintf(stderr, "no instance\n");
		_exit(3);
	}
	SEND(id)(obj, S("description"));
	_exit(0);
}

static void test_nsobject_raises(void)
{
	Class nsobj = C("NSObject");
	SEND(id)(nsobj, S("description"));
	_exit(0);
}

int main(void)
{
	void *objc, *foundation;
	char errbuf[4096];
	int status;

	objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	foundation = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation) {
		printf("PROBE-FAIL forwarding-root-class: cannot load frameworks: %s\n", dlerror());
		return 1;
	}

	msg = need(objc, "objc_msgSend");
	allocClassPair = need(objc, "objc_allocateClassPair");
	registerClassPair = need(objc, "objc_registerClassPair");
	createInstance = need(objc, "class_createInstance");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	getClassMethod = need(objc, "class_getClassMethod");

	status = run_child(test_class_method, errbuf, sizeof(errbuf));
	if (WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT) {
		res("class-method", strstr(errbuf, "RootOnly") != NULL,
		    "child died SIGABRT with named stderr: %s", errbuf);
	} else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV) {
		res("class-method", 0, "child died SIGSEGV (trunk defect: infinite recursion)");
	} else {
		res("class-method", 0, "unexpected exit status %d", status);
	}

	status = run_child(test_instance_method, errbuf, sizeof(errbuf));
	if (WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT) {
		res("instance-method", strstr(errbuf, "RootOnlyInst") != NULL,
		    "child died SIGABRT with named stderr: %s", errbuf);
	} else if (WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV) {
		res("instance-method", 0, "child died SIGSEGV (trunk defect: infinite recursion)");
	} else {
		res("instance-method", 0, "unexpected exit status %d", status);
	}

	status = run_child(test_nsobject_raises, errbuf, sizeof(errbuf));
	if (WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(errbuf, "unrecognized selector") != NULL) {
		res("nsobject-raises", 1, "NSObject raised exception as expected: %s", errbuf);
	} else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
		res("nsobject-raises", 1, "NSObject handled the method");
	} else {
		res("nsobject-raises", 0, "unexpected: status=%d stderr=%s", status, errbuf);
	}

	if (bad)
		printf("PROBE-FAIL forwarding-root-class: %d of %d cases failed\n", bad, total);
	else
		printf("PROBE-OK forwarding-root-class: %d cases\n", total);
	fflush(stdout);
	return bad != 0;
}