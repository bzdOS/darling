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
#import <Foundation/Foundation.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <crt_externs.h>
#include "../../../include/darling/env_switch.h"
#import "IOSurfaceInternal.h"

// The frame trace switch is asked while drawing: the environment is read once.
DARLING_ENV_SWITCH_CACHED(frameTraced, "DARLING_FRAME_TRACE")

extern int ios_trace_enabled(void);
extern void ios_trace_event(int op, int rw, uint32_t surface_id, uint32_t seed,
                            const uint8_t y[8], const uint8_t uv[8]);

/* START_IOSURFACE_READONLY_UNLOCK_SEED */
_Atomic uint64_t _iosurface_readonly_unlock_seed_checks = 0;
/* END_IOSURFACE_READONLY_UNLOCK_SEED */

extern id objc_initWeak(id *location, id value);
extern id objc_loadWeakRetained(id *location);
extern void objc_destroyWeak(id *location);

/* START_IOSURFACE_REGISTRY */
/*
 * IOSurfaceLookup finds the surfaces alive in this process. There is no system wide table without a kernel service; another
 * process gets a surface through its mach port (global lookup by ID is deprecated on macOS for the same reason).
 */
typedef struct ios_registration {
	struct ios_registration *next;
	id surface;		/* weak */
	uint32_t surface_id;
} ios_registration;

static pthread_mutex_t g_registryLock = PTHREAD_MUTEX_INITIALIZER;
static ios_registration *g_registry;

static ios_registration *ios_registry_add(id surface, uint32_t surface_id)
{
	ios_registration *entry = calloc(1, sizeof(*entry));

	if (entry == NULL)
		return NULL;
	entry->surface_id = surface_id;
	objc_initWeak(&entry->surface, surface);

	pthread_mutex_lock(&g_registryLock);
	entry->next = g_registry;
	g_registry = entry;
	pthread_mutex_unlock(&g_registryLock);
	return entry;
}

static void ios_registry_remove(ios_registration *entry)
{
	ios_registration **link;

	if (entry == NULL)
		return;
	pthread_mutex_lock(&g_registryLock);
	for (link = &g_registry; *link != NULL; link = &(*link)->next) {
		if (*link == entry) {
			*link = entry->next;
			break;
		}
	}
	pthread_mutex_unlock(&g_registryLock);
	objc_destroyWeak(&entry->surface);
	free(entry);
}

/* +1, or nil */
static id ios_registry_copy(uint32_t surface_id)
{
	ios_registration *entry;
	id found = nil;

	pthread_mutex_lock(&g_registryLock);
	for (entry = g_registry; entry != NULL && found == nil; entry = entry->next) {
		if (entry->surface_id == surface_id)
			found = objc_loadWeakRetained(&entry->surface);
	}
	pthread_mutex_unlock(&g_registryLock);
	return found;
}
/* END_IOSURFACE_REGISTRY */

/* START_IOSURFACE_TRACE */
/* Diagnostic, with DARLING_FRAME_TRACE set: which process made, sent out or received a surface. */
static void ios_trace(const char *event, const ios_geometry *geometry, BOOL ok)
{
	NSLog(@"FRAME-TRACE surface %s pid %d id %u width %zu height %zu bytes %zu result %s", event, (int)getpid(),
	      geometry != NULL ? (unsigned)geometry->surface_id : 0,
	      geometry != NULL ? (size_t)geometry->surface.width : 0,
	      geometry != NULL ? (size_t)geometry->surface.height : 0,
	      geometry != NULL ? (size_t)geometry->alloc_size : 0, ok ? "ok" : "failed");
}

/* One line per process: whose output arrives in the log, and what each pid was started as. */
__attribute__((constructor)) static void ios_trace_process(void)
{
	const char *type = "-";
	char **argv;
	int i;

	if (!frameTraced())
		return;
	argv = *_NSGetArgv();
	for (i = 1; i < *_NSGetArgc(); i++) {
		if (strncmp(argv[i], "--type=", 7) == 0)
			type = argv[i] + 7;
	}
	fprintf(stderr, "FRAME-TRACE surface process pid %d type %s\n", (int)getpid(), type);
}
/* END_IOSURFACE_TRACE */

