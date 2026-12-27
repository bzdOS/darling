/*
 This file is part of Darling.

 Copyright (C) 2020 Lubos Dolezel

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

#import <IOSurface/IOSurface.h>
#import <IOSurface/IOSurfaceObjC.h>
#import <xpc/private/mach_send.h>
#import "IOSurfaceInternal.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "../../../include/darling/env_switch.h"

CFTypeID IOSurfaceGetTypeID(void)
{
	return (CFTypeID) [IOSurface self];
}

IOSurfaceRef _Nullable IOSurfaceCreate(CFDictionaryRef properties)
{
	return (IOSurfaceRef) [[IOSurface alloc] initWithProperties: (NSDictionary*) properties];
}

IOSurfaceRef _Nullable IOSurfaceLookup(IOSurfaceID csid)
{
	return (IOSurfaceRef) [[IOSurface alloc] initWithSurfaceID: csid];
}

IOSurfaceID IOSurfaceGetID(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer surfaceID];
}

/* START_IOSURFACE_TRANSPORT */
mach_port_t IOSurfaceCreateMachPort(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer copyMachPort];
}

IOSurfaceRef _Nullable IOSurfaceLookupFromMachPort(mach_port_t port)
{
	return (IOSurfaceRef) [[IOSurface alloc] initWithMachPort: port];
}

xpc_object_t IOSurfaceCreateXPCObject(IOSurfaceRef surface)
{
	mach_port_t port = IOSurfaceCreateMachPort(surface);
	xpc_object_t object;

	if (!MACH_PORT_VALID(port))
		return NULL;
	object = xpc_mach_send_create(port);	/* takes a reference of its own */
	mach_port_deallocate(mach_task_self(), port);
	return object;
}

IOSurfaceRef IOSurfaceLookupFromXPCObject(xpc_object_t obj)
{
	if (obj == NULL || xpc_get_type(obj) != XPC_TYPE_MACH_SEND)
		return NULL;
	return IOSurfaceLookupFromMachPort(xpc_mach_send_get_right(obj));
}
/* END_IOSURFACE_TRANSPORT */

kern_return_t IOSurfaceLock(IOSurfaceRef buffer, IOSurfaceLockOptions options, uint32_t * _Nullable seed)
{
	/* a message to nil would report success */
	if (buffer == NULL)
		return KERN_INVALID_ARGUMENT;
	return [(IOSurface*)buffer lockWithOptions: options seed: seed];
}

kern_return_t IOSurfaceUnlock(IOSurfaceRef buffer, IOSurfaceLockOptions options, uint32_t * _Nullable seed)
{
	if (buffer == NULL)
		return KERN_INVALID_ARGUMENT;
	return [(IOSurface*)buffer unlockWithOptions: options seed: seed];
}

size_t IOSurfaceGetAllocSize(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer allocationSize];
}

size_t IOSurfaceGetWidth(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer width];
}

size_t IOSurfaceGetHeight(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer height];
}

void *IOSurfaceGetBaseAddress(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer baseAddress];
}

OSType IOSurfaceGetPixelFormat(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer pixelFormat];
}

/* START_IOSURFACE_VALUES_API */
void IOSurfaceSetValue(IOSurfaceRef buffer, CFStringRef key, CFTypeRef value)
{
	[(IOSurface*)buffer setAttachment: (id) value forKey: (NSString*) key];
}

CFTypeRef _Nullable IOSurfaceCopyValue(IOSurfaceRef buffer, CFStringRef key)
{
	@autoreleasepool {
		return (CFTypeRef) [[(IOSurface*) buffer attachmentForKey: (NSString*) key] retain];
	}
}

void IOSurfaceRemoveValue(IOSurfaceRef buffer, CFStringRef key)
{
	[(IOSurface*)buffer removeAttachmentForKey: (NSString*) key];
}

void IOSurfaceSetValues(IOSurfaceRef buffer, CFDictionaryRef keysAndValues)
{
	[(IOSurface*)buffer setAllAttachments: (NSDictionary*)keysAndValues];
}

