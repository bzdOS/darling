/* AuthenticationServices behaviour: ASAuthorizationController.
 *
 * Hand written, not from gen-objc-class-stubs.py: applications subclass this class, so it needs a
 * superclass. The generator's root stand-in answers nil to +alloc, so no subclass of it can be
 * instantiated. Nothing is authorized here: -performRequests does nothing and the delegate is not
 * called, which is what the same messages to nil did. */
#include "../../root-class-methods.h"
/* START_AUTHENTICATIONSERVICES_ASAUTHORIZATIONCONTROLLER */
@interface NSObject (StubInit)
- (id)init;
@end

@interface ASAuthorizationController : NSObject
@end

@implementation ASAuthorizationController
- (id)initWithAuthorizationRequests:(id)requests { (void)requests; return [self init]; }
- (id)authorizationRequests { return 0; }
- (id)delegate { return 0; }
- (void)setDelegate:(id)delegate { (void)delegate; }
- (id)presentationContextProvider { return 0; }
- (void)setPresentationContextProvider:(id)provider { (void)provider; }
- (void)performRequests {}
- (void)performRequestsWithOptions:(long)options { (void)options; }
- (void)cancel {}
@end
/* END_AUTHENTICATIONSERVICES_ASAUTHORIZATIONCONTROLLER */
