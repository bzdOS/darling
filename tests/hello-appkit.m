/* hello-appkit.m -- minimal independent AppKit window positive control (no Chrome).
 * Drives sharedApplication -> NSWindow -> makeKeyAndOrderFront: -> [NSApp run].
 * Backend/hook markers (wl_display_connect, newWindowWithDelegate,
 * _createPlatformWindowOnMainThread, ORDERFRONT-PROBE, NSApplication run enter)
 * are emitted by Wayland.backend / the AppKitExtras stub as a consequence of these
 * calls; this file prints only its own hello-appkit: markers.
 * No app/window delegate is set: in this Cocotron NSApp/NSWindow.delegate is assign
 * and releasing a delegate crashes the run loop (SALVAGE-SEPT-GUI.md 9.6); none needed. */

#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#import <stdio.h>

/* START_HELLO_APPKIT_RUN */
int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];

    NSApplication *app = [NSApplication sharedApplication];
    printf("hello-appkit: [NSApplication class]=%s app=%p\n",
           class_getName([NSApplication class]), (void *)app);
    fflush(stdout);

    NSRect frame = NSMakeRect(0.0, 0.0, 640.0, 480.0);
    NSUInteger style = NSTitledWindowMask | NSClosableWindowMask
                    | NSMiniaturizableWindowMask | NSResizableWindowMask;
    NSWindow *win = [[NSWindow alloc] initWithContentRect:frame
                                                styleMask:style
                                                  backing:NSBackingStoreBuffered
                                                    defer:NO];
    [win setTitle:@"hello-appkit"];
    [win makeKeyAndOrderFront:nil];

    printf("hello-appkit: NSApplication=%s window=%p visible=%d\n",
           class_getName([app class]), (void *)win, (int)[win isVisible]);
    fflush(stdout);

    [app run];
    (void)pool; /* run does not return; the smoke harness kills the guest after WAIT_SECS */
    return 0;
}
/* END_HELLO_APPKIT_RUN */