typedef struct {
	mach_port_t entry;		/* one send right is held on it */
	ios_header *shared;
	ios_geometry geometry;		/* private, validated copy */
	_Atomic int32_t localUseCount;
	_Atomic int32_t lockCount;
	pthread_rwlock_t pixelsLock;
	ios_registration *registration;
} ImplData;

/* plane 0 of a surface without planes is the surface itself */
static const ios_plane *ios_plane_at(const ImplData *impl, NSUInteger index)
{
	if (impl->geometry.plane_count == 0)
		return index == 0 ? &impl->geometry.surface : NULL;
	return index < impl->geometry.plane_count ? &impl->geometry.planes[index] : NULL;
}

static void *ios_pixels(const ImplData *impl, const ios_plane *plane)
{
	return (uint8_t *)impl->shared + impl->geometry.data_offset + plane->offset;
}

/* START_IOSURFACE_TRACE_SAMPLE
 * Contract: on a write unlock, capture 8 bytes from the middle row and column of a plane;
 * a plane smaller than 8 bytes yields eight zeroes. */
static void ios_trace_sample(const ImplData *impl, const ios_plane *plane, uint8_t out[8])
{
	size_t offset;

	memset(out, 0, 8);
	if (plane == NULL || plane->size < 8 || plane->bytes_per_row == 0)
		return;
	offset = (size_t)plane->bytes_per_row * (plane->height / 2) + plane->bytes_per_row / 2;
	if (offset + 8 > plane->size)
		offset = (plane->size - 8) & ~(size_t)7;
	memcpy(out, (const uint8_t *)ios_pixels(impl, plane) + offset, 8);
}
/* END_IOSURFACE_TRACE_SAMPLE */

/* START_IOSURFACE_PIXELS_LOOKUP */
/* A data provider holding borrowed IOSurface pixels resolves back to its live surface without
 * requiring the producer to call an extra attach function. Returns +1, or NULL. */
IOSurface *ios_surface_copy_for_pixels(const void *bytes)
{
	ios_registration *entry;
	IOSurface *found = nil;

	if (bytes == NULL)
		return NULL;
	pthread_mutex_lock(&g_registryLock);
	for (entry = g_registry; entry != NULL && found == nil; entry = entry->next) {
		IOSurface *candidate = objc_loadWeakRetained(&entry->surface);

		if (candidate != nil) {
			ImplData *impl = (ImplData *) candidate->_impl;
			if (impl == NULL) {
				[candidate release];
				continue;
			}
			const ios_plane *plane = ios_plane_at(impl, 0);

			if (plane != NULL && ios_pixels(impl, plane) == bytes)
				found = candidate;
			else
				[candidate release];
		}
	}
	pthread_mutex_unlock(&g_registryLock);
	return found;
}
/* END_IOSURFACE_PIXELS_LOOKUP */

@implementation IOSurface

/* START_IOSURFACE_LIFETIME */
/* takes over the mapping and the send right; releases both when the object cannot be completed */
- (instancetype)adoptEntry:(mach_port_t)entry header:(ios_header *)shared geometry:(const ios_geometry *)geometry
{
	ImplData *impl = calloc(1, sizeof(*impl));

	if (impl == NULL) {
		ios_memory_destroy(entry, shared, geometry->total_size);
		[self release];
		return nil;
	}
	impl->entry = entry;
	impl->shared = shared;
	impl->geometry = *geometry;
	if (pthread_rwlock_init(&impl->pixelsLock, NULL) != 0) {
		free(impl);
		ios_memory_destroy(entry, shared, geometry->total_size);
		[self release];
		return nil;
	}
	_impl = impl;
	impl->registration = ios_registry_add(self, geometry->surface_id);
	return self;
}

