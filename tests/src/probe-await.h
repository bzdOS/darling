/* probe-await.h: a run-loop wait for a condition with one deadline, naming what was awaited if it times out.
 * A probe that waits for Wayland events must wait for the state those events produce, not for a number of
 * milliseconds: under load the compositor's answer can arrive after a fixed sleep has ended, and the next
 * case then reads a stale value and fails at random. Include this after the probe's ObjC helpers (id, C, S,
 * SEND, app, run_mode) and before its first wait. */
#ifndef PROBE_AWAIT_H
#define PROBE_AWAIT_H

#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define PROBE_AWAIT_SLICE 0.05
#define PROBE_AWAIT_DRAIN_LIMIT 256

static double probe_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void probe_pump(double seconds)
{
	id until = SEND(id, double)(C("NSDate"), S("dateWithTimeIntervalSinceNow:"), seconds);
	id event = SEND(id, unsigned long, id, id, signed char)(app,
		S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, until, run_mode, 1);
	if (event)
		SEND(void, id)(app, S("sendEvent:"), event);
}

/* A Wayland handler can set the state ready(ctx) reads while the AppKit events of that same delivery
 * are still queued. Deliver all pending events before returning so the views see them too. */
static void probe_drain(void)
{
	id past = SEND(id)(C("NSDate"), S("distantPast"));
	for (int i = 0; i < PROBE_AWAIT_DRAIN_LIMIT; i++) {
		id event = SEND(id, unsigned long, id, id, signed char)(app,
			S("nextEventMatchingMask:untilDate:inMode:dequeue:"), ~0UL, past, run_mode, 1);
		if (!event)
			return;
		SEND(void, id)(app, S("sendEvent:"), event);
	}
}

/* Pump events until ready(ctx) is true, or milliseconds have passed. On timeout print what was awaited
 * and what the probe actually saw; the caller still reports its case, with the timeout in the detail. */
static int probe_await(const char *what, int (*ready)(void *), void (*describe)(void *, char *, size_t),
		void *ctx, int milliseconds)
{
	double end = probe_now() + milliseconds / 1000.0;
	for (;;) {
		if (ready(ctx)) {
			probe_drain();
			return 1;
		}
		double left = end - probe_now();
		if (left <= 0)
			break;
		probe_pump(left < PROBE_AWAIT_SLICE ? left : PROBE_AWAIT_SLICE);
	}
	char got[256];
	describe(ctx, got, sizeof got);
	printf("PROBE-WAIT %s timed out (%s)\n", what, got);
	fflush(stdout);
	return 0;
}

#endif
