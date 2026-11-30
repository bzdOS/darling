/*
 * freebsd_mig_compat.h — Compatibility shim for building darling host tools
 * (migcom, ld64) on FreeBSD.
 *
 * Provides Darwin-specific types/macros that FreeBSD doesn't have,
 * and blocks Darwin type headers that conflict with FreeBSD's.
 *
 * This header is force-included (-include) before any source files.
 */
#ifndef _FREEBSD_MIG_COMPAT_H
#define _FREEBSD_MIG_COMPAT_H

/* Block Darwin's i386/_types.h which redefines __int64_t as long long
   (FreeBSD defines it as long in sys/_types.h) */
#ifndef _BSD_I386__TYPES_H_
#define _BSD_I386__TYPES_H_
#endif

/* Control #117: because i386/_types.h is blocked above, this shim must supply
   the FULL set of types the SDK headers take from it — the base integer
   typedefs and the __darwin_* derived ones.
   __int64_t/__uint64_t match FreeBSD sys/_types.h (long on LP64) so that when a
   host tool later includes <sys/_types.h> the redefinition is to the SAME
   scalar type (C11 permits it), not a conflicting 'long' vs 'long long'. */
typedef signed char        __int8_t;
typedef unsigned char      __uint8_t;
typedef short              __int16_t;
typedef unsigned short     __uint16_t;
typedef int                __int32_t;
typedef unsigned int       __uint32_t;
#if __SIZEOF_LONG__ == 8
typedef long               __int64_t;
typedef unsigned long      __uint64_t;
#elif __SIZEOF_LONG__ == 4
__extension__
typedef long long          __int64_t;
__extension__
typedef unsigned long long __uint64_t;
#else
#error unsupported long size
#endif

/* Keep uint64_t/int64_t consistent with __uint64_t/__int64_t in this shim.
   FreeBSD sys/_types.h uses __uint64_t for uint64_t (unsigned long on LP64),
   while Darling libc _types/_uint64_t.h uses `unsigned long long`.  Those are
   distinct C types even on LP64; mixing them causes redefinition errors.
   Defining the canonical _UINT64_T/_INT64_T guards here makes later headers
   (both FreeBSD and Darling libc) skip their own conflicting typedefs. */
#ifndef _INT64_T
#define _INT64_T
typedef __int64_t          int64_t;
#endif
#ifndef _UINT64_T
#define _UINT64_T
typedef __uint64_t         uint64_t;
#endif

/* Base FreeBSD sys/_types.h names needed when a host tool includes FreeBSD
   headers (pwd.h, grp.h, netdb.h, ...) while this shim is force-included.
   Values match /usr/include/sys/_types.h on LP64.  We define only the __*_t
   base names (not the public *_t or *_DECLARED guards) so FreeBSD headers can
   still emit their own public typedefs (size_t, gid_t, ...) on top of these.
   Setting *_DECLARED here caused a regression: stdio.h/pwd.h saw the guard and
   skipped the public typedef, leaving size_t/time_t undeclared.
   Same-type typedef redefinition is allowed in C11, so a later sys/_types.h
   include is harmless. */
/* Darwin ABI: size_t/ssize_t are unsigned long/long on all supported Darwin
   archs (LP64 and ILP32).  Using __SIZE_TYPE__ keeps this correct in fat
   (-arch i386 -arch x86_64) builds where a fixed ILP32 typedef would make
   libcxx operator new reject 'unsigned int' on i386-apple-darwin. */
typedef __SIZE_TYPE__      __size_t;
#ifndef __ssize_t_defined
#define __ssize_t_defined
typedef long               __ssize_t;
#endif
typedef __uint32_t         __gid_t;
typedef __uint32_t         __uid_t;
typedef long               __time_t;       /* matches sys/_types.h __darwin_time_t */
typedef __uint16_t         __mode_t;
typedef __int32_t          __pid_t;
typedef __int64_t          __off_t;
typedef __uint64_t         __dev_t;
typedef __uint64_t         __ino_t;
typedef __uint64_t         __nlink_t;
typedef unsigned int       __useconds_t;
typedef long               __suseconds_t;
typedef __uint32_t         __socklen_t;
typedef __int32_t          __clock_t;
typedef __int64_t          __rlim_t;       /* resource limit - matches sys/_types.h */

#ifndef __darwin_ptrdiff_t
#ifdef __LP64__
typedef long                __darwin_ptrdiff_t;
#else
typedef int                 __darwin_ptrdiff_t;
#endif
#endif

#ifndef __darwin_wchar_t
typedef int                 __darwin_wchar_t;
#endif

#ifndef __darwin_wint_t
typedef int                 __darwin_wint_t;
#endif

/* Control #119: the rest of the __darwin_* set that i386/_types.h would provide
   (inventory of sys/_types/_*.h), so no SDK header has to pull it from the
   blocked header. */
#ifndef __darwin_ct_rune_t
typedef int                 __darwin_ct_rune_t;
#endif

#ifdef __APPLE__
/* Darwin/SDK target: i386/_types.h is blocked, so supply __mbstate_t here.
   A union is a distinct C type per definition, so this must NOT be defined on
   the FreeBSD host target, where <sys/_types.h> provides it — two definitions
   would be a conflicting redefinition even with an identical body. */
