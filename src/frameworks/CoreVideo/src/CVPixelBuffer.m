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

/* Pixel buffers over IOSurface or over memory of the caller, their attachments, and buffer pools. */

#import <Foundation/Foundation.h>
#include <CoreGraphics/CGGeometry.h>
#include <CoreVideo/CVPixelBuffer.h>
#include <IOSurface/IOSurfaceRef.h>

typedef struct __CVPixelBufferPool *CVPixelBufferPoolRef;
typedef uint32_t CVAttachmentMode;
typedef void (*CVPixelBufferReleasePlanarBytesCallback)(void *releaseRefCon, const void *dataPtr, size_t dataSize,
    size_t numberOfPlanes, const void *planeAddresses[]);

extern const CFStringRef kCVImageBufferCleanApertureKey;
extern const CFStringRef kCVImageBufferCleanApertureWidthKey;
extern const CFStringRef kCVImageBufferCleanApertureHeightKey;
extern const CFStringRef kCVImageBufferCleanApertureHorizontalOffsetKey;
extern const CFStringRef kCVImageBufferCleanApertureVerticalOffsetKey;
extern const CFStringRef kCVPixelBufferWidthKey;
extern const CFStringRef kCVPixelBufferHeightKey;
extern const CFStringRef kCVPixelBufferPixelFormatTypeKey;
extern const CFStringRef kCVPixelBufferPoolAllocationThresholdKey;
extern const CFStringRef kCVPixelFormatComponentRange;
extern const CFStringRef kCVPixelFormatComponentRange_FullRange;
extern const CFStringRef kCVPixelFormatComponentRange_VideoRange;

CFTypeID CVPixelBufferGetTypeID(void);
CFTypeID CVPixelBufferPoolGetTypeID(void);

#define CV_MAX_PLANES 3
#define CV_MAX_DIMENSION 32768

/* START_CVPIXELBUFFER_FORMATS */
typedef struct {
	OSType format;
	uint8_t planes;			/* 0 for a packed format */
	uint8_t bytes[CV_MAX_PLANES];	/* per element of a plane, or of the packed pixel */
	uint8_t shift_x, shift_y;	/* subsampling of the planes after the first */
	uint8_t full_range;
} cv_format;

