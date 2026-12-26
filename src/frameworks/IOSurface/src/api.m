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
