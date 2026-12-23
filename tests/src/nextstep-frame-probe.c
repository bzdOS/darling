/* START_NEXTSTEP_FRAME_PROBE
 * Contract: a subclass of the class an application binds as NSNextStepFrame through the AppKit wrapper
 * has an NSView above it and +alloc answers an object; without both a borderless window gets no frame view. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void *id;
typedef void *Class;
typedef void *SEL;

int main(void)
{
    void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW);
    void *wrapper = dlopen("/usr/lib/AppKitExtras.dylib", RTLD_NOW);
    if (!objc || !wrapper) {
        printf("PROBE-FAIL nextstep-frame dlopen: %s\n", dlerror());
        return 1;
    }

    Class (*superclass_of)(Class) = dlsym(objc, "class_getSuperclass");
    const char *(*name_of)(Class) = dlsym(objc, "class_getName");
    Class (*make_pair)(Class, const char *, unsigned long) = dlsym(objc, "objc_allocateClassPair");
    void (*register_pair)(Class) = dlsym(objc, "objc_registerClassPair");
    SEL (*selector)(const char *) = dlsym(objc, "sel_registerName");
    void *send = dlsym(objc, "objc_msgSend");
    Class base = dlsym(wrapper, "OBJC_CLASS_$_NSNextStepFrame");
    if (!superclass_of || !name_of || !make_pair || !register_pair || !selector || !send || !base) {
        printf("PROBE-FAIL nextstep-frame missing symbol, class=%p\n", base);
        return 1;
    }

    /* a class taken from the symbol table is not realized until its first message, and the runtime refuses to subclass it before that */
    ((Class (*)(Class, SEL))send)(base, selector("class"));
    Class sub = make_pair(base, "ProbeBorderlessFrame", 0);
    if (!sub) {
        printf("PROBE-FAIL nextstep-frame no subclass of %s\n", name_of(base));
        return 1;
    }
    register_pair(sub);

    int is_view = 0;
    printf("nextstep-frame chain:");
    for (Class c = superclass_of(sub); c; c = superclass_of(c)) {
        printf(" %s", name_of(c));
        if (strcmp(name_of(c), "NSView") == 0)
            is_view = 1;
    }
    printf("\n");

    id object = ((id (*)(id, SEL))send)((id)sub, selector("alloc"));
    printf("PROBE-%s nextstep-frame is_view=%d alloc=%p\n", is_view && object ? "OK" : "FAIL", is_view, object);
    return is_view && object ? 0 : 1;
}
/* END_NEXTSTEP_FRAME_PROBE */
