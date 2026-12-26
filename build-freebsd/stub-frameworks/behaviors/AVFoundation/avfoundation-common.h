/* avfoundation-common.h - the shared declarations of AVFoundation behaviour sources.
 *
 * Behaviours of AVFoundation and of images that include them share one header,
 * guarded so including several behaviour sources in one translation unit does not
 * repeat the declarations. */
#ifndef AVFOUNDATION_COMMON_H
#define AVFOUNDATION_COMMON_H

#include "../../root-class-methods.h"

extern void dispatch_async(void *queue, void (^block)(void));
extern void *dispatch_get_global_queue(long identifier, unsigned long flags);
extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern id objc_msgSend(id self, SEL cmd, ...);
extern id class_createInstance(Class cls, unsigned long extraBytes);
extern id objc_autorelease(id obj);

#endif