static const cv_format cv_formats[] = {
	{ kCVPixelFormatType_32BGRA, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_32ARGB, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_32RGBA, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_32ABGR, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_ARGB2101010LEPacked, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_30RGBLEPackedWideGamut, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_64RGBAHalf, 0, { 8 }, 0, 0, 1 },
	{ kCVPixelFormatType_128RGBAFloat, 0, { 16 }, 0, 0, 1 },
	{ kCVPixelFormatType_OneComponent8, 0, { 1 }, 0, 0, 1 },
	{ kCVPixelFormatType_TwoComponent8, 0, { 2 }, 0, 0, 1 },
	{ kCVPixelFormatType_OneComponent16Half, 0, { 2 }, 0, 0, 1 },
	{ kCVPixelFormatType_OneComponent32Float, 0, { 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_422YpCbCr8, 0, { 2 }, 0, 0, 0 },
	{ kCVPixelFormatType_422YpCbCr8_yuvs, 0, { 2 }, 0, 0, 0 },
	{ kCVPixelFormatType_422YpCbCr8FullRange, 0, { 2 }, 0, 0, 1 },
	{ kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, 2, { 1, 2 }, 1, 1, 0 },
	{ kCVPixelFormatType_420YpCbCr8BiPlanarFullRange, 2, { 1, 2 }, 1, 1, 1 },
	{ kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange, 2, { 2, 4 }, 1, 1, 0 },
	{ kCVPixelFormatType_420YpCbCr10BiPlanarFullRange, 2, { 2, 4 }, 1, 1, 1 },
	{ kCVPixelFormatType_422YpCbCr10BiPlanarVideoRange, 2, { 2, 4 }, 1, 0, 0 },
	{ kCVPixelFormatType_422YpCbCr10BiPlanarFullRange, 2, { 2, 4 }, 1, 0, 1 },
	{ kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange, 2, { 2, 4 }, 0, 0, 0 },
	{ kCVPixelFormatType_444YpCbCr10BiPlanarFullRange, 2, { 2, 4 }, 0, 0, 1 },
	{ kCVPixelFormatType_420YpCbCr8Planar, 3, { 1, 1, 1 }, 1, 1, 0 },
	{ kCVPixelFormatType_420YpCbCr8PlanarFullRange, 3, { 1, 1, 1 }, 1, 1, 1 },
};

static const cv_format *cv_find_format(OSType format)
{
	size_t i;

	for (i = 0; i < sizeof(cv_formats) / sizeof(cv_formats[0]); i++) {
		if (cv_formats[i].format == format)
			return &cv_formats[i];
	}
	return NULL;
}
/* END_CVPIXELBUFFER_FORMATS */

/* START_CVPIXELBUFFER_OBJECTS */
typedef struct {
	void *base;
	size_t width, height, bytes_per_row;
} cv_plane;

@interface CVPixelBufferPoolImpl : NSObject {
@public
	size_t _width, _height;
	OSType _format;
	NSUInteger _live;	/* buffers of this pool that still exist, under @synchronized(self) */
}
@end

@interface CVPixelBufferImpl : NSObject {
@public
	IOSurfaceRef _surface;	/* geometry and memory come from the surface when there is one */
	size_t _width, _height, _bytesPerRow, _dataSize, _planeCount;
	OSType _format;
	void *_base;
	cv_plane _planes[CV_MAX_PLANES];
	CVPixelBufferReleaseBytesCallback _releaseBytes;
	CVPixelBufferReleasePlanarBytesCallback _releasePlanar;
	void *_releaseRefCon;
	NSMutableDictionary *_attachments;
	NSMutableDictionary *_attachmentModes;
	CVPixelBufferPoolImpl *_pool;
}
@end

@implementation CVPixelBufferPoolImpl

- (CFTypeID) _cfTypeID
{
	return CVPixelBufferPoolGetTypeID();
}

@end

@implementation CVPixelBufferImpl

- (instancetype) init
{
	self = [super init];
	if (self != nil) {
		_attachments = [[NSMutableDictionary alloc] init];
		_attachmentModes = [[NSMutableDictionary alloc] init];
	}
	return self;
}

- (CFTypeID) _cfTypeID
{
	return CVPixelBufferGetTypeID();
}

- (void) dealloc
{
	if (_releaseBytes != NULL)
		_releaseBytes(_releaseRefCon, _base);
	if (_releasePlanar != NULL) {
		const void *addresses[CV_MAX_PLANES];
		size_t i;

		for (i = 0; i < _planeCount; i++)
			addresses[i] = _planes[i].base;
		_releasePlanar(_releaseRefCon, _base, _dataSize, _planeCount, addresses);
	}
	if (_surface != NULL)
		CFRelease(_surface);
	if (_pool != nil) {
		@synchronized (_pool) {
			_pool->_live--;
		}
		[_pool release];
	}
	[_attachments release];
	[_attachmentModes release];
	[super dealloc];
}

@end

static CVPixelBufferImpl *cv_buffer(CVPixelBufferRef pixelBuffer)
{
	return (CVPixelBufferImpl *)pixelBuffer;
}

CFTypeID CVPixelBufferGetTypeID(void)
{
	return (CFTypeID)[CVPixelBufferImpl self];
}

CVBufferRef CVBufferRetain(CVBufferRef buffer)
{
	return (CVBufferRef)[(id)buffer retain];
}

void CVBufferRelease(CVBufferRef buffer)
{
	[(id)buffer release];
}

CVPixelBufferRef CVPixelBufferRetain(CVPixelBufferRef pixelBuffer)
{
	return (CVPixelBufferRef)[(id)pixelBuffer retain];
}

void CVPixelBufferRelease(CVPixelBufferRef pixelBuffer)
{
	[(id)pixelBuffer release];
}
/* END_CVPIXELBUFFER_OBJECTS */

/* START_CVBUFFER_ATTACHMENTS */
void CVBufferSetAttachment(CVBufferRef buffer, CFStringRef key, CFTypeRef value, CVAttachmentMode attachmentMode)
{
	CVPixelBufferImpl *self = cv_buffer(buffer);

	if (self == nil || key == NULL || value == NULL)
		return;

	@synchronized (self) {
		[self->_attachments setObject: (id)value forKey: (id)key];
		[self->_attachmentModes setObject: [NSNumber numberWithUnsignedInt: attachmentMode] forKey: (id)key];
	}
}

CFTypeRef CVBufferCopyAttachment(CVBufferRef buffer, CFStringRef key, CVAttachmentMode *attachmentMode)
{
	CVPixelBufferImpl *self = cv_buffer(buffer);
	id value;

	if (self == nil || key == NULL)
		return NULL;

	@synchronized (self) {
		value = [[self->_attachments objectForKey: (id)key] retain];
		if (value != nil && attachmentMode != NULL)
			*attachmentMode = [[self->_attachmentModes objectForKey: (id)key] unsignedIntValue];
	}
	return (CFTypeRef)value;
}

Boolean CVBufferHasAttachment(CVBufferRef buffer, CFStringRef key)
{
	CVPixelBufferImpl *self = cv_buffer(buffer);
	Boolean found;

	if (self == nil || key == NULL)
		return false;

	@synchronized (self) {
		found = [self->_attachments objectForKey: (id)key] != nil;
	}
	return found;
}
/* END_CVBUFFER_ATTACHMENTS */

/* START_CVPIXELBUFFER_CREATE */
CVReturn CVPixelBufferCreateWithIOSurface(CFAllocatorRef allocator, IOSurfaceRef surface,
    CFDictionaryRef pixelBufferAttributes, CVPixelBufferRef *pixelBufferOut)
{
	CVPixelBufferImpl *self;

	if (pixelBufferOut == NULL)
		return kCVReturnInvalidArgument;
	*pixelBufferOut = NULL;
	if (surface == NULL)
		return kCVReturnInvalidArgument;

	self = [[CVPixelBufferImpl alloc] init];
	if (self == nil)
		return kCVReturnAllocationFailed;
	self->_surface = (IOSurfaceRef)CFRetain(surface);
	self->_format = IOSurfaceGetPixelFormat(surface);
	*pixelBufferOut = (CVPixelBufferRef)self;
	return kCVReturnSuccess;
}

CVReturn CVPixelBufferCreateWithBytes(CFAllocatorRef allocator, size_t width, size_t height, OSType pixelFormatType,
    void *baseAddress, size_t bytesPerRow, CVPixelBufferReleaseBytesCallback releaseCallback, void *releaseRefCon,
    CFDictionaryRef pixelBufferAttributes, CVPixelBufferRef *pixelBufferOut)
{
	CVPixelBufferImpl *self;

	if (pixelBufferOut == NULL)
		return kCVReturnInvalidArgument;
	*pixelBufferOut = NULL;
	if (baseAddress == NULL || width == 0 || height == 0 || width > CV_MAX_DIMENSION || height > CV_MAX_DIMENSION ||
	    bytesPerRow == 0 || bytesPerRow > SIZE_MAX / height)
		return kCVReturnInvalidArgument;

	self = [[CVPixelBufferImpl alloc] init];
	if (self == nil)
		return kCVReturnAllocationFailed;
	self->_width = width;
	self->_height = height;
	self->_format = pixelFormatType;
	self->_base = baseAddress;
	self->_bytesPerRow = bytesPerRow;
	self->_dataSize = bytesPerRow * height;
	self->_releaseBytes = releaseCallback;
	self->_releaseRefCon = releaseRefCon;
	*pixelBufferOut = (CVPixelBufferRef)self;
	return kCVReturnSuccess;
}

CVReturn CVPixelBufferCreateWithPlanarBytes(CFAllocatorRef allocator, size_t width, size_t height, OSType pixelFormatType,
    void *dataPtr, size_t dataSize, size_t numberOfPlanes, void *planeBaseAddress[], size_t planeWidth[],
    size_t planeHeight[], size_t planeBytesPerRow[], CVPixelBufferReleasePlanarBytesCallback releaseCallback,
    void *releaseRefCon, CFDictionaryRef pixelBufferAttributes, CVPixelBufferRef *pixelBufferOut)
{
	CVPixelBufferImpl *self;
	size_t i;

	if (pixelBufferOut == NULL)
		return kCVReturnInvalidArgument;
	*pixelBufferOut = NULL;
	if (width == 0 || height == 0 || width > CV_MAX_DIMENSION || height > CV_MAX_DIMENSION || numberOfPlanes == 0 ||
	    numberOfPlanes > CV_MAX_PLANES || planeBaseAddress == NULL || planeWidth == NULL || planeHeight == NULL ||
	    planeBytesPerRow == NULL)
		return kCVReturnInvalidArgument;

	self = [[CVPixelBufferImpl alloc] init];
	if (self == nil)
		return kCVReturnAllocationFailed;
	self->_width = width;
	self->_height = height;
	self->_format = pixelFormatType;
	self->_planeCount = numberOfPlanes;
	for (i = 0; i < numberOfPlanes; i++) {
		self->_planes[i].base = planeBaseAddress[i];
		self->_planes[i].width = planeWidth[i];
		self->_planes[i].height = planeHeight[i];
		self->_planes[i].bytes_per_row = planeBytesPerRow[i];
	}
	self->_base = dataPtr != NULL ? dataPtr : planeBaseAddress[0];
	self->_bytesPerRow = planeBytesPerRow[0];
	self->_dataSize = dataSize;
	self->_releasePlanar = releaseCallback;
	self->_releaseRefCon = releaseRefCon;
	*pixelBufferOut = (CVPixelBufferRef)self;
	return kCVReturnSuccess;
}
/* END_CVPIXELBUFFER_CREATE */

/* START_CVPIXELBUFFER_ACCESSORS */
size_t CVPixelBufferGetWidth(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return 0;
	return self->_surface != NULL ? IOSurfaceGetWidth(self->_surface) : self->_width;
}

size_t CVPixelBufferGetHeight(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return 0;
	return self->_surface != NULL ? IOSurfaceGetHeight(self->_surface) : self->_height;
}

OSType CVPixelBufferGetPixelFormatType(CVPixelBufferRef pixelBuffer)
{
	return pixelBuffer != NULL ? cv_buffer(pixelBuffer)->_format : 0;
}

void *CVPixelBufferGetBaseAddress(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return NULL;
	return self->_surface != NULL ? IOSurfaceGetBaseAddress(self->_surface) : self->_base;
}

size_t CVPixelBufferGetBytesPerRow(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return 0;
	return self->_surface != NULL ? IOSurfaceGetBytesPerRow(self->_surface) : self->_bytesPerRow;
}

size_t CVPixelBufferGetDataSize(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return 0;
	return self->_surface != NULL ? IOSurfaceGetAllocSize(self->_surface) : self->_dataSize;
}

size_t CVPixelBufferGetPlaneCount(CVPixelBufferRef pixelBuffer)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return 0;
	return self->_surface != NULL ? IOSurfaceGetPlaneCount(self->_surface) : self->_planeCount;
}