typedef union {
    char        __mbstate8[128];
    long long   _mbstateL;
} __mbstate_t;
#ifndef __darwin_mbstate_t
typedef __mbstate_t         __darwin_mbstate_t;
#endif
#endif /* __APPLE__ */

#ifndef __darwin_va_list
typedef __builtin_va_list   __darwin_va_list;
#endif

#ifndef __darwin_rune_t
typedef __darwin_wchar_t    __darwin_rune_t;
#endif

#ifndef __darwin_clock_t
typedef unsigned long       __darwin_clock_t;
#endif

#ifndef __darwin_socklen_t
typedef __uint32_t          __darwin_socklen_t;
#endif

#ifndef __darwin_time_t
typedef long                __darwin_time_t;
#endif

/* Darwin-specific types that mach headers need */
#ifndef __darwin_natural_t
typedef unsigned int        __darwin_natural_t;
#endif

#ifndef __darwin_intptr_t
#ifdef __LP64__
typedef long                __darwin_intptr_t;
#else
typedef int                 __darwin_intptr_t;
#endif
#endif

#ifndef __darwin_mach_port_t
typedef unsigned int        __darwin_mach_port_t;
#endif

/* UUID type for mach headers */
#ifndef __darwin_uuid_t
typedef unsigned char       __darwin_uuid_t[16];
#endif

/* Darwin size/ssize types (used by flat SDK sys/_types headers) */
#ifndef __darwin_ssize_t
typedef long                __darwin_ssize_t;
#endif

#ifndef __darwin_size_t
typedef __SIZE_TYPE__       __darwin_size_t;
#endif

/* fsid_t — Darwin mach headers need it as a full struct definition.
   FreeBSD sys/mount.h also defines it; block that with _FSID_T guard. */
#ifndef _FSID_T
#define _FSID_T
typedef struct fsid { long val[2]; } fsid_t;
#endif

/* user_addr_t — Control #117: left to the SDK's i386/types.h, which defines it
   as u_int64_t (unsigned long long on the Darwin ABI). Defining it here as
   `unsigned long` collided with that (i386/types.h:97 typedef redefinition).
   The _USER_ADDR_T guard is kept so FreeBSD headers stay blocked. */
#ifndef _USER_ADDR_T
#define _USER_ADDR_T
#endif

/* proc_regionfilename and abort_with_payload: the Darwin SDK declares these in
   libproc.h / sys/reason.h with uint64_t/uint32_t types.  The shim previously
   declared incompatible signatures (char* vs void*, wrong arg names/types) which
   conflicted when the real SDK header was also included.  Provide the declarations
   only when the SDK headers have NOT been included; use the same scalar types the
   SDK uses (uint64_t/uint32_t from our guarded typedefs above). */
#ifndef __DARLING_SYSCALL_DECLS
#define __DARLING_SYSCALL_DECLS
#ifdef __cplusplus
extern "C" {
#endif
#ifndef _LIBPROC_H_
int proc_regionfilename(int pid, __uint64_t address, void *buffer, __uint32_t buffersize);
#endif
#ifndef _REASON_H_
void abort_with_payload(__uint32_t reason_namespace, __uint64_t reason_code, void *payload, __uint32_t payload_size, const char *reason_string, __uint64_t reason_flags);
#endif
#ifdef __cplusplus
}
#endif
#endif

/* CrashReporterClient definitions — inlined to avoid -include <stdint.h> 
   from the flat SDK which pulls in unresolvable Darwin type chains */
#ifndef DARLING_CR_HAS_EXTERNAL_DEFS
#ifndef CRASHREPORTERCLIENT_H_
#define CRASHREPORTERCLIENT_H_

#define CRASHREPORTER_ANNOTATIONS_SECTION "__crash_info"
#define CRASHREPORTER_ANNOTATIONS_VERSION 5
#define CRASH_REPORTER_CLIENT_HIDDEN __attribute__((visibility("hidden")))

#ifdef __cplusplus
extern "C" {
#endif

inline void CRSetCrashLogMessage(const char* text) { (void)text; }
inline void CRSetCrashLogMessage2(const char* path) { (void)path; }
inline const char* CRGetCrashLogMessage(void) { return 0; }

struct crashreporter_annotations_t {
    unsigned long long version;
    unsigned long long message;
    unsigned long long signature_string;
    unsigned long long backtrace;
    unsigned long long message2;
    unsigned long long thread;
    unsigned long long dialog_mode;
    unsigned long long abort_cause;
};

CRASH_REPORTER_CLIENT_HIDDEN
extern struct crashreporter_annotations_t gCRAnnotations;

#ifdef __cplusplus
}
#endif
#endif /* CRASHREPORTERCLIENT_H_ */
#endif /* DARLING_CR_HAS_EXTERNAL_DEFS */

/* mach_port_t is typically unsigned int on x86_64 */
#ifndef _SYS__TYPES_MACH_PORT_T
#define _SYS__TYPES_MACH_PORT_T
#endif

#endif /* _FREEBSD_MIG_COMPAT_H */
