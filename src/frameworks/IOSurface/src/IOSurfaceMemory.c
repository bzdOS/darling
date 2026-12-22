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

/* The memory behind a surface. There is no kernel IOSurface service, so a named memory entry is the surface. */

#include "IOSurfaceInternal.h"

#include <sched.h>
#include <string.h>
#include <mach/mach_vm.h>

/* START_IOSURFACE_GEOMETRY_CHECK */
uint64_t ios_total_size(uint32_t alloc_size)
{
	return ((uint64_t)IOS_HEADER_BYTES + alloc_size + IOS_HEADER_BYTES - 1) / IOS_HEADER_BYTES * IOS_HEADER_BYTES;
}

/* everything an accessor hands out for this plane must lie inside the pixel area */
static int ios_plane_valid(const ios_plane *plane, uint32_t alloc_size)
{
	uint64_t columns, rows;

	if (plane->width == 0 || plane->width > IOS_MAX_DIMENSION || plane->height == 0 || plane->height > IOS_MAX_DIMENSION)
		return 0;
	if (plane->bytes_per_element == 0 || plane->bytes_per_element > IOS_MAX_BYTES_PER_ELEMENT)
		return 0;
	if (plane->element_width == 0 || plane->element_width > IOS_MAX_ELEMENT_SIZE ||
	    plane->element_height == 0 || plane->element_height > IOS_MAX_ELEMENT_SIZE)
		return 0;
	if (plane->bytes_per_row == 0 || plane->bytes_per_row > IOS_MAX_BYTES_PER_ROW)
		return 0;

	columns = (plane->width + plane->element_width - 1) / plane->element_width;
	rows = (plane->height + plane->element_height - 1) / plane->element_height;

	return columns * plane->bytes_per_element <= plane->bytes_per_row &&
	       plane->offset <= alloc_size &&
	       plane->size <= alloc_size - plane->offset &&
	       rows * plane->bytes_per_row <= alloc_size - plane->offset;
}

int ios_geometry_valid(const ios_geometry *geometry)
{
	uint32_t i;

	if (geometry->magic != IOS_MAGIC || geometry->version != IOS_VERSION)
		return 0;
	if (geometry->data_offset != IOS_HEADER_BYTES || geometry->surface_id == 0)
		return 0;
	if (geometry->alloc_size == 0 || geometry->alloc_size > IOS_MAX_ALLOC_SIZE)
		return 0;
	if (geometry->total_size != ios_total_size(geometry->alloc_size))
		return 0;
	if (geometry->plane_count > IOS_MAX_PLANES || !ios_plane_valid(&geometry->surface, geometry->alloc_size))
		return 0;
	for (i = 0; i < geometry->plane_count; i++) {
		if (!ios_plane_valid(&geometry->planes[i], geometry->alloc_size))
			return 0;
	}
	return 1;
}
/* END_IOSURFACE_GEOMETRY_CHECK */

/* START_IOSURFACE_MEMORY */
static ios_header *ios_map(mach_port_t entry, mach_vm_size_t size)
{
	mach_vm_address_t address = 0;

	if (mach_vm_map(mach_task_self(), &address, size, 0, VM_FLAGS_ANYWHERE, entry, 0, FALSE,
			VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE) != KERN_SUCCESS)
		return NULL;
	return (ios_header *)(uintptr_t)address;
}

static void ios_unmap(ios_header *header, mach_vm_size_t size)
{
	mach_vm_deallocate(mach_task_self(), (mach_vm_address_t)(uintptr_t)header, size);
}

ios_header *ios_memory_create(const ios_geometry *geometry, mach_port_t *entry)
{
	memory_object_size_t size = geometry->total_size;
	mach_port_t port = MACH_PORT_NULL;
	ios_header *header;

	if (mach_make_memory_entry_64(mach_task_self(), &size, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
				      &port, MACH_PORT_NULL) != KERN_SUCCESS)
		return NULL;

	header = ios_map(port, geometry->total_size);
	if (header == NULL) {
		mach_port_deallocate(mach_task_self(), port);
		return NULL;
	}

	header->geometry = *geometry;
	*entry = port;
	return header;
}

ios_header *ios_memory_import(mach_port_t port, ios_geometry *geometry)
{
	ios_header *header;

	/* MACH_PORT_NULL would map anonymous memory, so it is refused before any mapping */
	if (!MACH_PORT_VALID(port))
		return NULL;
	/* fails unless the name holds a send right */
	if (mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, 1) != KERN_SUCCESS)
		return NULL;

	/* the header first: the size of the entry is not known yet */
	header = ios_map(port, IOS_HEADER_BYTES);
	if (header == NULL)
		goto fail;
	memcpy(geometry, &header->geometry, sizeof(*geometry));
	ios_unmap(header, IOS_HEADER_BYTES);
	if (!ios_geometry_valid(geometry))
		goto fail;

	/* a size beyond the entry is refused by the kernel, so a lying header cannot make us fault later */
	header = ios_map(port, geometry->total_size);
	if (header == NULL)
		goto fail;
	return header;