CFDictionaryRef _Nullable IOSurfaceCopyAllValues(IOSurfaceRef buffer)
{
	@autoreleasepool {
		return (CFDictionaryRef) [[(IOSurface*)buffer allAttachments] retain];
	}
}

void IOSurfaceRemoveAllValues(IOSurfaceRef buffer)
{
	[(IOSurface*)buffer removeAllAttachments];
}
/* END_IOSURFACE_VALUES_API */

size_t IOSurfaceGetBytesPerRow(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer bytesPerRow];
}

void IOSurfaceIncrementUseCount(IOSurfaceRef buffer)
{
	[(IOSurface*)buffer incrementUseCount];
}

void IOSurfaceDecrementUseCount(IOSurfaceRef buffer)
{
	[(IOSurface*)buffer decrementUseCount];
}

int32_t IOSurfaceGetUseCount(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer localUseCount];
}

size_t IOSurfaceGetPlaneCount(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer planeCount];
}

uint32_t IOSurfaceGetSeed(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer seed];
}

/* START_IOSURFACE_PIXELS_LOOKUP */
extern IOSurface *ios_surface_copy_for_pixels(const void *bytes);

IOSurfaceRef IOSurfaceCopyForBaseAddress(const void *bytes)
{
	return (IOSurfaceRef) ios_surface_copy_for_pixels(bytes);
}
/* END_IOSURFACE_PIXELS_LOOKUP */

size_t IOSurfaceGetWidthOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer widthOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetHeightOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer heightOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetBytesPerElementOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer bytesPerElementOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetBytesPerRowOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer bytesPerRowOfPlaneAtIndex: planeIndex];
}

void *IOSurfaceGetBaseAddressOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer baseAddressOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetElementWidthOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer elementWidthOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetElementHeightOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return [(IOSurface*)buffer elementHeightOfPlaneAtIndex: planeIndex];
}

size_t IOSurfaceGetBytesPerElement(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer bytesPerElement];
}

size_t IOSurfaceGetElementWidth(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer elementWidth];
}

size_t IOSurfaceGetElementHeight(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer elementHeight];
}

/* START_IOSURFACE_COMPONENTS */
/* the component layout of a plane is not recorded, so every query answers "unknown" */
size_t IOSurfaceGetNumberOfComponentsOfPlane(IOSurfaceRef buffer, size_t planeIndex)
{
	return 0;
}

IOSurfaceComponentName IOSurfaceGetNameOfComponentOfPlane(IOSurfaceRef buffer, size_t planeIndex, size_t componentIndex)
{
	return kIOSurfaceComponentNameUnknown;
}

IOSurfaceComponentType IOSurfaceGetTypeOfComponentOfPlane(IOSurfaceRef buffer, size_t planeIndex, size_t componentIndex)
{
	return kIOSurfaceComponentTypeUnknown;
}

IOSurfaceComponentRange IOSurfaceGetRangeOfComponentOfPlane(IOSurfaceRef buffer, size_t planeIndex, size_t componentIndex)
{
	return kIOSurfaceComponentRangeUnknown;
}

size_t IOSurfaceGetBitDepthOfComponentOfPlane(IOSurfaceRef buffer, size_t planeIndex, size_t componentIndex)
{
	return 0;
}

size_t IOSurfaceGetBitOffsetOfComponentOfPlane(IOSurfaceRef buffer, size_t planeIndex, size_t componentIndex)
{
	return 0;
}

IOSurfaceSubsampling IOSurfaceGetSubsampling(IOSurfaceRef buffer)
{
	return kIOSurfaceSubsamplingUnknown;
}
/* END_IOSURFACE_COMPONENTS */

Boolean IOSurfaceAllowsPixelSizeCasting(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer allowsPixelSizeCasting];
}

Boolean IOSurfaceIsInUse(IOSurfaceRef buffer)
{
	return [(IOSurface*)buffer isInUse];
}

kern_return_t IOSurfaceSetPurgeable(IOSurfaceRef buffer, uint32_t newState, uint32_t * _Nullable oldState)
{
	if (buffer == NULL)
		return KERN_INVALID_ARGUMENT;
	return [(IOSurface*)buffer setPurgeable:newState oldState:oldState];
}