- (nullable instancetype)initWithProperties:(NSDictionary <IOSurfacePropertyKey, id> *)properties
{
	ios_geometry geometry = {0};
	mach_port_t entry = MACH_PORT_NULL;
	ios_header *shared = NULL;

	if (ios_geometry_from_properties((CFDictionaryRef)properties, &geometry))
		shared = ios_memory_create(&geometry, &entry);
	if (frameTraced())
		ios_trace("create", &geometry, shared != NULL);
	if (shared == NULL) {
		[self release];
		return nil;
	}
	return [self adoptEntry: entry header: shared geometry: &geometry];
}

- (nullable instancetype)initWithMachPort:(mach_port_t)port
{
	ios_geometry geometry = {0};
	ios_header *shared = ios_memory_import(port, &geometry);

	if (frameTraced())
		ios_trace("lookup-from-mach-port", &geometry, shared != NULL);
	if (shared == NULL) {
		[self release];
		return nil;
	}
	return [self adoptEntry: port header: shared geometry: &geometry];
}

- (nullable instancetype)initWithSurfaceID:(IOSurfaceID)surfaceID
{
	id found = ios_registry_copy(surfaceID);

	if (frameTraced()) {
		ios_geometry missing = { .surface_id = surfaceID };

		ios_trace("lookup-by-id", found != nil ? &((ImplData *)((IOSurface *)found)->_impl)->geometry : &missing,
			  found != nil);
	}
	[self release];
	return found;
}

- (void) dealloc
{
	ImplData* impl = (ImplData*) _impl;
	if (impl != NULL)
	{
		ios_registry_remove(impl->registration);
		if (atomic_load(&impl->localUseCount) > 0)
			atomic_fetch_sub(&impl->shared->use_count, 1);
		pthread_rwlock_destroy(&impl->pixelsLock);
		ios_memory_destroy(impl->entry, impl->shared, impl->geometry.total_size);
		free(impl);
	}
	[super dealloc];
}
/* END_IOSURFACE_LIFETIME */

- (NSUInteger) hash
{
	return ((ImplData*) _impl)->geometry.surface_id;
}

- (BOOL)isEqual:(id)object
{
	if (![object isKindOfClass: [IOSurface class]])
		return NO;

	return [self surfaceID] == [(IOSurface*) object surfaceID];
}

- (CFTypeID) _cfTypeID
{
    return IOSurfaceGetTypeID();
}

- (IOSurfaceID) surfaceID
{
	return ((ImplData*) _impl)->geometry.surface_id;
}

/* a new send right on the memory entry, owned by the caller */
- (mach_port_t) copyMachPort
{
	ImplData* impl = (ImplData*) _impl;

	BOOL held = mach_port_mod_refs(mach_task_self(), impl->entry, MACH_PORT_RIGHT_SEND, 1) == KERN_SUCCESS;

	if (frameTraced())
		ios_trace("create-mach-port", &impl->geometry, held);
	return held ? impl->entry : MACH_PORT_NULL;
}

/* START_IOSURFACE_GEOMETRY_ACCESSORS */
- (NSInteger) allocationSize
{
	return ((ImplData*) _impl)->geometry.alloc_size;
}

- (NSInteger) width
{
	return ((ImplData*) _impl)->geometry.surface.width;
}

- (NSInteger) height
{
	return ((ImplData*) _impl)->geometry.surface.height;
}

- (void *) baseAddress
{
	ImplData* impl = (ImplData*) _impl;
	return ios_pixels(impl, &impl->geometry.surface);
}

- (NSInteger) bytesPerRow
{
	return ((ImplData*) _impl)->geometry.surface.bytes_per_row;
}

- (NSInteger) bytesPerElement
{
	return ((ImplData*) _impl)->geometry.surface.bytes_per_element;
}

- (NSInteger) elementWidth
{
	return ((ImplData*) _impl)->geometry.surface.element_width;
}

- (NSInteger) elementHeight
{
	return ((ImplData*) _impl)->geometry.surface.element_height;
}

- (OSType) pixelFormat
{
	return ((ImplData*) _impl)->geometry.pixel_format;
}

- (NSUInteger) planeCount
{
	return ((ImplData*) _impl)->geometry.plane_count;
}

- (BOOL) allowsPixelSizeCasting
{
	return ((ImplData*) _impl)->geometry.allows_pixel_size_casting != 0;
}

- (NSInteger)widthOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->width : 0;
}

