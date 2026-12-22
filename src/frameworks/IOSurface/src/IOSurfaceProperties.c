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

/* Creation properties, their limits and alignments. */

#include "IOSurfaceInternal.h"

#include <stdlib.h>
#include <string.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/vm_page_size.h>

#define IOS_ALIGNMENT 16u

/* START_IOSURFACE_PROPERTY_LIMITS */
static int ios_is(CFStringRef property, CFStringRef a, CFStringRef b)
{
	return property != NULL && (CFEqual(property, a) || (b != NULL && CFEqual(property, b)));
}

size_t IOSurfaceGetPropertyMaximum(CFStringRef property)
{
	if (ios_is(property, kIOSurfaceWidth, kIOSurfaceHeight) || ios_is(property, kIOSurfacePlaneWidth, kIOSurfacePlaneHeight))
		return IOS_MAX_DIMENSION;
	if (ios_is(property, kIOSurfaceBytesPerRow, kIOSurfacePlaneBytesPerRow))
		return IOS_MAX_BYTES_PER_ROW;
	if (ios_is(property, kIOSurfaceAllocSize, kIOSurfacePlaneSize) || ios_is(property, kIOSurfaceOffset, kIOSurfacePlaneOffset))
		return IOS_MAX_ALLOC_SIZE;
	if (ios_is(property, kIOSurfaceBytesPerElement, kIOSurfacePlaneBytesPerElement))
		return IOS_MAX_BYTES_PER_ELEMENT;
	if (ios_is(property, kIOSurfaceElementWidth, kIOSurfaceElementHeight) ||
	    ios_is(property, kIOSurfacePlaneElementWidth, kIOSurfacePlaneElementHeight))
		return IOS_MAX_ELEMENT_SIZE;
	return 0;
}

size_t IOSurfaceGetPropertyAlignment(CFStringRef property)
{
	if (ios_is(property, kIOSurfaceAllocSize, NULL))
		return vm_page_size;
	if (ios_is(property, kIOSurfaceBytesPerRow, kIOSurfacePlaneBytesPerRow) ||
	    ios_is(property, kIOSurfaceOffset, kIOSurfacePlaneOffset) || ios_is(property, kIOSurfacePlaneBase, kIOSurfacePlaneSize))
		return IOS_ALIGNMENT;
	return 1;
}

size_t IOSurfaceAlignProperty(CFStringRef property, size_t value)
{
	size_t alignment = IOSurfaceGetPropertyAlignment(property);

	/* a value that cannot be rounded is returned as it is; creation refuses it by its size */
	if (value > SIZE_MAX - (alignment - 1))
		return value;
	return (value + alignment - 1) / alignment * alignment;
}
/* END_IOSURFACE_PROPERTY_LIMITS */

/* START_IOSURFACE_CREATION_PROPERTIES */
/* a numeric property in 0..limit; an absent key leaves *out alone. 0: wrong type or out of range */
static int ios_number(CFDictionaryRef properties, CFStringRef key, uint32_t limit, uint32_t *out)
{
	CFTypeRef value = CFDictionaryGetValue(properties, key);
	int64_t number;

	if (value == NULL)
		return 1;
	if (CFGetTypeID(value) != CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, &number))
		return 0;
	if (number < 0 || (uint64_t)number > limit)
		return 0;
	*out = (uint32_t)number;
	return 1;
}

static uint32_t ios_default_bytes_per_element(uint32_t format)
{
	switch (format) {
	case 'BGRA': case 'RGBA': case 'ARGB': case 'ABGR': case 'l10r': case 'w30r': case 'R10k':
		return 4;
	case 'RGhA':
		return 8;
	case 'RGfA':
		return 16;
	case '2C08': case 'L016':
		return 2;
	default:
		return 1;
	}
}

/* fills the row length a caller left out; the result is checked by ios_geometry_valid */
static void ios_complete_plane(ios_plane *plane)
{
	uint64_t columns;

	if (plane->element_width == 0)
		plane->element_width = 1;
	if (plane->element_height == 0)
		plane->element_height = 1;
	if (plane->bytes_per_row == 0 && plane->width != 0) {
		columns = ((uint64_t)plane->width + plane->element_width - 1) / plane->element_width;
		columns = (columns * plane->bytes_per_element + IOS_ALIGNMENT - 1) / IOS_ALIGNMENT * IOS_ALIGNMENT;
		if (columns <= IOS_MAX_BYTES_PER_ROW)
			plane->bytes_per_row = (uint32_t)columns;
	}
}

static uint64_t ios_plane_bytes(const ios_plane *plane)
{
	return ((uint64_t)plane->height + plane->element_height - 1) / plane->element_height * plane->bytes_per_row;
}

