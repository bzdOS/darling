"""stub_data_rules.py -- what is data, and how a stub generator emits it.

Shared by check-data-as-code.py (the build-time gate) and every generator that
emits stub dylibs (gen-cg-supl.py, rebuild-stub-data.py, build-extras-objc-classes.py),
so the gate and the generators cannot disagree about a name.
"""
import re
import sys

OBJC = re.compile(r"^_OBJC_(CLASS|METACLASS|IVAR|EHTYPE)_\$_")
BLOCKS = re.compile(r"^_?_NSConcrete")
# DATA_NAMES (k-prefixes, whole names, patterns) is generated from [stubs] of darling.toml by gen-from-schema.py
from stub_data_names import DATA_NAMES  # noqa: E402,F401

# Size of a zero-filled data object a stub emits for a name whose real size is
# unknown. The largest constants the consumers read are structs (CMTime is 24
# bytes), so 64 covers them; the object is always zero (NULL pointer / 0).
DATA_SIZE = 64

# image that defines ___CFConstantStringClassReference: a CFString constant binds its isa to it two-level
CF_INSTALL = "/System/Library/Frameworks/CoreFoundation.framework/Versions/A/CoreFoundation"

# Every stub that defines a class gets this one, hidden, so the root classes
# do not bind to (or shadow) libobjc's own copy.
EMPTY_CACHE_S = """\
\t.section\t__DATA,__data
\t.private_extern\t__objc_empty_cache
\t.globl\t__objc_empty_cache
\t.p2align\t3
__objc_empty_cache:
\t.quad\t0
\t.quad\t0
"""


def _load_listed():
    import os
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "stub-data-names.txt")
    try:
        return {l.strip() for l in open(path) if l.strip() and not l.startswith("#")}
    except OSError:
        return set()


# names measured to be data (build-freebsd/stub-data-names.txt): data in every stub image
LISTED = _load_listed()


# START_BEHAVIOR_DATA_NAMES
# A hand-written behaviour (stub-frameworks/behaviors/<image>/*.c) defines its
# constants itself: K(name, text) is a CFStringRef data object carrying that
# text. The behaviour source is therefore the definition of what is data -- a
# name it K()-defines must be emitted as data, with the same string value, by
# every stub generator, or the stub answers it as a no-op function and dyld
# fails the consumer with "Symbol not found".
def _behavior_data_names():
    import glob
    import os
    names = {}
    base = os.path.dirname(os.path.abspath(__file__))
    pattern = os.path.join(base, "stub-frameworks", "behaviors", "*", "*.c")
    for path in sorted(glob.glob(pattern)):
        try:
            lines = open(path)
        except OSError:
            continue
        for line in lines:
            m = re.match(r'^\s*K\(\s*(\w+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*\)', line)
            if m:
                names.setdefault("_" + m.group(1), (m.group(2), "behavior-code"))
    return names


BEHAVIOR_DATA = _behavior_data_names()
# END_BEHAVIOR_DATA_NAMES


def is_objc_symbol(name):
    return bool(OBJC.match(name))


def is_known_data(name):
    """Rules a and b of check-data-as-code.py, and the names the return type table lists as constants."""
    return bool(OBJC.match(name) or BLOCKS.match(name) or DATA_NAMES.match(name)
                or name in LISTED or name in BEHAVIOR_DATA or return_types().get(name) == "data")


def class_names(names):
    """Class names behind the _OBJC_CLASS_$_X / _OBJC_METACLASS_$_X symbols."""
    out = set()
    for n in names:
        m = re.match(r"^_OBJC_(?:CLASS|METACLASS)_\$_(.+)$", n)
        if m:
            out.add(m.group(1))
    return sorted(out)


