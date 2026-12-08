/* Global _NSApp export for Chrome dlopen.
 * 
 * In macOS, _NSApp is exported by AppKit.framework as NSApplication *.
 * Our overlayed AppKit defines it but does not export it (stab symbol).
 * This file creates a re-export in AppKitExtras.dylib so dyld resolves
 * _NSApp during Chrome's dlopen("Google Chrome for Testing Framework").
 *
 * Simple global with default visibility — no initialization needed. */
__attribute__((visibility("default"))) void *NSApp __asm__("_NSApp");
