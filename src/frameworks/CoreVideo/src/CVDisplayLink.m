/*
 This file is part of Darling.

 Darling is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 Darling is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/

/*
 * There is no vertical blank signal to hook here, so every running display link has a thread of its
 * own that calls the output callback at the refresh rate of its display, paced on the monotonic clock.
 */

#import <Foundation/Foundation.h>
#include <CoreVideo/CVDisplayLink.h>
#include <Block.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern id NSThreadSharedInstanceDoNotCreate(NSString *className);

/* the AppKit methods used to find the screen of a GL context, without linking against AppKit */
@interface NSObject (CVDisplayLinkWindowHosts)
+ (id) sharedApplication;
- (NSArray *) windows;
- (id) platformWindow;
- (CGLContextObj) cglContext;
- (id) screen;
- (CGDirectDisplayID) cgDirectDisplayID;
@end

#define CV_NANOSECONDS_PER_SECOND 1000000000ull
#define CV_DEFAULT_REFRESH_RATE 60.0

const CVTime kCVZeroTime = { 0, 1, 0 };
const CVTime kCVIndefiniteTime = { 0, 0, kCVTimeIsIndefinite };

/* START_CVDISPLAYLINK_STATE */
/* shared by the object and by the link's threads, and freed by whoever drops it last */
typedef struct {
	pthread_mutex_t lock;
	pthread_cond_t idle;		/* signalled when a callback returns */
	unsigned refs;			/* the object and each live thread */
	uint64_t generation;		/* a thread goes on while this is the value it was started with */
	Boolean running;
	unsigned callbacks_in_flight;
	CVDisplayLinkRef link;		/* not retained: releasing the object stops the thread first */
	CVDisplayLinkOutputCallback callback;
	void *user_info;
	CVDisplayLinkOutputHandler handler;
	CGDirectDisplayID display;
	uint64_t period;		/* nanoseconds */
} cv_link;

typedef struct {
	cv_link *state;
	uint64_t generation;
} cv_link_start_info;

static pthread_once_t cv_once = PTHREAD_ONCE_INIT;
static pthread_key_t cv_thread_key;	/* set in a link thread to the state it serves */
static mach_timebase_info_data_t cv_timebase;

static void cv_initialize(void)
{
	pthread_key_create(&cv_thread_key, NULL);
	mach_timebase_info(&cv_timebase);
}

static uint64_t cv_nanoseconds(uint64_t absolute)
{
	return absolute * cv_timebase.numer / cv_timebase.denom;
}

static uint64_t cv_now(void)
{
	return cv_nanoseconds(mach_absolute_time());
}

static void cv_fill_time_stamp(CVTimeStamp *time_stamp, uint64_t nanoseconds, uint64_t period)
{
	memset(time_stamp, 0, sizeof(*time_stamp));
	time_stamp->videoTimeScale = (int32_t)CV_NANOSECONDS_PER_SECOND;
	time_stamp->videoTime = (int64_t)nanoseconds;
	time_stamp->hostTime = nanoseconds * cv_timebase.denom / cv_timebase.numer;
	time_stamp->rateScalar = 1.0;
	time_stamp->videoRefreshPeriod = (int64_t)period;
	time_stamp->flags = kCVTimeStampVideoTimeValid | kCVTimeStampHostTimeValid | kCVTimeStampRateScalarValid |
	    kCVTimeStampVideoRefreshPeriodValid;
}
/* END_CVDISPLAYLINK_STATE */

/* START_CVDISPLAYLINK_REFRESH_RATE */
/*
 * The rate of the display's current mode, 60 Hz where it cannot be asked. The window backend is asked
 * only if this thread already has a connection that can answer: not every backend implements the
 * question, and no connection is opened just for this.
 */
static double cv_refresh_rate(CGDirectDisplayID display)
{
	id server = NSThreadSharedInstanceDoNotCreate(@"NSDisplay");
	double rate = 0;

	if (server != nil && [server respondsToSelector: NSSelectorFromString(@"currentModeForScreen:")]) {
		CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display);

		if (mode != NULL) {
			rate = CGDisplayModeGetRefreshRate(mode);
			CGDisplayModeRelease(mode);
		}
	}
	return (rate >= 1.0 && rate <= 1000.0) ? rate : CV_DEFAULT_REFRESH_RATE;
}

static uint64_t cv_refresh_period(CGDirectDisplayID display)
{
	return (uint64_t)((double)CV_NANOSECONDS_PER_SECOND / cv_refresh_rate(display));
}
/* END_CVDISPLAYLINK_REFRESH_RATE */

