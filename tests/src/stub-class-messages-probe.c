/* stub-class-messages-probe: for every class of the missing-class inventory except
 * NSObject itself, load its expected image and send the ordinary NSObject queries
 * that used to reach objc_defaultForwardHandler and abort the process.
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 *
 * --check (on the host, from the source root or with DARLING_SRC_DIR set) verifies
 * that the table below still covers every inventory pair and marks the same root
 * classes; the guest run itself takes no arguments.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *Class;
typedef void *SEL;
typedef void *id;

extern Class objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern void *objc_msgSend(void *, void *, ...);

struct stub_case { const char *cls, *img, *load; int root; };

/* root=1: a class emitted by classes_m, which stays a root class with the NSObject
 * method set of its own instead of an NSObject superclass.
 * root=REAL: a class with an implementation of its own; it allocates like any other. */
#define REAL 2
static const struct stub_case cases[] = {
	{ "ASAuthorizationController", "AuthenticationServices", "AuthenticationServices", REAL },
	{ "ASAuthorizationPlatformPublicKeyCredentialAssertion", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "ASAuthorizationPlatformPublicKeyCredentialDescriptor", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "ASAuthorizationPlatformPublicKeyCredentialProvider", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "ASAuthorizationPlatformPublicKeyCredentialRegistration", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "ASAuthorizationSingleSignOnProvider", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "ASWebAuthenticationSessionWebBrowserSessionManager", "AuthenticationServices", "AuthenticationServices", 0 },
	{ "AVCaptureDevice", "AVFoundation", "AVFoundation", 0 },
	{ "AVCaptureDeviceDiscoverySession", "AVFoundation", "AVFoundation", 0 },
	{ "AVCaptureDeviceInput", "AVFoundation", "AVFoundation", 0 },
	{ "AVCapturePhotoOutput", "AVFoundation", "AVFoundation", 0 },
	{ "AVCapturePhotoSettings", "AVFoundation", "AVFoundation", 0 },
	{ "AVCaptureSession", "AVFoundation", "AVFoundation", 0 },
	{ "AVCaptureVideoDataOutput", "AVFoundation", "AVFoundation", 0 },
	{ "AVSampleBufferAudioRenderer", "AVFoundation", "AVFoundation", 0 },
	{ "AVSampleBufferDisplayLayer", "AVFoundation", "AVFoundation", 0 },
	{ "AVSampleBufferRenderSynchronizer", "AVFoundation", "AVFoundation", 0 },
	{ "CAContext", "QuartzCore", "QuartzCore", 0 },
	{ "CAEDRMetadata", "QuartzCore", "QuartzCore", 0 },
	{ "CALayerHost", "QuartzCore", "QuartzCore", 0 },
	{ "CAMetalLayer", "QuartzCore", "QuartzCore", 0 },
	{ "CAShapeLayer", "QuartzCore", "QuartzCore", 0 },
	{ "CATransformLayer", "QuartzCore", "QuartzCore", 0 },
	{ "CBCentralManager", "CoreBluetooth", "CoreBluetooth", 0 },
	{ "CBPeripheralManager", "CoreBluetooth", "CoreBluetooth", 0 },
	{ "CBUUID", "CoreBluetooth", "CoreBluetooth", 0 },
	{ "GCController", "GameController", "GameController", 0 },
	{ "GCDualSenseGamepad", "GameController", "GameController", 0 },
	{ "GCDualShockGamepad", "GameController", "GameController", 0 },
	{ "GCXboxGamepad", "GameController", "GameController", 0 },
	{ "MPMediaItemArtwork", "MediaPlayer", "MediaPlayer", 0 },
	{ "MPNowPlayingInfoCenter", "MediaPlayer", "MediaPlayer", 0 },
	{ "MPRemoteCommandCenter", "MediaPlayer", "MediaPlayer", 0 },
	{ "MTLArgumentDescriptor", "Metal", "Metal", 0 },
	{ "MTLBlitPassDescriptor", "Metal", "Metal", 0 },
	{ "MTLCaptureDescriptor", "Metal", "Metal", 0 },
	{ "MTLCaptureManager", "Metal", "Metal", 0 },
	{ "MTLCompileOptions", "Metal", "Metal", 0 },
	{ "MTLComputePassDescriptor", "Metal", "Metal", 0 },
	{ "MTLComputePipelineDescriptor", "Metal", "Metal", 0 },
	{ "MTLCounterSampleBufferDescriptor", "Metal", "Metal", 0 },
	{ "MTLDepthStencilDescriptor", "Metal", "Metal", 0 },
	{ "MTLFunctionConstantValues", "Metal", "Metal", 0 },
	{ "MTLIndirectCommandBufferDescriptor", "Metal", "Metal", 0 },
	{ "MTLRenderPassDescriptor", "Metal", "Metal", 0 },
	{ "MTLRenderPipelineColorAttachmentDescriptor", "Metal", "Metal", 0 },
	{ "MTLRenderPipelineDescriptor", "Metal", "Metal", 0 },
	{ "MTLSamplerDescriptor", "Metal", "Metal", 0 },
	{ "MTLSharedEventListener", "Metal", "Metal", 0 },
	{ "MTLStencilDescriptor", "Metal", "Metal", 0 },
	{ "MTLTextureDescriptor", "Metal", "Metal", 0 },
	{ "MTLVertexAttributeDescriptor", "Metal", "Metal", 0 },
	{ "MTLVertexBufferLayoutDescriptor", "Metal", "Metal", 0 },
	{ "MTLVertexDescriptor", "Metal", "Metal", 0 },
	{ "NSAccessibilityCustomAction", "AppKit", "AppKitExtras.dylib", 1 },
	{ "NSColorSampler", "AppKit", "AppKitExtras.dylib", 1 },
	{ "NSNetService", "Foundation", "FoundationExtras.dylib", 1 },
	{ "NSNetServiceBrowser", "Foundation", "FoundationExtras.dylib", 1 },
	{ "NSPreviewRepresentingActivityItem", "AppKit", "AppKitExtras.dylib", 1 },
	{ "NSStatusBarButton", "AppKit", "AppKitExtras.dylib", 1 },
	{ "NSTask", "Foundation", "FoundationExtras.dylib", 1 },
	{ "NSURLProtocol", "Foundation", "Foundation", REAL },
	{ "UTType", "UniformTypeIdentifiers", "UniformTypeIdentifiers", REAL },
	{ "VNDetectBarcodesRequest", "Vision", "Vision", 0 },
	{ "VNDetectFaceLandmarksRequest", "Vision", "Vision", 0 },
	{ "VNImageRequestHandler", "Vision", "Vision", 0 },
};

