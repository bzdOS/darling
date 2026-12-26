/* AVFoundationExtras behaviour: the ObjC classes Chrome binds to this wrapper.
 *
 * Contract: the image exports _OBJC_CLASS_$_X and _OBJC_METACLASS_$_X for every X
 * below as real root class objects (valid isa/metaclass, never instantiated:
 * +alloc answers nil). These are the classes the CFT framework carries a strong
 * two-level bind for with this wrapper as the expected image ("(from
 * AVFoundationExtras)"), so the wrapper itself must define them: a re-export of
 * AVFoundation is not followed for every bind (measured: dlopen of the CFT
 * framework after a dlclose failed on _OBJC_CLASS_$_AVSampleBufferAudioRenderer
 * with "Expected in: /usr/lib/AVFoundationExtras.dylib"). AVFoundation defines
 * the same names; both images compile the same behaviour sources, so the two
 * copies cannot drift apart. The nm-audit gate exempts a class only when this
 * wrapper includes it from behaviors/AVFoundation/.
 *
 * Hand written (not generated): the inventory records the pairs as satisfied
 * through the re-export closure, so the generator never emits them here. */
/* No camera and no microphone here: access is denied, and a request is answered NO on a queue, as the framework
 * answers it. Both images that define AVCaptureDevice answer alike: a lookup by name may return either class. */
/* START_AVFOUNDATIONEXTRAS_DYLIB_SHARED_CLASSES */
#include "../AVFoundation/AVCaptureDevice.m"
#include "../AVFoundation/AVCaptureDeviceDiscoverySession.m"
#include "../AVFoundation/AVCaptureDeviceInput.m"
#include "../AVFoundation/AVCapturePhotoOutput.m"
#include "../AVFoundation/AVCapturePhotoSettings.m"
#include "../AVFoundation/AVCaptureSession.m"
#include "../AVFoundation/AVCaptureVideoDataOutput.m"
#include "../AVFoundation/avsample.m"
#include "../AVFoundation/AVSampleBufferDisplayLayer.m"
#include "../AVFoundation/avrendersync.m"
/* END_AVFOUNDATIONEXTRAS_DYLIB_SHARED_CLASSES */