/* START_CVDISPLAYLINK_THREAD */
static void cv_link_unref(cv_link *state)
{
	unsigned refs;

	pthread_mutex_lock(&state->lock);
	refs = --state->refs;
	pthread_mutex_unlock(&state->lock);
	if (refs != 0)
		return;

	if (state->handler != NULL)
		Block_release(state->handler);
	pthread_cond_destroy(&state->idle);
	pthread_mutex_destroy(&state->lock);
	free(state);
}

static void cv_sleep_until(uint64_t deadline)
{
	uint64_t now;

	while ((now = cv_now()) < deadline) {
		struct timespec left;

		left.tv_sec = (deadline - now) / CV_NANOSECONDS_PER_SECOND;
		left.tv_nsec = (deadline - now) % CV_NANOSECONDS_PER_SECOND;
		nanosleep(&left, NULL);
	}
}

static void *cv_link_thread(void *argument)
{
	cv_link_start_info start = *(cv_link_start_info *)argument;
	cv_link *state = start.state;
	uint64_t period, deadline;

	free(argument);
	pthread_setname_np("CVDisplayLink");
	pthread_setspecific(cv_thread_key, state);

	pthread_mutex_lock(&state->lock);
	period = state->period;
	pthread_mutex_unlock(&state->lock);
	deadline = cv_now() + period;

	for (;;) {
		CVDisplayLinkOutputCallback callback;
		CVDisplayLinkOutputHandler handler;
		CVDisplayLinkRef link;
		void *user_info;

		cv_sleep_until(deadline);

		pthread_mutex_lock(&state->lock);
		if (state->generation != start.generation) {
			pthread_mutex_unlock(&state->lock);
			break;
		}
		period = state->period;
		callback = state->callback;
		user_info = state->user_info;
		handler = state->handler != NULL ? Block_copy(state->handler) : NULL;
		link = state->link;
		state->callbacks_in_flight++;
		pthread_mutex_unlock(&state->lock);

		@autoreleasepool {
			CVTimeStamp now, output;
			CVOptionFlags flags_out = 0;
			uint64_t time = cv_now();

			cv_fill_time_stamp(&now, time, period);
			cv_fill_time_stamp(&output, time + period, period);
			if (handler != NULL)
				handler(link, &now, &output, 0, &flags_out);
			else if (callback != NULL)
				callback(link, &now, &output, 0, &flags_out, user_info);
		}
		if (handler != NULL)
			Block_release(handler);

		pthread_mutex_lock(&state->lock);
		state->callbacks_in_flight--;
		pthread_cond_broadcast(&state->idle);
		pthread_mutex_unlock(&state->lock);

		/* after a stall go on from the present instead of firing the missed beats at once */
		deadline += period;
		if (deadline <= cv_now())
			deadline = cv_now() + period;
	}

	cv_link_unref(state);
	return NULL;
}

static CVReturn cv_link_start(cv_link *state)
{
	cv_link_start_info *start;
	pthread_attr_t attributes;
	pthread_t thread;
	uint64_t period = cv_refresh_period(state->display);
	CVReturn result = kCVReturnSuccess;

	pthread_mutex_lock(&state->lock);
	if (state->running) {
		result = kCVReturnDisplayLinkAlreadyRunning;
	} else if (state->callback == NULL && state->handler == NULL) {
		result = kCVReturnDisplayLinkCallbacksNotSet;
	} else if ((start = malloc(sizeof(*start))) == NULL) {
		result = kCVReturnAllocationFailed;
	} else {
		start->state = state;
		start->generation = ++state->generation;
		state->period = period;
		state->refs++;
		pthread_attr_init(&attributes);
		pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
		if (pthread_create(&thread, &attributes, cv_link_thread, start) == 0) {
			state->running = true;
		} else {
			state->refs--;
			free(start);
			result = kCVReturnError;
		}
		pthread_attr_destroy(&attributes);
	}
	pthread_mutex_unlock(&state->lock);
	return result;
}

/* no callback of the link runs after this returns, unless it was called from one */
static CVReturn cv_link_stop(cv_link *state)
{
	CVReturn result;

	pthread_mutex_lock(&state->lock);
	result = state->running ? kCVReturnSuccess : kCVReturnDisplayLinkNotRunning;
	state->running = false;
	state->generation++;
	if (pthread_getspecific(cv_thread_key) != state) {
		while (state->callbacks_in_flight != 0)
			pthread_cond_wait(&state->idle, &state->lock);
	}
	pthread_mutex_unlock(&state->lock);
	return result;
}
/* END_CVDISPLAYLINK_THREAD */

/* START_CVDISPLAYLINK_OBJECT */
@interface CVDisplayLinkImpl : NSObject {
@public
	cv_link *_state;
}
@end

@implementation CVDisplayLinkImpl

- (CFTypeID) _cfTypeID
{
	return CVDisplayLinkGetTypeID();
}