#define NCASES ((int)(sizeof cases / sizeof cases[0]))

static void *load_image(const char *img, char *buf, size_t n)
{
	void *h;
	snprintf(buf, n, "/System/Library/Frameworks/%s.framework/Versions/A/%s", img, img);
	if ((h = dlopen(buf, RTLD_NOW))) return h;
	snprintf(buf, n, "/System/Library/Frameworks/%s.framework/Versions/C/%s", img, img);
	if ((h = dlopen(buf, RTLD_NOW))) return h;
	snprintf(buf, n, "/usr/lib/%s", img);
	return dlopen(buf, RTLD_NOW);
}

static const char *base_name(const char *s)
{
	const char *p = strrchr(s, '/');
	return p ? p + 1 : s;
}

static int check_table(const char *root)
{
	char path[1024], line[1024];
	const char *lists[2] = { "stub-data-images.txt", "stub-owned-images.txt" };
	char bases[512][256];
	int nbases = 0;
	for (int k = 0; k < 2; k++) {
		snprintf(path, sizeof path, "%s/build-freebsd/%s", root, lists[k]);
		FILE *f = fopen(path, "r");
		if (!f) { printf("STUBMSG-CHECK FAIL cannot read %s\n", path); return 1; }
		while (fgets(line, sizeof line, f)) {
			char *p = line;
			while (*p == ' ' || *p == '\t') p++;
			if (!*p || *p == '#') continue;
			char *e = p + strlen(p);
			while (e > p && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
			if (nbases < 512)
				snprintf(bases[nbases++], 256, "%s", base_name(p));
		}
		fclose(f);
	}
	snprintf(path, sizeof path, "%s/build-freebsd/objc-class-inventory.txt", root);
	FILE *f = fopen(path, "r");
	if (!f) { printf("STUBMSG-CHECK FAIL cannot read %s\n", path); return 1; }
	int bad = 0, n = 0;
	while (fgets(line, sizeof line, f)) {
		char cls[256], img[256];
		if (line[0] == '#' || line[0] == '\n') continue;
		if (sscanf(line, "%255s %255s", cls, img) != 2) continue;
		if (!strcmp(cls, "NSObject")) continue;
		int stubimg = 0;
		for (int k = 0; k < nbases; k++)
			if (!strcmp(base_name(img), bases[k])) { stubimg = 1; break; }
		int rootcls = !stubimg;
		int found = -1;
		for (int i = 0; i < NCASES; i++)
			if (!strcmp(cases[i].cls, cls) && !strcmp(cases[i].img, img)) found = i;
		n++;
		if (found < 0 || (cases[found].root != REAL && cases[found].root != rootcls)) {
			printf("STUBMSG-CHECK BAD %s %s root=%d found=%d\n", cls, img, rootcls, found);
			bad++;
		}
	}
	fclose(f);
	printf("STUBMSG-CHECK %s n=%d table=%d bad=%d\n", bad ? "FAIL" : "pass", n, NCASES, bad);
	return bad != 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--check")) {
		const char *root = getenv("DARLING_SRC_DIR");
		if (!root || !*root) root = ".";
		return check_table(root);
	}
	Class nsObject = objc_getClass("NSObject");
	SEL sResp = sel_registerName("respondsToSelector:");
	SEL sInstancesResp = sel_registerName("instancesRespondToSelector:");
	SEL sClass = sel_registerName("class");
	SEL sSub = sel_registerName("isSubclassOfClass:");
	SEL sAlloc = sel_registerName("alloc");
	SEL sAllocZone = sel_registerName("allocWithZone:");
	SEL sNew = sel_registerName("new");
	SEL sInit = sel_registerName("init");
	SEL sAbsent = sel_registerName("stubProbeNoSuchSelectorXYZ:");
	char imgpath[512];
	int bad = 0;
	printf("STUBMSG start nsObject=%p cases=%d\n", (void *)nsObject, NCASES); fflush(stdout);
	if (!nsObject) { printf("PROBE-FAIL stub-class-messages-probe: no NSObject\n"); return 1; }
	for (int i = 0; i < NCASES; i++) {
		const char *cls = cases[i].cls, *img = cases[i].img;
		printf("STUBMSG %s %s begin\n", cls, img); fflush(stdout);
		void *h = load_image(cases[i].load, imgpath, sizeof imgpath);
		if (!h) { printf("STUBMSG BAD %s dlopen %s: %s\n", cls, imgpath, dlerror()); bad++; continue; }
		Class c = objc_getClass(cls);
		if (!c) { printf("STUBMSG BAD %s objc_getClass NULL\n", cls); bad++; continue; }
		signed char r = ((signed char (*)(id, SEL, SEL))objc_msgSend)((id)c, sResp, sAbsent);
		if (r) { printf("STUBMSG BAD %s respondsToSelector: absent answered %d\n", cls, (int)r); bad++; }
		signed char ir = ((signed char (*)(id, SEL, SEL))objc_msgSend)((id)c, sInstancesResp, sAbsent);
		if (ir) { printf("STUBMSG BAD %s instancesRespondToSelector: absent answered %d\n", cls, (int)ir); bad++; }
		signed char own = ((signed char (*)(id, SEL, SEL))objc_msgSend)((id)c, sResp, sAlloc);
		if (!own) { printf("STUBMSG BAD %s respondsToSelector: alloc answered 0\n", cls); bad++; }
		Class got = ((Class (*)(id, SEL))objc_msgSend)((id)c, sClass);
		if (got != c) { printf("STUBMSG BAD %s +class %p != %p\n", cls, (void *)got, (void *)c); bad++; }
		signed char sub = ((signed char (*)(id, SEL, Class))objc_msgSend)((id)c, sSub, nsObject);
		if (sub != (cases[i].root == 1 ? 0 : 1)) {
			printf("STUBMSG BAD %s isSubclassOfClass:NSObject=%d want=%d\n", cls, (int)sub, cases[i].root == 1 ? 0 : 1);
			bad++;
		}
		/* START_STUBMSG_REAL_CLASS */
		if (cases[i].root == REAL) {
			id made = ((id (*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)((id)c, sAlloc), sInit);
			Class of = made ? ((Class (*)(id, SEL))objc_msgSend)(made, sClass) : 0;
			if (of != c) { printf("STUBMSG BAD %s made an instance of %p, not of %p\n", cls, (void *)of, (void *)c); bad++; }
			printf("STUBMSG %s ok real\n", cls); fflush(stdout);
			continue;
		}
		/* END_STUBMSG_REAL_CLASS */
		id a = ((id (*)(id, SEL))objc_msgSend)((id)c, sAlloc);
		if (a) { printf("STUBMSG BAD %s +alloc %p\n", cls, a); bad++; }
		id z = ((id (*)(id, SEL, void *))objc_msgSend)((id)c, sAllocZone, 0);
		if (z) { printf("STUBMSG BAD %s +allocWithZone: %p\n", cls, z); bad++; }
		id nw = ((id (*)(id, SEL))objc_msgSend)((id)c, sNew);
		if (nw) { printf("STUBMSG BAD %s +new %p\n", cls, nw); bad++; }
		id o = ((id (*)(id, SEL))objc_msgSend)(a, sInit);
		if (o) { printf("STUBMSG BAD %s [[alloc] init] %p\n", cls, o); bad++; }
		printf("STUBMSG %s ok\n", cls); fflush(stdout);
	}
	printf("STUB-MSG-VERDICT %s n=%d bad=%d\n", bad ? "FAIL" : "pass", NCASES, bad);
	printf("PROBE-%s stub-class-messages-probe: n=%d bad=%d\n", bad ? "FAIL" : "OK", NCASES, bad);
	return bad ? 1 : 0;
}
