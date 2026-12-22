/*
 This file is part of Darling.

 Copyright (C) 2026 Darling developers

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

#ifndef IOSURFACE_INTERNAL_H
#define IOSURFACE_INTERNAL_H

#include <stdint.h>
#include <stddef.h>
#include <stdatomic.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>

/* START_IOSURFACE_SHARED_LAYOUT */
/*
 * A surface is one named memory entry: IOS_HEADER_BYTES of header, then the pixels. The mach port of that entry is all a
 * second process gets, so everything it has to know travels inside the memory. A port can come from anywhere, therefore the
 * layout is versioned and checked on receipt.
 */
#define IOS_MAGIC 0x494f5346u		/* "IOSF" */
#define IOS_VERSION 1u
#define IOS_HEADER_BYTES 16384u		/* a multiple of every guest page size */
#define IOS_MAX_PLANES 4u
#define IOS_MAX_DIMENSION 16384u
#define IOS_MAX_BYTES_PER_ROW 262144u
#define IOS_MAX_BYTES_PER_ELEMENT 64u
#define IOS_MAX_ELEMENT_SIZE 32u
#define IOS_MAX_ALLOC_SIZE (1u << 30)

typedef struct {
	uint32_t offset;		/* from the start of the pixel area */
	uint32_t size;
	uint32_t width, height;
	uint32_t bytes_per_element, bytes_per_row;
	uint32_t element_width, element_height;
} ios_plane;

/* Fixed at creation. A receiver validates a private copy and never reads these fields from the shared page again. */
typedef struct {
	uint32_t magic, version;
	uint64_t total_size;		/* header plus pixels, in units of IOS_HEADER_BYTES */
	uint32_t data_offset;
	uint32_t surface_id;
	uint32_t alloc_size;
	uint32_t pixel_format;
	uint32_t plane_count;		/* 0: not planar */
	uint32_t allows_pixel_size_casting;
	ios_plane surface;
	ios_plane planes[IOS_MAX_PLANES];
} ios_geometry;

/* The header page: the geometry, then the state any holder may change. */
typedef struct {
	ios_geometry geometry;
	_Atomic uint32_t seed;
	_Atomic int32_t use_count;	/* number of surface objects holding a use count, over all processes */
	_Atomic uint32_t purge_state;
	_Atomic uint32_t values_sequence;	/* odd while a writer is inside */
	_Atomic uint32_t values_length;
	uint8_t values[];		/* binary property list with the attached values */
} ios_header;

#define IOS_VALUES_CAPACITY (IOS_HEADER_BYTES - sizeof(ios_header))
/* END_IOSURFACE_SHARED_LAYOUT */

/* IOSurfaceProperties.c: 0 when the creation properties do not describe a surface we can hold */
int ios_geometry_from_properties(CFDictionaryRef properties, ios_geometry *geometry);

/* IOSurfaceMemory.c */
uint64_t ios_total_size(uint32_t alloc_size);
int ios_geometry_valid(const ios_geometry *geometry);
/* a fresh zero filled surface; *entry holds one send right */
ios_header *ios_memory_create(const ios_geometry *geometry, mach_port_t *entry);
/* maps the surface behind a foreign port; on success one more send right on it is held, *geometry is the checked copy */
ios_header *ios_memory_import(mach_port_t port, ios_geometry *geometry);
void ios_memory_destroy(mach_port_t entry, ios_header *header, uint64_t total_size);
/* the attached values (+1), NULL when there are none */
CFDictionaryRef ios_values_copy(ios_header *header);
/* drop all (remove_all), then drop one key, then merge in "set"; any of the three may be absent */
void ios_values_edit(ios_header *header, int remove_all, CFStringRef remove_key, CFDictionaryRef set);

#ifdef __OBJC__
#import <IOSurface/IOSurfaceObjC.h>

@interface IOSurface (IOSurfaceInternal)
- (IOSurfaceID)surfaceID;
- (mach_port_t)copyMachPort;
@end
#endif

#endif