/* one entry of kIOSurfacePlaneInfo; "next" is where a plane without an offset goes */
static int ios_parse_plane(CFTypeRef info, uint64_t next, ios_plane *plane)
{
	CFDictionaryRef d = (CFDictionaryRef)info;
	uint32_t offset = UINT32_MAX;
	uint64_t bytes;

	if (info == NULL || CFGetTypeID(info) != CFDictionaryGetTypeID())
		return 0;
	memset(plane, 0, sizeof(*plane));
	plane->bytes_per_element = 1;
	if (!ios_number(d, kIOSurfacePlaneWidth, IOS_MAX_DIMENSION, &plane->width) ||
	    !ios_number(d, kIOSurfacePlaneHeight, IOS_MAX_DIMENSION, &plane->height) ||
	    !ios_number(d, kIOSurfacePlaneBytesPerElement, IOS_MAX_BYTES_PER_ELEMENT, &plane->bytes_per_element) ||
	    !ios_number(d, kIOSurfacePlaneBytesPerRow, IOS_MAX_BYTES_PER_ROW, &plane->bytes_per_row) ||
	    !ios_number(d, kIOSurfacePlaneElementWidth, IOS_MAX_ELEMENT_SIZE, &plane->element_width) ||
	    !ios_number(d, kIOSurfacePlaneElementHeight, IOS_MAX_ELEMENT_SIZE, &plane->element_height) ||
	    !ios_number(d, kIOSurfacePlaneBase, IOS_MAX_ALLOC_SIZE, &offset) ||
	    !ios_number(d, kIOSurfacePlaneOffset, IOS_MAX_ALLOC_SIZE, &offset) ||
	    !ios_number(d, kIOSurfacePlaneSize, IOS_MAX_ALLOC_SIZE, &plane->size))
		return 0;

	ios_complete_plane(plane);
	if (offset == UINT32_MAX) {
		if (next > IOS_MAX_ALLOC_SIZE)
			return 0;
		offset = (uint32_t)next;
	}
	plane->offset = offset;

	bytes = ios_plane_bytes(plane);
	if (bytes > IOS_MAX_ALLOC_SIZE)
		return 0;
	if (plane->size == 0)
		plane->size = (uint32_t)bytes;
	return plane->size >= bytes;
}

int ios_geometry_from_properties(CFDictionaryRef properties, ios_geometry *geometry)
{
	CFTypeRef value;
	ios_plane *surface = &geometry->surface;
	uint32_t width = 0, height = 0, format = 0, alloc = 0;
	uint64_t needed = 0, bytes;
	int64_t number;
	uint32_t i;

	if (properties == NULL || CFGetTypeID(properties) != CFDictionaryGetTypeID())
		return 0;

	memset(geometry, 0, sizeof(*geometry));
	geometry->magic = IOS_MAGIC;
	geometry->version = IOS_VERSION;
	geometry->data_offset = IOS_HEADER_BYTES;
	geometry->allows_pixel_size_casting = 1;

	value = CFDictionaryGetValue(properties, kIOSurfacePixelFormat);
	if (value != NULL) {
		/* a four character code; codes with the top bit set arrive as negative numbers */
		if (CFGetTypeID(value) != CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, &number))
			return 0;
		format = (uint32_t)number;
	}
	geometry->pixel_format = format;

	value = CFDictionaryGetValue(properties, kIOSurfacePixelSizeCastingAllowed);
	if (value != NULL && CFGetTypeID(value) == CFBooleanGetTypeID())
		geometry->allows_pixel_size_casting = CFBooleanGetValue((CFBooleanRef)value) ? 1 : 0;

	if (!ios_number(properties, kIOSurfaceWidth, IOS_MAX_DIMENSION, &width) ||
	    !ios_number(properties, kIOSurfaceHeight, IOS_MAX_DIMENSION, &height) ||
	    !ios_number(properties, kIOSurfaceAllocSize, IOS_MAX_ALLOC_SIZE, &alloc))
		return 0;

	value = CFDictionaryGetValue(properties, kIOSurfacePlaneInfo);
	if (value != NULL) {
		if (CFGetTypeID(value) != CFArrayGetTypeID() || CFArrayGetCount((CFArrayRef)value) > IOS_MAX_PLANES)
			return 0;
		geometry->plane_count = (uint32_t)CFArrayGetCount((CFArrayRef)value);
	}

	for (i = 0; i < geometry->plane_count; i++) {
		ios_plane *plane = &geometry->planes[i];
		uint64_t next = (needed + IOS_ALIGNMENT - 1) / IOS_ALIGNMENT * IOS_ALIGNMENT;

		if (!ios_parse_plane(CFArrayGetValueAtIndex((CFArrayRef)value, i), next, plane))
			return 0;
		if ((uint64_t)plane->offset + plane->size > needed)
			needed = (uint64_t)plane->offset + plane->size;
	}

	if (geometry->plane_count != 0) {
		/* the surface level accessors of a planar surface describe its first plane */
		*surface = geometry->planes[0];
		if (width != 0)
			surface->width = width;
		if (height != 0)
			surface->height = height;
	} else {
		surface->width = width;
		surface->height = height;
		surface->bytes_per_element = ios_default_bytes_per_element(format);
		if (!ios_number(properties, kIOSurfaceBytesPerElement, IOS_MAX_BYTES_PER_ELEMENT, &surface->bytes_per_element) ||
		    !ios_number(properties, kIOSurfaceBytesPerRow, IOS_MAX_BYTES_PER_ROW, &surface->bytes_per_row) ||
		    !ios_number(properties, kIOSurfaceElementWidth, IOS_MAX_ELEMENT_SIZE, &surface->element_width) ||
		    !ios_number(properties, kIOSurfaceElementHeight, IOS_MAX_ELEMENT_SIZE, &surface->element_height) ||
		    !ios_number(properties, kIOSurfaceOffset, IOS_MAX_ALLOC_SIZE, &surface->offset))
			return 0;
		ios_complete_plane(surface);
		bytes = ios_plane_bytes(surface);
		if (bytes > IOS_MAX_ALLOC_SIZE)
			return 0;
		surface->size = (uint32_t)bytes;
		needed = (uint64_t)surface->offset + bytes;
	}

	/* an allocation the caller named may be larger than needed, never smaller */
	if (needed == 0 || needed > IOS_MAX_ALLOC_SIZE || (alloc != 0 && alloc < needed))
		return 0;
	geometry->alloc_size = alloc != 0 ? alloc : (uint32_t)needed;
	geometry->total_size = ios_total_size(geometry->alloc_size);

	do {
		geometry->surface_id = arc4random();
	} while (geometry->surface_id == 0);

	return ios_geometry_valid(geometry);
}
/* END_IOSURFACE_CREATION_PROPERTIES */
