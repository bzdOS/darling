/* Shim: OpenGL/OpenGL.h is provided by the Darling OpenGL framework
 * (src/frameworks/OpenGL/include/OpenGL/OpenGL.h). missing-headers is
 * placed first on -I so this shim is found first and redirects to the
 * real header via #include_next, avoiding the missing-cocotron-header
 * fatal for #import <OpenGL/OpenGL.h> in CoreGraphics sources. */
#ifndef BSDOS_SHIM_OPENGL_H
#define BSDOS_SHIM_OPENGL_H

#include_next <OpenGL/OpenGL.h>

#endif /* BSDOS_SHIM_OPENGL_H */