- (void) dealloc
{
	if (_state != NULL) {
		cv_link_stop(_state);
		cv_link_unref(_state);
	}
	[super dealloc];
}

@end

static cv_link *cv_state(CVDisplayLinkRef displayLink)
{
	return displayLink != NULL ? ((CVDisplayLinkImpl *)displayLink)->_state : NULL;
}

CFTypeID CVDisplayLinkGetTypeID(void)
{
	return (CFTypeID)[CVDisplayLinkImpl self];
}

static CVReturn cv_link_create(CGDirectDisplayID display, CVDisplayLinkRef *displayLinkOut)
{
	CVDisplayLinkImpl *link;
	cv_link *state;

	if (displayLinkOut == NULL)
		return kCVReturnInvalidArgument;
	*displayLinkOut = NULL;
	if (display == kCGNullDirectDisplay)
		return kCVReturnInvalidArgument;

	pthread_once(&cv_once, cv_initialize);
	state = calloc(1, sizeof(*state));
	link = [[CVDisplayLinkImpl alloc] init];
	if (state == NULL || link == nil) {
		free(state);
		[link release];
		return kCVReturnAllocationFailed;
	}
	pthread_mutex_init(&state->lock, NULL);
	pthread_cond_init(&state->idle, NULL);
	state->refs = 1;
	state->link = (CVDisplayLinkRef)link;
	state->display = display;
	state->period = (uint64_t)((double)CV_NANOSECONDS_PER_SECOND / CV_DEFAULT_REFRESH_RATE);
	link->_state = state;
	*displayLinkOut = (CVDisplayLinkRef)link;
	return kCVReturnSuccess;
}

CVReturn CVDisplayLinkCreateWithCGDisplay(CGDirectDisplayID displayID, CVDisplayLinkRef *displayLinkOut)
{
	return cv_link_create(displayID, displayLinkOut);
}

CVReturn CVDisplayLinkCreateWithCGDisplays(CGDirectDisplayID *displayArray, CFIndex count, CVDisplayLinkRef *displayLinkOut)
{
	if (displayArray == NULL || count < 1)
		return kCVReturnInvalidArgument;
	return cv_link_create(displayArray[0], displayLinkOut);
}

CVReturn CVDisplayLinkCreateWithOpenGLDisplayMask(CGOpenGLDisplayMask mask, CVDisplayLinkRef *displayLinkOut)
{
	return cv_link_create(CGOpenGLDisplayMaskToDisplayID(mask), displayLinkOut);
}

CVReturn CVDisplayLinkCreateWithActiveCGDisplays(CVDisplayLinkRef *displayLinkOut)
{
	return cv_link_create(CGMainDisplayID(), displayLinkOut);
}

CVDisplayLinkRef CVDisplayLinkRetain(CVDisplayLinkRef displayLink)
{
	return (CVDisplayLinkRef)[(id)displayLink retain];
}

void CVDisplayLinkRelease(CVDisplayLinkRef displayLink)
{
	[(id)displayLink release];
}
/* END_CVDISPLAYLINK_OBJECT */

/* START_CVDISPLAYLINK_DISPLAY */
CVReturn CVDisplayLinkSetCurrentCGDisplay(CVDisplayLinkRef displayLink, CGDirectDisplayID displayID)
{
	cv_link *state = cv_state(displayLink);
	uint64_t period;

	if (state == NULL || displayID == kCGNullDirectDisplay)
		return kCVReturnInvalidArgument;

	period = cv_refresh_period(displayID);
	pthread_mutex_lock(&state->lock);
	state->display = displayID;
	state->period = period;
	pthread_mutex_unlock(&state->lock);
	return kCVReturnSuccess;
}

CVReturn CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext(CVDisplayLinkRef displayLink, CGLContextObj cglContext,
    CGLPixelFormatObj cglPixelFormat)
{
	NSArray *windows;

	if (cv_state(displayLink) == NULL)
		return kCVReturnInvalidArgument;

	windows = [[NSClassFromString(@"NSApplication") sharedApplication] windows];
	for (id window in windows) {
		if ([[window platformWindow] cglContext] == cglContext)
			return CVDisplayLinkSetCurrentCGDisplay(displayLink, [[window screen] cgDirectDisplayID]);
	}
	return kCVReturnError;
}

CGDirectDisplayID CVDisplayLinkGetCurrentCGDisplay(CVDisplayLinkRef displayLink)
{
	cv_link *state = cv_state(displayLink);
	CGDirectDisplayID display;

	if (state == NULL)
		return kCGNullDirectDisplay;

	pthread_mutex_lock(&state->lock);
	display = state->display;
	pthread_mutex_unlock(&state->lock);
	return display;
}