Boolean CVPixelBufferIsPlanar(CVPixelBufferRef pixelBuffer)
{
	return CVPixelBufferGetPlaneCount(pixelBuffer) != 0;
}

size_t CVPixelBufferGetWidthOfPlane(CVPixelBufferRef pixelBuffer, size_t planeIndex)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (planeIndex >= CVPixelBufferGetPlaneCount(pixelBuffer))
		return 0;
	return self->_surface != NULL ? IOSurfaceGetWidthOfPlane(self->_surface, planeIndex) : self->_planes[planeIndex].width;
}

size_t CVPixelBufferGetHeightOfPlane(CVPixelBufferRef pixelBuffer, size_t planeIndex)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (planeIndex >= CVPixelBufferGetPlaneCount(pixelBuffer))
		return 0;
	return self->_surface != NULL ? IOSurfaceGetHeightOfPlane(self->_surface, planeIndex) : self->_planes[planeIndex].height;
}

size_t CVPixelBufferGetBytesPerRowOfPlane(CVPixelBufferRef pixelBuffer, size_t planeIndex)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (planeIndex >= CVPixelBufferGetPlaneCount(pixelBuffer))
		return 0;
	return self->_surface != NULL ? IOSurfaceGetBytesPerRowOfPlane(self->_surface, planeIndex) :
	    self->_planes[planeIndex].bytes_per_row;
}

