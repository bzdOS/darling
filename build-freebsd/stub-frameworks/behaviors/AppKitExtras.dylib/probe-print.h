/* probe-print.h - whether the window probes print a line for every call.
 * They sit on calls AppKit makes on every turn of its event loop, and each line is a write made by the thread that draws.
 * So a probe prints when what it saw differs from what it printed last; DARLING_APPKIT_TRACE=1 prints every call. */
#ifndef BEHAVIORS_PROBE_PRINT_H
#define BEHAVIORS_PROBE_PRINT_H
#include "../../../../src/include/darling/env_switch.h"
extern char *getenv(const char *name);

DARLING_ENV_SWITCH_CACHED(probe_every_call, "DARLING_APPKIT_TRACE")
#endif