fail:
	mach_port_deallocate(mach_task_self(), port);
	return NULL;
}

void ios_memory_destroy(mach_port_t entry, ios_header *header, uint64_t total_size)
{
	ios_unmap(header, total_size);
	mach_port_deallocate(mach_task_self(), entry);
}
/* END_IOSURFACE_MEMORY */

/* START_IOSURFACE_VALUES */
/*
 * The attached values are shared by all holders, as they are with a kernel surface. A sequence counter guards them: a writer
 * makes it odd, a reader retries while it moves. Both give up after a bounded number of turns, so a process that died inside
 * a write cannot hang the others.
 */
#define IOS_VALUES_TURNS 10000

static int ios_values_lock(ios_header *header, uint32_t *sequence)
{
	int turn;

	for (turn = 0; turn < IOS_VALUES_TURNS; turn++) {
		uint32_t seen = atomic_load(&header->values_sequence);

		if (!(seen & 1) && atomic_compare_exchange_strong(&header->values_sequence, &seen, seen + 1)) {
			*sequence = seen + 1;
			return 1;
		}
		sched_yield();
	}
	return 0;
}

static CFDictionaryRef ios_values_decode(const uint8_t *bytes, uint32_t length)
{
	CFDataRef data;
	CFPropertyListRef list;

	if (length == 0)
		return NULL;
	data = CFDataCreate(kCFAllocatorDefault, bytes, length);
	if (data == NULL)
		return NULL;
	list = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(data);
	if (list != NULL && CFGetTypeID(list) != CFDictionaryGetTypeID()) {
		CFRelease(list);
		list = NULL;
	}
	return (CFDictionaryRef)list;
}

/* a consistent copy of the encoded values; 0 when there is none */
static uint32_t ios_values_read(ios_header *header, uint8_t *bytes)
{
	int turn;

	for (turn = 0; turn < IOS_VALUES_TURNS; turn++) {
		uint32_t before = atomic_load(&header->values_sequence);
		uint32_t length;

		if (before & 1) {
			sched_yield();
			continue;
		}
		length = atomic_load(&header->values_length);
		if (length > IOS_VALUES_CAPACITY)
			return 0;
		memcpy(bytes, header->values, length);
		atomic_thread_fence(memory_order_seq_cst);
		if (atomic_load(&header->values_sequence) == before)
			return length;
	}
	return 0;
}

CFDictionaryRef ios_values_copy(ios_header *header)
{
	uint8_t bytes[IOS_VALUES_CAPACITY];
	uint32_t length = ios_values_read(header, bytes);

	return ios_values_decode(bytes, length);
}

static void ios_values_merge(const void *key, const void *value, void *context)
{
	/* one value that cannot be serialised must not take the others with it */
	if (CFPropertyListIsValid((CFPropertyListRef)value, kCFPropertyListBinaryFormat_v1_0))
		CFDictionarySetValue((CFMutableDictionaryRef)context, key, value);
}

void ios_values_edit(ios_header *header, int remove_all, CFStringRef remove_key, CFDictionaryRef set)
{
	uint8_t bytes[IOS_VALUES_CAPACITY];
	uint32_t sequence, length;
	CFDictionaryRef old = NULL;
	CFMutableDictionaryRef values;
	CFDataRef data;

	if (!ios_values_lock(header, &sequence))
		return;

	if (!remove_all) {
		length = atomic_load(&header->values_length);
		if (length <= IOS_VALUES_CAPACITY) {
			memcpy(bytes, header->values, length);
			old = ios_values_decode(bytes, length);
		}
	}
	if (old != NULL) {
		values = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, old);
		CFRelease(old);
	} else {
		values = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
						   &kCFTypeDictionaryValueCallBacks);
	}

	if (values != NULL) {
		if (remove_key != NULL)
			CFDictionaryRemoveValue(values, remove_key);
		if (set != NULL)
			CFDictionaryApplyFunction(set, ios_values_merge, values);

		if (CFDictionaryGetCount(values) == 0) {
			atomic_store(&header->values_length, 0);
		} else {
			data = CFPropertyListCreateData(kCFAllocatorDefault, values, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
			/* an edit that does not fit is dropped and the old values stay */
			if (data != NULL && (size_t)CFDataGetLength(data) <= IOS_VALUES_CAPACITY) {
				memcpy(header->values, CFDataGetBytePtr(data), CFDataGetLength(data));
				atomic_store(&header->values_length, (uint32_t)CFDataGetLength(data));
			}
			if (data != NULL)
				CFRelease(data);
		}
		CFRelease(values);
	}

	atomic_store(&header->values_sequence, sequence + 1);
}
/* END_IOSURFACE_VALUES */