void *CVPixelBufferGetBaseAddressOfPlane(CVPixelBufferRef pixelBuffer, size_t planeIndex)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (planeIndex >= CVPixelBufferGetPlaneCount(pixelBuffer))
		return NULL;
	return self->_surface != NULL ? IOSurfaceGetBaseAddressOfPlane(self->_surface, planeIndex) :
	    self->_planes[planeIndex].base;
}

IOSurfaceRef CVPixelBufferGetIOSurface(CVPixelBufferRef pixelBuffer)
{
	return pixelBuffer != NULL ? cv_buffer(pixelBuffer)->_surface : NULL;
}

CVReturn CVPixelBufferLockBaseAddress(CVPixelBufferRef pixelBuffer, CVOptionFlags lockFlags)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return kCVReturnInvalidArgument;
	if (self->_surface != NULL && IOSurfaceLock(self->_surface, (uint32_t)lockFlags & kIOSurfaceLockReadOnly, NULL) != 0)
		return kCVReturnError;
	return kCVReturnSuccess;
}

CVReturn CVPixelBufferUnlockBaseAddress(CVPixelBufferRef pixelBuffer, CVOptionFlags unlockFlags)
{
	CVPixelBufferImpl *self = cv_buffer(pixelBuffer);

	if (self == nil)
		return kCVReturnInvalidArgument;
	if (self->_surface != NULL && IOSurfaceUnlock(self->_surface, (uint32_t)unlockFlags & kIOSurfaceLockReadOnly, NULL) != 0)
		return kCVReturnError;
	return kCVReturnSuccess;
}