- (NSInteger)heightOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->height : 0;
}

- (NSInteger)bytesPerRowOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->bytes_per_row : 0;
}

- (NSInteger)bytesPerElementOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->bytes_per_element : 0;
}

- (NSInteger)elementWidthOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->element_width : 0;
}

- (NSInteger)elementHeightOfPlaneAtIndex:(NSUInteger)planeIndex
{
	const ios_plane *plane = ios_plane_at((ImplData*) _impl, planeIndex);
	return plane != NULL ? plane->element_height : 0;
}

- (void *)baseAddressOfPlaneAtIndex:(NSUInteger)planeIndex
{
	ImplData* impl = (ImplData*) _impl;
	const ios_plane *plane = ios_plane_at(impl, planeIndex);
	return plane != NULL ? ios_pixels(impl, plane) : NULL;
}
/* END_IOSURFACE_GEOMETRY_ACCESSORS */

/* START_IOSURFACE_VALUE_ACCESSORS */
- (void)setAttachment:(id)anObject forKey:(NSString *)key
{
	CFDictionaryRef one;

	if (key == nil)
		return;
	if (anObject == nil) {
		[self removeAttachmentForKey: key];
		return;
	}
	one = CFDictionaryCreate(kCFAllocatorDefault, (const void **)&key, (const void **)&anObject, 1,
				 &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (one != NULL) {
		ios_values_edit(((ImplData*) _impl)->shared, 0, NULL, one);
		CFRelease(one);
	}
}

- (nullable id)attachmentForKey:(NSString *)key
{
	CFDictionaryRef values;
	id value = nil;

	if (key == nil)
		return nil;
	values = ios_values_copy(((ImplData*) _impl)->shared);
	if (values != NULL) {
		value = [[(id)CFDictionaryGetValue(values, (CFStringRef)key) retain] autorelease];
		CFRelease(values);
	}
	return value;
}

- (void)removeAttachmentForKey:(NSString *)key
{
	if (key != nil)
		ios_values_edit(((ImplData*) _impl)->shared, 0, (CFStringRef)key, NULL);
}

/* adds to what is attached, as IOSurfaceSetValues does */
- (void)setAllAttachments:(NSDictionary<NSString *, id> *)dict
{
	if (dict != nil)
		ios_values_edit(((ImplData*) _impl)->shared, 0, NULL, (CFDictionaryRef)dict);
}

- (nullable NSDictionary<NSString *, id> *)allAttachments
{
	return [(id)ios_values_copy(((ImplData*) _impl)->shared) autorelease];
}

- (void)removeAllAttachments
{
	ios_values_edit(((ImplData*) _impl)->shared, 1, NULL, NULL);
}
/* END_IOSURFACE_VALUE_ACCESSORS */

/* START_IOSURFACE_USE_AND_LOCK */
/* the shared counter counts holders: it moves only when the local count leaves or reaches zero */
- (void)incrementUseCount
{
	ImplData* impl = (ImplData*) _impl;
	if (atomic_fetch_add(&impl->localUseCount, 1) == 0)
		atomic_fetch_add(&impl->shared->use_count, 1);
}

- (void)decrementUseCount
{
	ImplData* impl = (ImplData*) _impl;
	int32_t count = atomic_load(&impl->localUseCount);

	do {
		if (count <= 0)
			return;
	} while (!atomic_compare_exchange_weak(&impl->localUseCount, &count, count - 1));

	if (count == 1)
		atomic_fetch_sub(&impl->shared->use_count, 1);
}

- (int32_t) localUseCount
{
	return atomic_load(&((ImplData*) _impl)->localUseCount);
}

- (BOOL) isInUse
{
	return atomic_load(&((ImplData*) _impl)->shared->use_count) > 0;
}

- (uint32_t) seed
{
	return atomic_load(&((ImplData*) _impl)->shared->seed);
}

/* The pixels are ordinary shared memory: there is nothing to page in or flush, only the pairing and the seed. */
- (kern_return_t)lockWithOptions:(IOSurfaceLockOptions)options seed:(nullable uint32_t *)seed
{
	ImplData* impl = (ImplData*) _impl;

	if (options & ~(kIOSurfaceLockReadOnly | kIOSurfaceLockAvoidSync))
		return KERN_INVALID_ARGUMENT;
	if (ios_trace_enabled())
		ios_trace_event(1, (options & kIOSurfaceLockReadOnly) ? 0 : 1,
		                impl->geometry.surface_id, atomic_load(&impl->shared->seed), NULL, NULL);
	/* A write lock excludes readers until the writer unlocks and advances the seed. */
	if ((options & kIOSurfaceLockReadOnly)
			? pthread_rwlock_rdlock(&impl->pixelsLock) != 0
			: pthread_rwlock_wrlock(&impl->pixelsLock) != 0)
		return KERN_FAILURE;
	atomic_fetch_add(&impl->lockCount, 1);
	if (seed != NULL)
		*seed = atomic_load(&impl->shared->seed);
	return KERN_SUCCESS;
}

- (kern_return_t)unlockWithOptions:(IOSurfaceLockOptions)options seed:(nullable uint32_t *)seed
{
	ImplData* impl = (ImplData*) _impl;
	int32_t count = atomic_load(&impl->lockCount);
	uint32_t value;

	if (options & ~(kIOSurfaceLockReadOnly | kIOSurfaceLockAvoidSync))
		return KERN_INVALID_ARGUMENT;
	do {
		if (count <= 0)
			return KERN_FAILURE;
	} while (!atomic_compare_exchange_weak(&impl->lockCount, &count, count - 1));

	/* START_IOSURFACE_READONLY_UNLOCK_SEED */
	/* A read-only unlock reports the seed without advancing it; consumers check the seed
	 * on the layer and composite paths to notice an in-place write. */
	if (options & kIOSurfaceLockReadOnly) {
		uint32_t before = atomic_load(&impl->shared->seed);

		value = atomic_load(&impl->shared->seed);
		if (value == before)
			atomic_fetch_add(&_iosurface_readonly_unlock_seed_checks, 1);
	} else
		value = atomic_fetch_add(&impl->shared->seed, 1) + 1;
	/* END_IOSURFACE_READONLY_UNLOCK_SEED */
	if (seed != NULL)
		*seed = value;
	if (ios_trace_enabled()) {
		uint8_t ysample[8], uvsample[8];
		int rw = (options & kIOSurfaceLockReadOnly) ? 0 : 1;

		if (rw) {
			ios_trace_sample(impl, ios_plane_at(impl, 0), ysample);
			ios_trace_sample(impl, ios_plane_at(impl, 1), uvsample);
			ios_trace_event(2, 1, impl->geometry.surface_id, value, ysample, uvsample);
		} else
			ios_trace_event(2, 0, impl->geometry.surface_id, value, NULL, NULL);
	}
	pthread_rwlock_unlock(&impl->pixelsLock);
	return KERN_SUCCESS;
}

/* memory is never purged; the state is recorded so that callers read back what they set */
- (kern_return_t)setPurgeable:(IOSurfacePurgeabilityState)newState oldState:(IOSurfacePurgeabilityState * _Nullable)oldState
{
	ImplData* impl = (ImplData*) _impl;
	uint32_t previous;

	if (newState > kIOSurfacePurgeableKeepCurrent)
		return KERN_INVALID_ARGUMENT;
	if (newState == kIOSurfacePurgeableKeepCurrent)
		previous = atomic_load(&impl->shared->purge_state);
	else
		previous = atomic_exchange(&impl->shared->purge_state, newState);
	if (oldState != NULL)
		*oldState = previous;
	return KERN_SUCCESS;
}
/* END_IOSURFACE_USE_AND_LOCK */

/* START_IOSURFACE_CODING */
+ (BOOL)supportsSecureCoding
{
	return YES;
}

/* a send right cannot be put into an archive: a surface travels as a mach port or an XPC object */
- (void)encodeWithCoder:(NSCoder *)coder
{
}

- (nullable instancetype)initWithCoder:(NSCoder *)coder
{
	[self release];
	return nil;
}
/* END_IOSURFACE_CODING */

@end