/* START_IOSURFACE_TRACE_RING
 * Contract: with DARLING_IOSURFACE_TRACE set to a directory, every process owns one mmap ring
 * file named ios-trace-<pid>.ring: a 32-byte header followed by 4096 fixed 64-byte records.
 * A record carries monotonic nanoseconds, pid, tid, surface id, seed, lock/unlock and ro/rw
 * flags, and, for rw unlocks, 8 middle bytes of the Y and UV planes. Without the switch the
 * hot path checks one cached flag and does nothing. */
#define IOS_TRACE_MAGIC 0x494F535452414345ULL
#define IOS_TRACE_VERSION 1
#define IOS_TRACE_CAPACITY 4096

typedef struct {
	_Atomic uint64_t magic;
	uint32_t version;
	uint32_t record_size;
	uint32_t capacity;
	uint32_t reserved;
	_Atomic uint64_t seq;
} ios_trace_header;

typedef struct {
	uint64_t seq;
	uint64_t time_ns;
	uint32_t pid;
	uint32_t tid;
	uint32_t surface_id;
	uint32_t seed;
	uint32_t op;
	uint32_t rw;
	uint8_t y[8];
	uint8_t uv[8];
	uint32_t reserved[2];
} ios_trace_record;

static ios_trace_header *ios_trace_ring = NULL;
static pthread_once_t ios_trace_once = PTHREAD_ONCE_INIT;

int ios_trace_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
		enabled = darling_env_value_on(getenv("DARLING_IOSURFACE_TRACE"));
	return enabled;
}

static void ios_trace_setup(void)
{
	const char *dir = getenv("DARLING_IOSURFACE_TRACE");
	char path[1024];
	size_t size;
	int fd;
	void *map;

	if (dir == NULL || !darling_env_value_on(dir))
		return;
	snprintf(path, sizeof(path), "%s/ios-trace-%d.ring", dir, (int)getpid());
	fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0644);
	if (fd < 0)
		return;
	fchmod(fd, 0644);
	size = sizeof(ios_trace_header) + IOS_TRACE_CAPACITY * sizeof(ios_trace_record);
	if (ftruncate(fd, (off_t)size) != 0) {
		close(fd);
		return;
	}
	map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return;
	ios_trace_header *header = (ios_trace_header *)map;
	header->version = IOS_TRACE_VERSION;
	header->record_size = (uint32_t)sizeof(ios_trace_record);
	header->capacity = IOS_TRACE_CAPACITY;
	atomic_store_explicit(&header->seq, 0, memory_order_relaxed);
	atomic_store_explicit(&header->magic, IOS_TRACE_MAGIC, memory_order_release);
	ios_trace_ring = header;
}

void ios_trace_event(int op, int rw, uint32_t surface_id, uint32_t seed,
                     const uint8_t y[8], const uint8_t uv[8])
{
	ios_trace_record *record;
	uint64_t seq;
	struct timespec ts;

	if (!ios_trace_enabled())
		return;
	pthread_once(&ios_trace_once, ios_trace_setup);
	if (ios_trace_ring == NULL)
		return;
	seq = atomic_fetch_add_explicit(&ios_trace_ring->seq, 1, memory_order_relaxed) + 1;
	record = (ios_trace_record *)((uint8_t *)(ios_trace_ring + 1) +
	          ((seq - 1) & (IOS_TRACE_CAPACITY - 1)) * sizeof(ios_trace_record));
	clock_gettime(CLOCK_MONOTONIC, &ts);
	record->seq = seq;
	record->time_ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
	record->pid = (uint32_t)getpid();
	record->tid = (uint32_t)(uintptr_t)pthread_self();
	record->surface_id = surface_id;
	record->seed = seed;
	record->op = (uint32_t)op;
	record->rw = (uint32_t)(rw ? 1 : 0);
	if (y != NULL)
		memcpy(record->y, y, 8);
	else
		memset(record->y, 0, 8);
	if (uv != NULL)
		memcpy(record->uv, uv, 8);
	else
		memset(record->uv, 0, 8);
	record->reserved[0] = 0;
	record->reserved[1] = 0;
	atomic_thread_fence(memory_order_release);
}
/* END_IOSURFACE_TRACE_RING */