CGRect CVImageBufferGetCleanRect(CVImageBufferRef imageBuffer)
{
	CGRect rect = { { 0, 0 }, { 0, 0 } };
	NSDictionary *aperture;
	CGFloat width = CVPixelBufferGetWidth(imageBuffer);
	CGFloat height = CVPixelBufferGetHeight(imageBuffer);

	rect.size.width = width;
	rect.size.height = height;
	aperture = (NSDictionary *)CVBufferCopyAttachment(imageBuffer, kCVImageBufferCleanApertureKey, NULL);
	if ([aperture isKindOfClass: [NSDictionary class]]) {
		NSNumber *w = [aperture objectForKey: (id)kCVImageBufferCleanApertureWidthKey];
		NSNumber *h = [aperture objectForKey: (id)kCVImageBufferCleanApertureHeightKey];

		/* the aperture is placed relative to the centre of the image */
		if (w != nil && h != nil) {
			rect.size.width = [w doubleValue];
			rect.size.height = [h doubleValue];
			rect.origin.x = (width - rect.size.width) / 2 +
			    [[aperture objectForKey: (id)kCVImageBufferCleanApertureHorizontalOffsetKey] doubleValue];
			rect.origin.y = (height - rect.size.height) / 2 +
			    [[aperture objectForKey: (id)kCVImageBufferCleanApertureVerticalOffsetKey] doubleValue];
		}
	}
	[aperture release];
	return rect;
}

