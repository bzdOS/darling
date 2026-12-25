/* root-class-methods.h - the NSObject surface shared by stub classes.
 *
 * Stub sources compile without SDK headers, so the minimal NSObject root is
 * declared here when the real objc/NSObject.h has not been included. Behaviours
 * inherit that NSObject and override +alloc, +allocWithZone: and +new to answer
 * nil. Root classes in bootstrap images (classes_m) cannot carry a load-time bind
 * to libobjc's NSObject, so STUB_ROOT_NSOBJECT_METHODS gives them the same class
 * and instance methods, answering respondsToSelector: from the class's own method
 * lists instead of reaching objc_defaultForwardHandler.
 */
#ifndef STUB_ROOT_CLASS_METHODS_H
#define STUB_ROOT_CLASS_METHODS_H

#ifndef OBJC_BOOL_DEFINED
typedef signed char BOOL;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define OBJC_BOOL_DEFINED
#endif

#ifndef _OBJC_OBJC_H_
typedef void *Class;
typedef void *SEL;
typedef void *IMP;
typedef void *id;
#endif

#ifndef _OBJC_NSOBJECT_H_
__attribute__((objc_root_class))
@interface NSObject { Class isa; }
@end
#endif

struct stub_method { SEL name; const char *types; IMP imp; };
struct stub_method_list { unsigned int entsizeFlags, count; struct stub_method methods[]; };

__attribute__((unused)) static inline Class stub_superclass(Class cls)
{
	return cls ? ((Class *)cls)[1] : 0;
}

__attribute__((unused)) static inline int stub_is_subclass(Class cls, Class target)
{
	while (cls) {
		if (cls == target) return 1;
		cls = stub_superclass(cls);
	}
	return 0;
}

__attribute__((unused)) static inline int stub_list_has(const struct stub_method_list *l, SEL s)
{
	if (!l) return 0;
	for (unsigned int i = 0; i < l->count; i++)
		if (l->methods[i].name == s) return 1;
	return 0;
}

#define STUB_NSOBJECT_ALLOC_NIL \
+ (id)alloc { return 0; } \
+ (id)allocWithZone:(void *)zone { (void)zone; return 0; } \
+ (id)new { return 0; }

#define STUB_ROOT_NSOBJECT_METHODS(cls) \
extern const struct stub_method_list stub_cm_##cls __asm__("__OBJC_$_CLASS_METHODS_" #cls); \
extern const struct stub_method_list stub_im_##cls __asm__("__OBJC_$_INSTANCE_METHODS_" #cls); \
+ (void)initialize {} \
+ (id)class { return self; } \
+ (Class)superclass { return stub_superclass((Class)self); } \
+ (BOOL)respondsToSelector:(SEL)sel { return stub_list_has(&stub_cm_##cls, sel); } \
+ (BOOL)instancesRespondToSelector:(SEL)sel { return stub_list_has(&stub_im_##cls, sel); } \
+ (BOOL)conformsToProtocol:(void *)proto { (void)proto; return NO; } \
+ (BOOL)isSubclassOfClass:(Class)aClass { return stub_is_subclass((Class)self, aClass); } \
+ (BOOL)isKindOfClass:(Class)aClass { return stub_is_subclass(*(Class *)self, aClass); } \
+ (BOOL)isMemberOfClass:(Class)aClass { return *(Class *)self == aClass; } \
+ (id)self { return self; } \
+ (id)description { return self; } \
- (id)class { return (id)(*(Class *)self); } \
- (Class)superclass { return stub_superclass(*(Class *)self); } \
- (BOOL)respondsToSelector:(SEL)sel { return stub_list_has(&stub_im_##cls, sel); } \
- (BOOL)conformsToProtocol:(void *)proto { (void)proto; return NO; } \
- (BOOL)isKindOfClass:(Class)aClass { return stub_is_subclass(*(Class *)self, aClass); } \
- (BOOL)isMemberOfClass:(Class)aClass { return *(Class *)self == aClass; } \
- (BOOL)isProxy { return NO; } \
- (BOOL)isEqual:(id)other { return self == other; } \
- (unsigned long)hash { return (unsigned long)self; } \
- (id)self { return self; } \
- (id)performSelector:(SEL)sel { (void)sel; return 0; } \
- (id)retain { return self; } \
- (unsigned long)retainCount { return (unsigned long)-1; } \
- (id)autorelease { return self; } \
- (void *)zone { return 0; } \
- (id)description { return self; } \
- (id)debugDescription { return self; } \
- (id)copyWithZone:(void *)aZone { (void)aZone; return self; } \
- (id)copy { return self; } \
- (id)mutableCopyWithZone:(void *)aZone { (void)aZone; return self; } \
- (id)mutableCopy { return self; }

#define STUB_ROOT_NSOBJECT_RELEASE - (void)release { }

#endif