# Names of the string constants (CFStringRef / NSString *): the object is a pointer to a constant
# CFString, not NULL. A NULL key or value crashes the callers that put a constant in a dictionary
# (+[NSDictionary dictionaryWithObjects:forKeys:count:] throws, CFDictionaryGetValue hashes NULL).
# Struct constants (CMTime, CATransform3D, callbacks), numbers (kCLLocationAccuracy*) and
# non-string objects (UTType *) are not in this set.
STRING_CONST = re.compile(
    r"^_k(SC|Sec|LS|UT|AX|AV|UN|CT|VT|CMF|CMS|CVI|CVP|CVV|CFP|CFN|CFStream|CFProxy|MA|CGColorSpace|CGImage|CGDisplay|CGWindow|CGPDF|CAGravity|CAFilter|CAMedia|CATransition|CATransaction)[A-Za-z]"
    r"|^_k[A-Z][A-Za-z0-9_]*(Notification|NotificationName|Key|Domain)$"
    r"|^_NS[A-Z][A-Za-z]*(Notification|PboardType|Key|Attribute[A-Za-z]*|Option)$"
    # constants of the frameworks the Chrome framework imports (string typed in their headers)
    r"|^_(GCController[A-Za-z]*Notification|VNBarcodeSymbology|UTTagClass|MPMediaItemProperty|MPNowPlayingInfoProperty|GCHapticsLocality"
    r"|MTLCommonCounter|MTLDevice[A-Za-z]*Notification|AVCaptureDeviceType|AVCaptureDevice[A-Za-z]*Notification"
    r"|AVCaptureSession[A-Za-z]*(Key|Notification)|AVMediaType|AVVideo|AVLayerVideoGravity"
    r"|CBAdvertisementData|CBCentralManagerScanOption|CHHaptic(Dynamic|Event)|CIDetector(Accuracy|Type)"
    r"|CADynamicRange|ASAuthorization|ASWebAuthenticationSession|AXPrefers|NSAccessibility(SearchDirection|[A-Za-z]*Subrole)"
    r"|NSTouchBarItemIdentifier|NSUserActivityType|UNNotification(Attachment|Default|Dismiss))"
    r"|^_k(TISProperty|IOSurface|MIDIProperty|MDItem|DADiskDescriptionWatch)[A-Za-z]"
    r"|^__kLSOpen[A-Za-z]")
NOT_STRING = re.compile(r"(CallBacks|Callbacks|Callback)$|^_AVSpeechUtterance|^_kIOMainPortDefault$|^_UTType[A-Z]")

# {name: (asm lines emitting the object body, source)} — real documented SDK values
# of non-string data constants. A stub that keeps them zero-filled hands the consumer
# NULL/0 (a nil UTType is survivable, a 0.0 speech rate is not the documented 0.5).
# Struct layout notes: CMTime is {int64 value, int32 timescale, uint32 flags, int64 epoch}
# (CoreMedia/CMTime.h); CATransform3D is 16 doubles in m11..m44 order, identity has 1.0 on
# the diagonal (QuartzCore/CATransform3D.h). kCMTimeZero = {0, 1, Valid, 0} and
# kCMTimeInvalid = {0, 0, Valid|Indefinite, 0} per the SDK headers. Numeric singles are
# the documented scalars: kCLLocationAccuracyBest -1.0 / HundredMeters 100.0 (doubles),
# AVSpeechUtteranceDefaultSpeechRate 0.5f / MaximumSpeechRate 1.0f,
# NSURLSessionTaskPriorityHigh 0.75f (NSURLSession.h), GCHapticDurationInfinite +Inf (float).
# Contract: data_asm emits these bytes instead of zero fill; the census then no longer
# lists the name (object_is_zero reads up to 64 bytes, every value here is non-zero
# inside them). Names that cannot be static bytes (isa-bound singletons, opaque objects,
# function pointers, predefined dictionaries) stay zero with the reason in the commit.
# START_NON_STRING_VALUES
NON_STRING_VALUES = {
    "_kCMTimeZero": (["    .quad 0", "    .long 1", "    .long 1", "    .quad 0"],
                     "sdk-doc"),
    "_kCMTimeInvalid": (["    .quad 0", "    .long 0", "    .long 17", "    .quad 0"],
                        "sdk-doc"),
    "_CATransform3DIdentity": (["    .double 1.0", "    .double 0.0", "    .double 0.0",
                                "    .double 0.0", "    .double 0.0", "    .double 1.0",
                                "    .double 0.0", "    .double 0.0", "    .double 0.0",
                                "    .double 0.0", "    .double 1.0", "    .double 0.0",
                                "    .double 0.0", "    .double 0.0", "    .double 0.0",
                                "    .double 1.0"],
                               "sdk-doc"),
    "_kCLLocationAccuracyBest": (["    .quad 0xBFF0000000000000"], "sdk-doc"),
    "_kCLLocationAccuracyHundredMeters": (["    .quad 0x4059000000000000"], "sdk-doc"),
    "_AVSpeechUtteranceDefaultSpeechRate": (["    .long 0x3F000000"], "sdk-doc"),
    "_AVSpeechUtteranceMaximumSpeechRate": (["    .long 0x3F800000"], "sdk-doc"),
    "_NSURLSessionTaskPriorityHigh": (["    .long 0x3F400000"], "sdk-doc"),
    "_GCHapticDurationInfinite": (["    .long 0x7F800000"], "sdk-doc"),
}
# END_NON_STRING_VALUES


