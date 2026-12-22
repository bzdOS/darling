// Placeholder URL loading classes for Foundation.
// macOS binaries (chrome_crashpad_handler) bind these classes to Foundation at load time;
// without them dyld aborts the process ("Symbol not found: _OBJC_CLASS_$_NSMutableURLRequest").
// The real implementations live in src/external/cfnetwork, which is not built on FreeBSD yet.
// Here the classes only exist: creating a request works, any network operation returns nil.
// Compiled without ARC.
#import <objc/NSObject.h>
#import <Foundation/NSDictionary.h>

@class NSURL, NSString, NSData;

// START_URL_REQUEST
// _properties: what +[NSURLProtocol setProperty:forKey:inRequest:] stored; code tells its own requests
// apart by it, so it stays on the request and goes with its copies.
@interface NSURLRequest : NSObject { @protected NSURL *_url; NSMutableDictionary *_properties; }
@end
@interface NSMutableURLRequest : NSURLRequest
@end
@implementation NSURLRequest
+ (instancetype)requestWithURL:(NSURL *)url { return [[[self alloc] initWithURL:url] autorelease]; }
- (instancetype)initWithURL:(NSURL *)url { if ((self = [self init])) _url = [url retain]; return self; }
- (void)dealloc { [_url release]; [_properties release]; [super dealloc]; }
- (id)_copyAs:(Class)kind {
	NSURLRequest *r = [[kind alloc] initWithURL:_url];
	r->_properties = [_properties mutableCopy];
	return r;
}
- (id)copyWithZone:(NSZone *)z { (void)z; return [self _copyAs:[NSURLRequest class]]; }
- (id)mutableCopyWithZone:(NSZone *)z { (void)z; return [self _copyAs:[NSMutableURLRequest class]]; }
- (id)_protocolPropertyForKey:(NSString *)k { return [[[_properties objectForKey:k] retain] autorelease]; }
- (void)_setProtocolProperty:(id)v forKey:(NSString *)k {
	if (!k) return;
	if (!v) { [_properties removeObjectForKey:k]; return; }
	if (!_properties) _properties = [[NSMutableDictionary alloc] init];
	[_properties setObject:v forKey:k];
}
- (NSURL *)URL { return _url; }
- (NSString *)HTTPMethod { return nil; }
- (NSData *)HTTPBody { return nil; }
- (NSDictionary *)allHTTPHeaderFields { return nil; }
@end

@implementation NSMutableURLRequest
- (void)setURL:(NSURL *)url { [url retain]; [_url release]; _url = url; }
- (void)setHTTPMethod:(NSString *)m { (void)m; }
- (void)setHTTPBody:(NSData *)b { (void)b; }
- (void)setHTTPBodyStream:(id)s { (void)s; }
- (void)setValue:(NSString *)v forHTTPHeaderField:(NSString *)f { (void)v; (void)f; }
- (void)addValue:(NSString *)v forHTTPHeaderField:(NSString *)f { (void)v; (void)f; }
- (void)setTimeoutInterval:(double)t { (void)t; }
- (void)setCachePolicy:(unsigned long)p { (void)p; }
@end
// END_URL_REQUEST

@interface NSURLResponse : NSObject
@end
@implementation NSURLResponse
@end

@interface NSHTTPURLResponse : NSURLResponse
@end
@implementation NSHTTPURLResponse
- (long)statusCode { return 0; }
@end

@interface NSURLSessionConfiguration : NSObject
@end
@implementation NSURLSessionConfiguration
+ (NSURLSessionConfiguration *)defaultSessionConfiguration { return [[self alloc] init]; }
+ (NSURLSessionConfiguration *)ephemeralSessionConfiguration { return [[self alloc] init]; }
@end

@interface NSURLSession : NSObject
@end
@implementation NSURLSession
+ (NSURLSession *)sharedSession { return nil; }
+ (NSURLSession *)sessionWithConfiguration:(id)c { (void)c; return nil; }
+ (NSURLSession *)sessionWithConfiguration:(id)c delegate:(id)d delegateQueue:(id)q { (void)c; (void)d; (void)q; return nil; }
@end

// START_NSURLPROTOCOL
// Applications subclass NSURLProtocol and register the subclass, so it has to be a class with a
// superclass: a subclass of a stand-in root class cannot be instantiated. Nothing loads URLs here,
// so a registered class is never consulted. An instance holds a copy of its request and retains the
// cached response and the client until it is deallocated.
@interface NSURLProtocol : NSObject { NSURLRequest *_request; id _cachedResponse; id _client; }
@end
@implementation NSURLProtocol
+ (BOOL)registerClass:(Class)c { return [c isSubclassOfClass:self]; }
+ (void)unregisterClass:(Class)c { (void)c; }
+ (id)propertyForKey:(NSString *)k inRequest:(NSURLRequest *)r { return [r _protocolPropertyForKey:k]; }
+ (void)setProperty:(id)v forKey:(NSString *)k inRequest:(NSMutableURLRequest *)r {
	[(NSURLRequest *)r _setProtocolProperty:v forKey:k];
}
+ (void)removePropertyForKey:(NSString *)k inRequest:(NSMutableURLRequest *)r {
	[(NSURLRequest *)r _setProtocolProperty:nil forKey:k];
}
- (instancetype)initWithRequest:(NSURLRequest *)r cachedResponse:(id)c client:(id)cl {
	if ((self = [self init])) { _request = [r copy]; _cachedResponse = [c retain]; _client = [cl retain]; }
	return self;
}
- (void)dealloc { [_request release]; [_cachedResponse release]; [_client release]; [super dealloc]; }
- (NSURLRequest *)request { return _request; }
- (id)cachedResponse { return _cachedResponse; }
- (id)client { return _client; }
@end
// END_NSURLPROTOCOL