Boolean CVIsCompressedPixelFormatAvailable(OSType pixelFormatType)
{
	/* no lossless or lossy compressed layout exists here */
	return false;
}

CFDictionaryRef CVPixelFormatDescriptionCreateWithPixelFormatType(CFAllocatorRef allocator, OSType pixelFormat)
{
	const cv_format *format = cv_find_format(pixelFormat);
	NSMutableDictionary *description;

	if (format == NULL)
		return NULL;

	description = [[NSMutableDictionary alloc] init];
	[description setObject: [NSNumber numberWithUnsignedInt: pixelFormat] forKey: @"PixelFormat"];
	[description setObject: (id)(format->full_range ? kCVPixelFormatComponentRange_FullRange :
	    kCVPixelFormatComponentRange_VideoRange) forKey: (id)kCVPixelFormatComponentRange];
	if (format->planes == 0) {
		[description setObject: [NSNumber numberWithInt: format->bytes[0] * 8] forKey: @"BitsPerBlock"];
	} else {
		NSMutableArray *planes = [NSMutableArray array];
		int i;

		for (i = 0; i < format->planes; i++)
			[planes addObject: [NSDictionary dictionaryWithObject: [NSNumber numberWithInt: format->bytes[i] * 8]
			    forKey: @"BitsPerBlock"]];
		[description setObject: planes forKey: @"Planes"];
	}
	return (CFDictionaryRef)description;
}
/* END_CVPIXELBUFFER_ACCESSORS */

/* START_CVPIXELBUFFER_POOL */
/* a number, or the first of a list of acceptable numbers */
static BOOL cv_number(CFDictionaryRef dictionary, CFStringRef key, long long *number)
{
	id value = [(NSDictionary *)dictionary objectForKey: (id)key];

	if ([value isKindOfClass: [NSArray class]])
		value = [value count] != 0 ? [value objectAtIndex: 0] : nil;
	if (![value isKindOfClass: [NSNumber class]])
		return NO;
	*number = [value longLongValue];
	return YES;
}

static IOSurfaceRef cv_create_surface(size_t width, size_t height, const cv_format *format)
{
	NSMutableDictionary *properties = [NSMutableDictionary dictionary];

	[properties setObject: [NSNumber numberWithUnsignedLong: width] forKey: (id)kIOSurfaceWidth];
	[properties setObject: [NSNumber numberWithUnsignedLong: height] forKey: (id)kIOSurfaceHeight];
	[properties setObject: [NSNumber numberWithUnsignedInt: format->format] forKey: (id)kIOSurfacePixelFormat];
	if (format->planes == 0) {
		[properties setObject: [NSNumber numberWithInt: format->bytes[0]] forKey: (id)kIOSurfaceBytesPerElement];
	} else {
		NSMutableArray *planes = [NSMutableArray array];
		int i;

		for (i = 0; i < format->planes; i++) {
			int shift_x = i != 0 ? format->shift_x : 0;
			int shift_y = i != 0 ? format->shift_y : 0;

			[planes addObject: [NSDictionary dictionaryWithObjectsAndKeys:
			    [NSNumber numberWithUnsignedLong: (width + (1u << shift_x) - 1) >> shift_x], (id)kIOSurfacePlaneWidth,
			    [NSNumber numberWithUnsignedLong: (height + (1u << shift_y) - 1) >> shift_y], (id)kIOSurfacePlaneHeight,
			    [NSNumber numberWithInt: format->bytes[i]], (id)kIOSurfacePlaneBytesPerElement,
			    nil]];
		}
		[properties setObject: planes forKey: (id)kIOSurfacePlaneInfo];
	}
	return IOSurfaceCreate((CFDictionaryRef)properties);
}