def is_non_string_const(name):
    """a non-string data constant with a real documented SDK value in NON_STRING_VALUES"""
    return name in NON_STRING_VALUES


# Text of a string constant whose value is not its name. Priority: the cocotron definition
# (src/external/cocotron: only the CATransaction key is defined there, and its text is the name
# without the underscore, the same as the default), then the macOS value from the SDK headers or
# documentation, else the name without its underscore.
STRING_VALUES = {
    "_kCATransactionDisableActions": ("kCATransactionDisableActions", "cocotron-code"),
    "_kIOSurfaceAllocSize": ("IOSurfaceAllocSize", "sdk-doc-from-memory"),
    "_kIOSurfaceBytesPerElement": ("IOSurfaceBytesPerElement", "sdk-doc-from-memory"),
    "_kIOSurfaceBytesPerRow": ("IOSurfaceBytesPerRow", "sdk-doc-from-memory"),
    "_kIOSurfaceHeight": ("IOSurfaceHeight", "sdk-doc-from-memory"),
    "_kIOSurfacePixelFormat": ("IOSurfacePixelFormat", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneBytesPerElement": ("IOSurfacePlaneBytesPerElement", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneBytesPerRow": ("IOSurfacePlaneBytesPerRow", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneHeight": ("IOSurfacePlaneHeight", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneInfo": ("IOSurfacePlaneInfo", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneOffset": ("IOSurfacePlaneOffset", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneSize": ("IOSurfacePlaneSize", "sdk-doc-from-memory"),
    "_kIOSurfacePlaneWidth": ("IOSurfacePlaneWidth", "sdk-doc-from-memory"),
    "_kIOSurfaceWidth": ("IOSurfaceWidth", "sdk-doc-from-memory"),
    "_kTISPropertyInputSourceID": ("TISPropertyInputSourceID", "sdk-doc-from-memory"),
    "_kTISPropertyUnicodeKeyLayoutData": ("TISPropertyUnicodeKeyLayoutData", "sdk-doc-from-memory"),
    "_kMIDIPropertyDisplayName": ("displayName", "sdk-doc-from-memory"),
    "_kMIDIPropertyManufacturer": ("manufacturer", "sdk-doc-from-memory"),
    "_kMIDIPropertyUniqueID": ("uniqueID", "sdk-doc-from-memory"),
    "_kMIDIPropertyDriverVersion": ("driver version", "sdk-doc-from-memory"),
    "_AVMediaTypeAudio": ("soun", "sdk-doc-from-memory"),
    "_AVMediaTypeVideo": ("vide", "sdk-doc-from-memory"),
    "_AVMediaTypeMuxed": ("muxx", "sdk-doc-from-memory"),
    "_AVVideoCodecTypeJPEG": ("jpeg", "sdk-doc-from-memory"),
    "_UTTagClassFilenameExtension": ("public.filename-extension", "sdk-doc-from-memory"),
    "_UTTagClassMIMEType": ("public.mime-type", "sdk-doc-from-memory"),
    "_UNNotificationDefaultActionIdentifier": ("com.apple.UNNotificationDefaultActionIdentifier", "sdk-doc-from-memory"),
    "_UNNotificationDismissActionIdentifier": ("com.apple.UNNotificationDismissActionIdentifier", "sdk-doc-from-memory"),
    "_ASAuthorizationErrorDomain": ("com.apple.AuthenticationServices.AuthorizationError", "sdk-doc-from-memory"),
    "_ASWebAuthenticationSessionErrorDomain": ("com.apple.AuthenticationServices.WebAuthenticationSession", "sdk-doc-from-memory"),
    "_NSAccessibilityTabButtonSubrole": ("AXTabButton", "sdk-doc-from-memory"),
    "_kSecAttrAccount": ("acct", "sdk-doc-from-memory"),
    "_kSecAttrApplicationTag": ("atag", "sdk-doc-from-memory"),
    "_kSecAttrKeyType": ("type", "sdk-doc-from-memory"),
    "_kSecAttrType": ("type", "sdk-doc-from-memory"),
    "_kSecAttrLabel": ("labl", "sdk-doc-from-memory"),
    "_kSecAttrTokenID": ("tkid", "sdk-doc-from-memory"),
    "_kSecAttrAccessibleWhenUnlockedThisDeviceOnly": ("aku", "sdk-doc-from-memory"),
    "_kSecClassCertificate": ("cert", "sdk-doc-from-memory"),
    "_kSecMatchLimitAll": ("m_LimitAll", "sdk-doc-from-memory"),
    "_kSecPrivateKeyAttrs": ("private", "sdk-doc-from-memory"),
    "_kSecReturnAttributes": ("r_Attributes", "sdk-doc-from-memory"),
    "_kSecReturnData": ("r_Data", "sdk-doc-from-memory"),
    "_kSecValueData": ("v_Data", "sdk-doc-from-memory"),
    "_kSecCodeInfoCertificates": ("certificates", "sdk-doc-from-memory"),
    "_kSecKeyAlgorithmECDSASignatureDigestX962SHA1": ("algid:sign:ECDSA:digest-X962:SHA1", "sdk-doc-from-memory"),
    "_kSecKeyAlgorithmECDSASignatureMessageX962SHA256": ("algid:sign:ECDSA:message-X962:SHA256", "sdk-doc-from-memory"),
    "_kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA512": ("algid:sign:RSA:digest-PKCS1v15:SHA512", "sdk-doc-from-memory"),
    "_kSecKeyAlgorithmRSASignatureDigestPSSSHA384": ("algid:sign:RSA:digest-PSS:SHA384:SHA384", "sdk-doc-from-memory"),
}


def is_string_const(name):
    return bool(STRING_CONST.match(name)) and not NOT_STRING.search(name)


def string_value(name):
    """text of the CFString a string constant points to"""
    if name in STRING_VALUES:
        return STRING_VALUES[name][0]
    if name in BEHAVIOR_DATA:
        return BEHAVIOR_DATA[name][0]
    return name[1:]


def string_source(name):
    """where the text of a string constant comes from"""
    if name in STRING_VALUES:
        return STRING_VALUES[name][1]
    if name in BEHAVIOR_DATA:
        return BEHAVIOR_DATA[name][1]
    return "symbol-name"


# Images no stub generator rewrites (they have their own generator or are real system libraries);
# rebuild-stub-data.py skips them, so the caller passes the whole stub list.
# ImageIO.framework is the real implementation (build-imageio.sh). Its string constants look like stub data, so
# a rebuild would replace every function with a no-op and no image would decode.
EXCLUDE_IMAGES = re.compile(
    r"(/usr/lib/(suppl|cg-supl|SystemConfigurationExtras)\.dylib$"
    r"|/OpenDirectory\.framework/|/ImageIO\.framework/|/usr/lib/system/)")


def is_excluded_image(path):
    return bool(EXCLUDE_IMAGES.search(path))


# Data names the injected image (darling-extras.dylib) must not export: the framework that owns the
# constant is a stand-in of its own (OpenDirectory) and exports it first-class; the injected image comes
# first in the flat lookup order and its zero object would hide that one. Data counterpart of
# SHADOW_FROM in rebuild-stub-data.py.
INJECTED_DATA_SHADOW = re.compile(
    r"^_k(ODAttributeType(AllAttributes|AltSecurityIdentities|MetaRecordName|RecordName)|ODRecordTypeUsers)$")


def is_injected_data_shadow(name):
    return bool(INJECTED_DATA_SHADOW.match(name))


# Symbols with a noreturn contract: a stub that "returns" makes the caller fall through into
# unrelated code (measured: _abort stub returning let the throw helper's tail run into Chrome code).
# Generators emit an immediate trap instead of `xorl %eax,%eax; retq` for these names.
# Keep this set explicit (name-based), not heuristic: only names whose contract is noreturn.
# START_NORETURN_STUBS
NORETURN_STUBS = frozenset({
    "_abort",
    "__abort",
    "___abort",
    "__exit",
    "__Exit",
    "_exit",
    "____Exit",
    "___pthread_exit",
    "__pthread_exit",
    "_pthread_exit",
    "___assert_rtn",
    "___stack_chk_fail",
    "___chk_fail",
    "__assert_rtn",
    "__os_unfair_lock_corruption_abort",
    "__os_unfair_lock_recursive_abort",
    "__os_unfair_lock_unowned_abort",
    "__ZSt9terminatev",
    "__cxa_bad_cast",
    "__libc_fatal",
    "_err",
    "__err",
    "_errc",
    "__errc",
    "_errx",
    "__errx",
    "_verr",
    "__verr",
    "_verrc",
    "__verrc",
    "_verrx",
    "__verrx",
})
# END_NORETURN_STUBS


def is_noreturn_stub(name):
    """True when a generated text stub for name must trap instead of returning."""
    return name in NORETURN_STUBS


# Contract: data_asm emits NON_STRING_VALUES bytes for a listed non-string constant
# instead of zero fill (the name counts as retyped, so a stub that already carries it
# is rebuilt); every other name keeps the old zero-filled or CFString emission.
# START_DATA_ASM_NON_STRING
def data_asm(name, size=DATA_SIZE, strings=False):
    """Assembly for one exported data object: zero filled, or for a string constant a pointer to a
    constant CFString (text = string_value(name)), or for a listed non-string constant its real
    documented SDK bytes. The CFString isa is
    ___CFConstantStringClassReference; the image must be linked against CF_INSTALL (-needed_library)
    so the isa is a two-level bind (strings=True); anything else keeps zero filled objects."""
    if strings and is_string_const(name):
        lab = re.sub(r"[^A-Za-z0-9_]", "_", name)
        text = string_value(name)
        return [".section __TEXT,__cstring,cstring_literals", "L_s_%s:" % lab,
                '    .asciz "%s"' % text,
                ".section __DATA,__cfstring", ".p2align 3", "L_cf_%s:" % lab,
                "    .quad ___CFConstantStringClassReference", "    .long 0x7c8", "    .long 0",
                "    .quad L_s_%s" % lab, "    .quad %d" % len(text),
                ".section __DATA,__data", ".globl " + name, ".p2align 4", name + ":",
                "    .quad L_cf_%s" % lab, ".space %d, 0" % (size - 8)]
    if strings and is_non_string_const(name):
        body, _src = NON_STRING_VALUES[name]
        return ([".section __DATA,__data", ".globl " + name, ".p2align 4", name + ":"] +
                body)
    return [".section __DATA,__data", ".globl " + name, ".p2align 4", name + ":",
            ".space %d, 0" % size]
# END_DATA_ASM_NON_STRING


# Per-class additions to the template (classes_m): ivars and methods appended verbatim,
# only for the named class. NSConstantDictionary answers its nine measured selectors
# itself instead of the global forward handler: build-freebsd/SERIES-FIX24-DIAG.md
# measured all nine as OBJC-FWD-MISS in every fix24 run (41 % of the hits), and the
# forward handler's nil/0 is the empty-dictionary answer the rc133 class hangs on.
# Two string primitives (OBJC-FWD-MISS in a Chrome run, right after the Wayland
# event class registers): something hands a dictionary record to CFString code. A dictionary has no characters, so
# _encodingCantBeStoredInEightBitCFString answers NO and getCharacters:range: writes `range.length` zero characters
# instead of leaving the caller's buffer uninitialised.
# Its instances are the constant records the linker emits into __objc_dictobj: measured
# over the six records of one framework binary, the record is
# {isa, word, count, keys, values}, 40 bytes, the key/value arrays holding `count`
# pointers each. length answers the stored pair count; _fastCharacterContents answers
# NULL — the stored pairs have no flat character buffer (the tree's own
# -[NSString _fastCharacterContents] answers NULL the same way, NSString.m). The six
# isX__ are the NSObject-level NO (NSObject (__NSIsKinds) in
# src/external/corefoundation/NSObject.m); release is a no-op on a static record.
# The generated file is compiled without an include path, so BOOL/NO come from this
# typedef: the runtime's x86_64 BOOL is signed char (objc.h).
_NSCT_PRELUDE = "typedef signed char BOOL;\n#define NO ((BOOL)0)\ntypedef struct { unsigned long location, length; } NSRange;\n\n"
_NSCT_IVARS = ("    unsigned long _flags;\n    unsigned long _count;\n"
               "    id *_keys;\n    id *_values;\n")
_NSCT_METHODS = (
    "- (unsigned long)length { return _count; }\n"
    "- (const unsigned short *)_fastCharacterContents { return 0; }\n"
    "- (BOOL)isNSArray__ { return NO; }\n"
    "- (BOOL)isNSData__ { return NO; }\n"
    "- (BOOL)isNSDate__ { return NO; }\n"
    "- (BOOL)isNSDictionary__ { return NO; }\n"
    "- (BOOL)isNSNumber__ { return NO; }\n"
    "- (BOOL)isNSString__ { return NO; }\n"
    "- (void)release { }\n"
    "- (BOOL)_encodingCantBeStoredInEightBitCFString { return NO; }\n"
    "- (void)getCharacters:(unsigned short *)buffer range:(NSRange)range"
    " { unsigned long i; for (i = 0; i < range.length; i++) buffer[i] = 0; }\n")
EXTRAS = {"NSConstantDictionary": (_NSCT_PRELUDE, _NSCT_IVARS, _NSCT_METHODS)}


def noreturn_stub_asm(name):
    """Assembly for a noreturn stub: immediate trap (ud2), no return.

    Used instead of `xorl %eax,%eax; retq` for symbols whose contract never returns,
    so a call reaches the symbol's own trap site rather than falling through into
    unrelated code.
    """
    return [".text", ".globl " + name, ".p2align 4", name + ":", "    ud2", "1:  jmp 1b"]


# Contract: the body of a stub follows the return type of the function, read from stub-return-types.txt; a name
# without a line there stops the build. "xor eax, eax; ret" answers only a caller that reads eax: a double comes
# back in xmm0, a long double in st0, and a struct over 16 bytes is written by the callee through rdi, so the
# one-body stub handed every other caller whatever was in that register or memory before the call.
# START_STUB_RETURN_TYPES
RETURN_CLASS = re.compile(r"^(void|int|int2|fp|fp2|x87|data|mem:[1-9][0-9]*)$")
# every return register: integer pair and the two SSE ones, so one body serves void, int, int2, fp and fp2
ZERO_RETURN_REGISTERS = ("    xorl %eax, %eax", "    xorl %edx, %edx", "    xorps %xmm0, %xmm0",
                         "    xorps %xmm1, %xmm1", "    retq")
_RETURN_TYPES = {}


def parse_return_types(text, where="stub-return-types.txt"):
    """{symbol: class} of a table text; a line that cannot be read or a repeated symbol is refused"""
    types = {}
    for n, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        p = line.split("\t")
        if len(p) != 4 or not p[0].startswith("_") or not RETURN_CLASS.match(p[1]) or p[0] in types:
            raise SystemExit("%s:%d: bad or repeated line: %r" % (where, n, line))
        types[p[0]] = p[1]
    return types


def return_types():
    if not _RETURN_TYPES:
        import os
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "stub-return-types.txt")
        with open(path) as f:
            _RETURN_TYPES.update(parse_return_types(f.read(), path))
    return _RETURN_TYPES


def require_typed(names, who):
    """stop before anything is written when a name to be stubbed has no return type"""
    types = return_types()
    missing = sorted(n for n in names if not is_noreturn_stub(n) and types.get(n, "data") == "data")
    if missing:
        sys.exit("%s: FAIL no return type for %d stubbed function(s), add each to stub-return-types.txt: %s"
                 % (who, len(missing), " ".join(missing)))


def func_stub_asm(name):
    """Assembly of one stubbed function: it answers 0 in whatever place its return type is read from."""
    if is_noreturn_stub(name):
        return noreturn_stub_asm(name)
    require_typed([name], "func_stub_asm")
    cls = return_types()[name]
    head = [".text", ".globl " + name, ".p2align 4", name + ":"]
    if cls.startswith("mem:"):
        # rdi is the caller's buffer and comes back in rax; DF is clear by the calling convention
        return head + ["    movq %rdi, %rdx", "    xorl %eax, %eax", "    movl $" + cls[4:] + ", %ecx",
                       "    rep stosb", "    movq %rdx, %rax", "    retq"]
    if cls == "x87":
        return head + ["    fldz", "    retq"]
    return head + list(ZERO_RETURN_REGISTERS)


# Bodies that stubs built before the table carry: the old generator line, and a compiled `void f(void) {}`.
_OLD_ZERO_EAX = ("xorl %eax, %eax", "retq")
_OLD_EMPTY = (("pushq %rbp", "movq %rsp, %rbp", "popq %rbp", "retq"), ("retq",))
_STUB_INSNS = frozenset([" ".join(i.split()) for i in ZERO_RETURN_REGISTERS] + [
    "pushq %rbp", "movq %rsp, %rbp", "popq %rbp", "movq %rdi, %rdx", "movq %rdx, %rax",
    "rep stosb %al, %es:(%rdi)", "fldz", "ud2"])


def stub_body_is_stale(name, body):
    """True when an installed generic stub (body: its instructions) leaves the caller's result unset"""
    cls = return_types().get(name)
    if is_noreturn_stub(name) or cls == "data":
        return False
    if tuple(body) == _OLD_ZERO_EAX:
        return cls not in ("void", "int")
    if tuple(body) in _OLD_EMPTY:
        return cls != "void"
    return False


def is_stub_body(body):
    """True when the instructions are those of a generated stub, not of an implementation"""
    for i in body:
        struct_size = i.startswith("movl $") and i.endswith(", %ecx")
        trap_loop = i.startswith("jmp 0x")   # noreturn_stub_asm
        if not (i in _STUB_INSNS or struct_size or trap_loop):
            return False
    return True
# END_STUB_RETURN_TYPES


# Contract: classes_m emits the seven root-class methods every stub class gets; a class
# named in EXTRAS additionally gets its ivars in the @interface and its own methods after
# the seven, and its prelude (typedefs the header-free generated file cannot include).
# Without an entry the output is byte-identical to the seven-method template.
# START_CLASSES_M_EXTRAS
def classes_m(classes):
    """Objective-C source: one real root class per name (valid isa, metaclass).

    Root classes with their own methods: inheriting NSObject would add a load-time
    bind to _OBJC_METACLASS_$_NSObject, which the guest refuses at image load.
    +alloc/+new return nil, so the usual `[[X alloc] init...]` is a message to nil.
    """
    out = []
    for c in classes:
        prelude, ivars, extra = EXTRAS.get(c, ("", "", ""))
        if prelude:
            out.append(prelude)
        body = ("{\n" + ivars + "}") if ivars else ""
        out.append("__attribute__((objc_root_class))\n@interface %s%s\n@end\n"
                   "@implementation %s\n"
                   "+ (id)alloc { return 0; }\n+ (id)allocWithZone:(void *)z { (void)z; return 0; }\n"
                   "+ (id)new { return 0; }\n"
                   "- (id)description { return self; }\n"
                   "- (id)copyWithZone:(void *)zone { (void)zone; return self; }\n"
                   "- (id)copy { return self; }\n"
                   "- (id)class { return self; }\n"
                   "%s"
                   "@end\n" % (c, body, c, extra))
    return "".join(out)
# END_CLASSES_M_EXTRAS
