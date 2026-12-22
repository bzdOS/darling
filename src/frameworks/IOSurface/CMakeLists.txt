project(IOSurface)

remove_sdk_framework(IOSurface)

set(DYLIB_COMPAT_VERSION "1.0.0")
set(DYLIB_CURRENT_VERSION "1.0.0")

set(FRAMEWORK_VERSION "A")

generate_sdk_framework(IOSurface
    VERSION ${FRAMEWORK_VERSION}
    HEADER "include/IOSurface"
)

set(IOSurface_sources
    src/api.m
    src/constants.m
    src/IOSurfaceObjC.m
    src/IOSurfaceMemory.c
    src/IOSurfaceProperties.c
)

add_framework(IOSurface
    FAT
    CURRENT_VERSION
    VERSION ${FRAMEWORK_VERSION}

    SOURCES
        ${IOSurface_sources}

    DEPENDENCIES
        system
        objc
        Foundation
        CoreFoundation
)