CFTypeID CVPixelBufferPoolGetTypeID(void)
{
	return (CFTypeID)[CVPixelBufferPoolImpl self];
}

CVReturn CVPixelBufferPoolCreate(CFAllocatorRef allocator, CFDictionaryRef poolAttributes,
    CFDictionaryRef pixelBufferAttributes, CVPixelBufferPoolRef *poolOut)
{
	CVPixelBufferPoolImpl *pool;
	long long width = 0, height = 0, format = 0;

	if (poolOut == NULL)
		return kCVReturnInvalidArgument;
	*poolOut = NULL;
	if (!cv_number(pixelBufferAttributes, kCVPixelBufferWidthKey, &width) ||
	    !cv_number(pixelBufferAttributes, kCVPixelBufferHeightKey, &height) ||
	    !cv_number(pixelBufferAttributes, kCVPixelBufferPixelFormatTypeKey, &format) ||
	    width <= 0 || width > CV_MAX_DIMENSION || height <= 0 || height > CV_MAX_DIMENSION)
		return kCVReturnInvalidPixelBufferAttributes;
	if (cv_find_format((OSType)format) == NULL)
		return kCVReturnInvalidPixelFormat;

	pool = [[CVPixelBufferPoolImpl alloc] init];
	if (pool == nil)
		return kCVReturnPoolAllocationFailed;
	pool->_width = (size_t)width;
	pool->_height = (size_t)height;
	pool->_format = (OSType)format;
	*poolOut = (CVPixelBufferPoolRef)pool;
	return kCVReturnSuccess;
}

CVReturn CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(CFAllocatorRef allocator, CVPixelBufferPoolRef pixelBufferPool,
    CFDictionaryRef auxAttributes, CVPixelBufferRef *pixelBufferOut)
{
	CVPixelBufferPoolImpl *pool = (CVPixelBufferPoolImpl *)pixelBufferPool;
	CVPixelBufferImpl *self;
	IOSurfaceRef surface;
	long long threshold = 0;
	CVReturn result;

	if (pool == nil || pixelBufferOut == NULL)
		return kCVReturnInvalidArgument;
	*pixelBufferOut = NULL;

	/* buffers are not recycled: each one is new, and the threshold counts those still alive */
	@synchronized (pool) {
		if (cv_number(auxAttributes, kCVPixelBufferPoolAllocationThresholdKey, &threshold) &&
		    (long long)pool->_live >= threshold)
			return kCVReturnWouldExceedAllocationThreshold;
		pool->_live++;
	}

	surface = cv_create_surface(pool->_width, pool->_height, cv_find_format(pool->_format));
	result = surface != NULL ? CVPixelBufferCreateWithIOSurface(allocator, surface, NULL, pixelBufferOut)
	    : kCVReturnPoolAllocationFailed;
	if (surface != NULL)
		CFRelease(surface);

	if (result == kCVReturnSuccess) {
		self = cv_buffer(*pixelBufferOut);
		self->_pool = [pool retain];
	} else {
		@synchronized (pool) {
			pool->_live--;
		}
	}
	return result;
}

CVReturn CVPixelBufferPoolCreatePixelBuffer(CFAllocatorRef allocator, CVPixelBufferPoolRef pixelBufferPool,
    CVPixelBufferRef *pixelBufferOut)
{
	return CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(allocator, pixelBufferPool, NULL, pixelBufferOut);
}

void CVPixelBufferPoolFlush(CVPixelBufferPoolRef pool, CVOptionFlags options)
{
	/* nothing is kept for reuse, so there is nothing to drop */
}

CVPixelBufferPoolRef CVPixelBufferPoolRetain(CVPixelBufferPoolRef pixelBufferPool)
{
	return (CVPixelBufferPoolRef)[(id)pixelBufferPool retain];
}

void CVPixelBufferPoolRelease(CVPixelBufferPoolRef pixelBufferPool)
{
	[(id)pixelBufferPool release];
}
/* END_CVPIXELBUFFER_POOL */
