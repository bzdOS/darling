project(CoreVideo)

remove_sdk_framework(CoreVideo)

set(DYLIB_COMPAT_VERSION "1.2.0")
set(DYLIB_CURRENT_VERSION "1.5.0")

set(FRAMEWORK_VERSION "A")

include_directories(BEFORE ${CMAKE_CURRENT_BINARY_DIR})

generate_sdk_framework(CoreVideo
    VERSION ${FRAMEWORK_VERSION}
    HEADER "include/CoreVideo"
)

# START_COREVIDEO_SOURCES
# build-freebsd/build-gui.sh reads this list too
set(CoreVideo_sources
    src/constants.c
    src/CVDisplayLink.m
    src/CVPixelBuffer.m
)
# END_COREVIDEO_SOURCES

add_framework(CoreVideo
    FAT
    CURRENT_VERSION
    VERSION ${FRAMEWORK_VERSION}

    SOURCES
        ${CoreVideo_sources}

    DEPENDENCIES
        system
        objc
        Foundation
        CoreFoundation
        CoreGraphics
        IOSurface
)