CVTime CVDisplayLinkGetNominalOutputVideoRefreshPeriod(CVDisplayLinkRef displayLink)
{
	CVTime time = kCVIndefiniteTime;

	if (displayLink == NULL)
		return time;

	time.flags = 0;
	time.timeValue = 1000;
	time.timeScale = (int32_t)(cv_refresh_rate(CVDisplayLinkGetCurrentCGDisplay(displayLink)) * 1000.0 + 0.5);
	return time;
}

CVTime CVDisplayLinkGetOutputVideoLatency(CVDisplayLinkRef displayLink)
{
	return displayLink != NULL ? kCVZeroTime : kCVIndefiniteTime;
}

double CVDisplayLinkGetActualOutputVideoRefreshPeriod(CVDisplayLinkRef displayLink)
{
	cv_link *state = cv_state(displayLink);
	double seconds = 0.0;

	if (state == NULL)
		return seconds;

	pthread_mutex_lock(&state->lock);
	if (state->running)
		seconds = (double)state->period / CV_NANOSECONDS_PER_SECOND;
	pthread_mutex_unlock(&state->lock);
	return seconds;
}
/* END_CVDISPLAYLINK_DISPLAY */

/* START_CVDISPLAYLINK_CONTROL */
CVReturn CVDisplayLinkSetOutputCallback(CVDisplayLinkRef displayLink, CVDisplayLinkOutputCallback callback, void *userInfo)
{
	cv_link *state = cv_state(displayLink);
	CVDisplayLinkOutputHandler handler;

	if (state == NULL)
		return kCVReturnInvalidArgument;

	pthread_mutex_lock(&state->lock);
	handler = state->handler;
	state->handler = NULL;
	state->callback = callback;
	state->user_info = userInfo;
	pthread_mutex_unlock(&state->lock);
	if (handler != NULL)
		Block_release(handler);
	return kCVReturnSuccess;
}

CVReturn CVDisplayLinkSetOutputHandler(CVDisplayLinkRef displayLink, CVDisplayLinkOutputHandler handler)
{
	cv_link *state = cv_state(displayLink);
	CVDisplayLinkOutputHandler copy, previous;

	if (state == NULL || handler == NULL)
		return kCVReturnInvalidArgument;

	copy = Block_copy(handler);
	pthread_mutex_lock(&state->lock);
	previous = state->handler;
	state->handler = copy;
	state->callback = NULL;
	state->user_info = NULL;
	pthread_mutex_unlock(&state->lock);
	if (previous != NULL)
		Block_release(previous);
	return kCVReturnSuccess;
}

CVReturn CVDisplayLinkStart(CVDisplayLinkRef displayLink)
{
	cv_link *state = cv_state(displayLink);

	return state != NULL ? cv_link_start(state) : kCVReturnInvalidArgument;
}

CVReturn CVDisplayLinkStop(CVDisplayLinkRef displayLink)
{
	cv_link *state = cv_state(displayLink);

	return state != NULL ? cv_link_stop(state) : kCVReturnInvalidArgument;
}

Boolean CVDisplayLinkIsRunning(CVDisplayLinkRef displayLink)
{
	cv_link *state = cv_state(displayLink);
	Boolean running;

	if (state == NULL)
		return false;

	pthread_mutex_lock(&state->lock);
	running = state->running;
	pthread_mutex_unlock(&state->lock);
	return running;
}

CVReturn CVDisplayLinkGetCurrentTime(CVDisplayLinkRef displayLink, CVTimeStamp *outTime)
{
	cv_link *state = cv_state(displayLink);
	uint64_t period;

	if (state == NULL || outTime == NULL)
		return kCVReturnInvalidArgument;

	pthread_mutex_lock(&state->lock);
	period = state->period;
	pthread_mutex_unlock(&state->lock);
	cv_fill_time_stamp(outTime, cv_now(), period);
	return kCVReturnSuccess;
}

CVReturn CVDisplayLinkTranslateTime(CVDisplayLinkRef displayLink, const CVTimeStamp *inTime, CVTimeStamp *outTime)
{
	cv_link *state = cv_state(displayLink);
	uint64_t nanoseconds, period;

	if (state == NULL || inTime == NULL || outTime == NULL)
		return kCVReturnInvalidArgument;

	/* video time here is the host time in nanoseconds, so either one gives the other */
	if (inTime->flags & kCVTimeStampHostTimeValid)
		nanoseconds = cv_nanoseconds(inTime->hostTime);
	else if (inTime->flags & kCVTimeStampVideoTimeValid)
		nanoseconds = (uint64_t)inTime->videoTime;
	else
		return kCVReturnInvalidArgument;

	pthread_mutex_lock(&state->lock);
	period = state->period;
	pthread_mutex_unlock(&state->lock);
	cv_fill_time_stamp(outTime, nanoseconds, period);
	return kCVReturnSuccess;
}
/* END_CVDISPLAYLINK_CONTROL */
