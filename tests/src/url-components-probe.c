/* url-components-probe: a program takes a URL apart, changes a part and puts it together again. NSURLComponents and
 * NSURLQueryItem were classes with nothing in them, so the first message to one of them raised an exception.
 * The cases are the documented behaviour of the two classes: which characters each part keeps, a part that is not
 * there against a part that is empty, the query as pairs, and the values that are refused.
 *
 * START_AI_HEADER
 * MODULE: tests/src/url-components-probe.c
 * PURPOSE: NSURLComponents reads, changes and writes a URL by its parts; NSURLQueryItem holds one pair of a query.
 * INTERFACE: sh build-freebsd/guest-probe.sh url-components-probe 60
 *   URL-COMPONENTS <case> ok|FAIL (what was seen and what was wanted when they differ)
 *   PROBE-OK url-components-probe: N cases
 *   PROBE-FAIL url-components-probe: F of N cases failed
 * PROBE-TRUNK: every case that sends a message to one of the two classes ends in an exception and FAIL.
 * END_AI_HEADER */
#include <dlfcn.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FW "/System/Library/Frameworks/"

typedef void *id;
typedef void *SEL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
static void *(*pool_push)(void);
#define S(name) selector(name)
#define C(name) getClass(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;
static jmp_buf next;
/* what the last exception was; a case that wants one reads it */
static char exception_name[80];

static void die(const char *what)
{
	const char *why = dlerror();
	printf("PROBE-FAIL url-components-probe: %s: %s\n", what, why ? why : "");
	fflush(stdout);
	exit(1);
}

static void on_hang(int number)
{
	static const char text[] = "PROBE-FAIL timeout url-components-probe: a case did not end\n";
	write(1, text, sizeof(text) - 1);
	_exit(1);
}

static void *need(void *lib, const char *name)
{
	void *symbol = dlsym(lib, name);
	if (!symbol)
		die(name);
	return symbol;
}

static void res(const char *name, int ok, const char *note)
{
	printf("URL-COMPONENTS %s %s%s\n", name, ok ? "ok" : "FAIL", note);
	fflush(stdout);
	total++;
	if (!ok)
		failed++;
}

static const char *text(id string) { return string ? SEND(const char *)(string, S("UTF8String")) : 0; }

/* an exception with no handler ends the case and not the probe: the rest still has something to say */
static void raised(id exception)
{
	const char *name = text(SEND(id)(exception, S("name")));
	snprintf(exception_name, sizeof(exception_name), "%s", name ? name : "no name");
	longjmp(next, 1);
}
#define CASE(name, ok) do { exception_name[0] = 0; if (setjmp(next) == 0) res(name, ok, ""); \
	else { printf("URL-COMPONENTS raised %s\n", exception_name); res(name, 0, " (exception)"); } } while (0)
/* the case is right only when the expression raises NSInvalidArgumentException */
#define REFUSED(name, expression) do { exception_name[0] = 0; if (setjmp(next) == 0) { expression; \
	res(name, 0, " (accepted)"); } else res(name, strcmp(exception_name, "NSInvalidArgumentException") == 0, ""); } while (0)

static id string(const char *bytes) { return bytes ? SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), bytes) : 0; }

static int same(const char *what, id got, const char *want)
{
	const char *seen = text(got);
	if (seen ? want != 0 && strcmp(seen, want) == 0 : want == 0)
		return 1;
	printf("URL-COMPONENTS %s got=%s want=%s\n", what, seen ? seen : "(nil)", want ? want : "(nil)");
	return 0;
}

static id from(const char *bytes) { return SEND(id, id)(C("NSURLComponents"), S("componentsWithString:"), string(bytes)); }
static id empty(void) { return SEND(id)(SEND(id)(SEND(id)(C("NSURLComponents"), S("alloc")), S("init")), S("autorelease")); }
static id get(id object, const char *name) { return SEND(id)(object, S(name)); }
static void set(id object, const char *name, const char *value) { SEND(void, id)(object, S(name), string(value)); }
static int part(id object, const char *name, const char *want) { return same(name, get(object, name), want); }
static id number(long long value) { return SEND(id, long long)(C("NSNumber"), S("numberWithLongLong:"), value); }
static int equal(id one, id two) { return SEND(signed char, id)(one, S("isEqual:"), two); }
static unsigned long count(id array) { return SEND(unsigned long)(array, S("count")); }
static id at(id array, unsigned long index) { return SEND(id, unsigned long)(array, S("objectAtIndex:"), index); }

static int port_is(id object, long long want)
{
	id port = get(object, "port");
	if (want < 0 ? port == 0 : port != 0 && SEND(long long)(port, S("longLongValue")) == want)
		return 1;
	printf("URL-COMPONENTS port got=%s want=%lld\n", port ? text(get(port, "description")) : "(nil)", want);
	return 0;
}

static id item(const char *name, const char *value)
{
	return SEND(id, id, id)(C("NSURLQueryItem"), S("queryItemWithName:value:"), string(name), string(value));
}

static int pair(id object, const char *name, const char *value) { return part(object, "name", name) && part(object, "value", value); }

/* reading */

static int all_parts(void)
{
	id url = from("https://ann:pw@example.org:8443/a/b.html?x=1&y=2#top");
	return url && part(url, "scheme", "https") && part(url, "user", "ann") && part(url, "password", "pw") &&
	    part(url, "host", "example.org") && port_is(url, 8443) && part(url, "path", "/a/b.html") &&
	    part(url, "query", "x=1&y=2") && part(url, "fragment", "top");
}

static int written_as_read(void)
{
	static const char *const urls[] = {
		"https://ann:pw@example.org:8443/a/b.html?x=1&y=2#top", "http://example.org", "http://example.org/",
		"file:///Users/ann/a%20b.txt", "mailto:ann@example.org", "/only/a/path", "a/relative/path", "?q", "#f",
		"http://example.org/?", "http://example.org/#", "http://[::1]:80/x", "http://ann@example.org/",
		"http://example.org/%D0%B0",
	};
	int ok = 1;
	for (unsigned i = 0; i < sizeof(urls) / sizeof(urls[0]); i++)
		ok &= part(from(urls[i]), "string", urls[i]) &&
		    same("URL", get(get(from(urls[i]), "URL"), "absoluteString"), urls[i]);
	return ok;
}

static int absent_is_not_empty(void)
{
	id bare = from("http://example.org"), marks = from("http://example.org?#");
	return part(bare, "user", 0) && part(bare, "password", 0) && port_is(bare, -1) && part(bare, "path", "") &&
	    part(bare, "query", 0) && part(bare, "fragment", 0) && part(marks, "query", "") && part(marks, "fragment", "") &&
	    part(from("/a"), "scheme", 0) && part(from("/a"), "host", 0) && part(from("file:///a"), "host", "");
}

static int percent_is_decoded(void)
{
	id url = from("http://a%20b:p%40w@example.org/%D0%B0%2Fb?n=%26+c#%C3%A9");
	return part(url, "user", "a b") && part(url, "password", "p@w") && part(url, "path", "/\xD0\xB0/b") &&
	    part(url, "query", "n=&+c") && part(url, "fragment", "\xC3\xA9") && part(url, "percentEncodedUser", "a%20b") &&
	    part(url, "percentEncodedPassword", "p%40w") && part(url, "percentEncodedPath", "/%D0%B0%2Fb") &&
	    part(url, "percentEncodedQuery", "n=%26+c") && part(url, "percentEncodedFragment", "%C3%A9");
}

static int not_a_url(void)
{
	return !from("http://example.org/a b") && !from("http://example.org/%zz") && !from("http://example.org/%4") &&
	    !from("http://example.org:80a/") && !from("http://[::1/") && !from("http://example.org/\xD0\xB0");
}

static int port_missing(void)
{
	id url = from("http://example.org:/x");
	return url && port_is(url, -1) && part(url, "host", "example.org") && part(url, "path", "/x");
}

static int ip_literal(void)
{
	id url = from("http://[2001:db8::1]:8080/");
	return part(url, "host", "[2001:db8::1]") && port_is(url, 8080);
}

/* from an NSURL */

static int from_url(void)
{
	id base = SEND(id, id)(C("NSURL"), S("URLWithString:"), string("http://example.org/dir/one"));
	id relative = SEND(id, id, id)(C("NSURL"), S("URLWithString:relativeToURL:"), string("two?q=1"), base);
	id whole = SEND(id, id, signed char)(C("NSURLComponents"), S("componentsWithURL:resolvingAgainstBaseURL:"), relative, 1);
	id own = SEND(id, id, signed char)(C("NSURLComponents"), S("componentsWithURL:resolvingAgainstBaseURL:"), relative, 0);
	return part(whole, "string", "http://example.org/dir/two?q=1") && part(own, "string", "two?q=1") && part(own, "host", 0);
}

/* writing */

static int built_from_parts(void)
{
	id url = empty();
	set(url, "setScheme:", "https");
	set(url, "setHost:", "example.org");
	SEND(void, id)(url, S("setPort:"), number(8443));
	set(url, "setPath:", "/a b/\xD0\xB0");
	set(url, "setQuery:", "q=a b&r=#");
	set(url, "setFragment:", "x y");
	return part(url, "string", "https://example.org:8443/a%20b/%D0%B0?q=a%20b&r=%23#x%20y");
}

static int each_part_has_its_characters(void)
{
	id url = from("http://example.org/");
	set(url, "setUser:", "a:b@c");
	set(url, "setPassword:", "d:e/f");
	set(url, "setPath:", "/a?b#c;d:e");
	set(url, "setQuery:", "a/b?c=d");
	return part(url, "percentEncodedUser", "a%3Ab%40c") && part(url, "percentEncodedPassword", "d%3Ae%2Ff") &&
	    part(url, "percentEncodedPath", "/a%3Fb%23c%3Bd:e") && part(url, "percentEncodedQuery", "a/b?c=d") &&
	    part(url, "path", "/a?b#c;d:e");
}

static int a_part_taken_away(void)
{
	id url = from("https://ann:pw@example.org:8443/a?x#top");
	set(url, "setUser:", 0);
	set(url, "setPassword:", 0);
	SEND(void, id)(url, S("setPort:"), 0);
	set(url, "setQuery:", 0);
	set(url, "setFragment:", 0);
	set(url, "setPath:", 0);
	return part(url, "string", "https://example.org") && part(url, "path", "");
}

static int no_such_url(void)
{
	id host = from("http://example.org"), none = empty();
	set(host, "setPath:", "a/b");
	set(none, "setPath:", "//a/b");
	return part(host, "string", 0) && !get(host, "URL") && part(none, "string", 0) && !get(none, "URL");
}

static int encoded_part_is_kept(void)
{
	id url = from("http://example.org/");
	set(url, "setPercentEncodedPath:", "/a%2Fb");
	set(url, "setPercentEncodedQuery:", "a%26b=c");
	return part(url, "string", "http://example.org/a%2Fb?a%26b=c") && part(url, "path", "/a/b") && part(url, "query", "a&b=c");
}

/* the query as pairs */

static int items_read(void)
{
	id items = get(from("http://example.org/?a=1&b&c=&d=e%3Df%26g&h=i=j"), "queryItems");
	return items && count(items) == 5 && pair(at(items, 0), "a", "1") && pair(at(items, 1), "b", 0) &&
	    pair(at(items, 2), "c", "") && pair(at(items, 3), "d", "e=f&g") && pair(at(items, 4), "h", "i=j");
}

static int items_none_or_empty(void)
{
	id empty_query = get(from("http://example.org/?"), "queryItems");
	return !get(from("http://example.org/"), "queryItems") && empty_query && count(empty_query) == 0;
}

static int items_written(void)
{
	id url = from("http://example.org/"), items = SEND(id)(C("NSMutableArray"), S("array"));
	SEND(void, id)(items, S("addObject:"), item("a b", "1&2=3#4"));
	SEND(void, id)(items, S("addObject:"), item("c", 0));
	SEND(void, id)(items, S("addObject:"), item("d", ""));
	SEND(void, id)(items, S("addObject:"), item("\xD0\xB0", "1+1"));
	SEND(void, id)(url, S("setQueryItems:"), items);
	return part(url, "percentEncodedQuery", "a%20b=1%262%3D3%234&c&d=&%D0%B0=1+1") &&
	    equal(get(url, "queryItems"), items);
}

static int items_cleared(void)
{
	id url = from("http://example.org/?a=1");
	SEND(void, id)(url, S("setQueryItems:"), SEND(id)(C("NSArray"), S("array")));
	int ok = part(url, "string", "http://example.org/?");
	SEND(void, id)(url, S("setQueryItems:"), 0);
	return ok && part(url, "string", "http://example.org/");
}

/* objects */

static int copy_is_apart(void)
{
	id url = from("http://example.org:80/a"), copy = SEND(id)(SEND(id)(url, S("copy")), S("autorelease"));
	int ok = copy && copy != url && equal(copy, url) && SEND(unsigned long)(copy, S("hash")) == SEND(unsigned long)(url, S("hash"));
	set(copy, "setPath:", "/b");
	return ok && !equal(copy, url) && part(url, "string", "http://example.org:80/a") && part(copy, "string", "http://example.org:80/b");
}

static int equal_by_parts(void)
{
	id url = empty();
	set(url, "setScheme:", "http");
	set(url, "setHost:", "example.org");
	return equal(url, from("http://example.org")) && !equal(url, from("http://example.org?")) && !equal(url, from("http://example.com")) &&
	    !equal(url, string("http://example.org"));
}

static int item_equality(void)
{
	return equal(item("a", "1"), item("a", "1")) && equal(item("a", 0), item("a", 0)) && !equal(item("a", 0), item("a", "")) &&
	    !equal(item("a", "1"), item("b", "1")) &&
	    SEND(unsigned long)(item("a", "1"), S("hash")) == SEND(unsigned long)(item("a", "1"), S("hash"));
}

static int item_archived(void)
{
	id valued = item("a", "1"), bare = item("b", 0);
	id pack = SEND(id, id)(C("NSArray"), S("arrayWithObject:"), valued);
	pack = SEND(id, id)(pack, S("arrayByAddingObject:"), bare);
	id data = SEND(id, id)(C("NSKeyedArchiver"), S("archivedDataWithRootObject:"), pack);
	id back = SEND(id, id)(C("NSKeyedUnarchiver"), S("unarchiveObjectWithData:"), data);
	return back && equal(back, pack);
}

int main(void)
{
	signal(SIGALRM, on_hang);
	alarm(40);
	void *objc = dlopen("/usr/lib/libobjc.A.dylib", RTLD_NOW | RTLD_GLOBAL);
	void *foundation = dlopen(FW "Foundation.framework/Versions/C/Foundation", RTLD_NOW | RTLD_GLOBAL);
	if (!objc || !foundation)
		die("cannot load the frameworks");
	msg = need(objc, "objc_msgSend");
	getClass = need(objc, "objc_getClass");
	selector = need(objc, "sel_registerName");
	pool_push = need(objc, "objc_autoreleasePoolPush");
	void (*set_handler)(void (*)(id)) = need(foundation, "NSSetUncaughtExceptionHandler");
	pool_push();
	set_handler(raised);
	if (!C("NSURLComponents") || !C("NSURLQueryItem"))
		die("a class is missing");

	CASE("all-parts-are-read", all_parts());
	CASE("a-url-is-written-as-it-was-read", written_as_read());
	CASE("a-part-that-is-absent-is-not-an-empty-one", absent_is_not_empty());
	CASE("a-part-is-read-decoded-and-encoded", percent_is_decoded());
	CASE("a-string-that-is-no-url-gives-nil", not_a_url());
	CASE("a-port-with-no-digits-is-no-port", port_missing());
	CASE("an-ip-literal-keeps-its-brackets", ip_literal());
	CASE("a-url-is-read-with-and-without-its-base", from_url());
	CASE("a-url-is-built-from-parts", built_from_parts());
	CASE("each-part-encodes-its-own-characters", each_part_has_its_characters());
	CASE("a-part-is-taken-away", a_part_taken_away());
	CASE("parts-that-make-no-url-give-nil", no_such_url());
	CASE("an-encoded-part-is-kept-as-given", encoded_part_is_kept());
	CASE("query-items-are-read", items_read());
	CASE("no-query-is-not-an-empty-query", items_none_or_empty());
	CASE("query-items-are-written", items_written());
	CASE("query-items-are-cleared", items_cleared());
	CASE("a-copy-is-independent", copy_is_apart());
	CASE("components-are-equal-by-their-parts", equal_by_parts());
	CASE("an-item-is-equal-by-name-and-value", item_equality());
	CASE("an-item-survives-an-archive", item_archived());
	REFUSED("a-scheme-with-a-space-is-refused", set(empty(), "setScheme:", "ht tp"));
	REFUSED("a-scheme-that-starts-with-a-digit-is-refused", set(empty(), "setScheme:", "1http"));
	REFUSED("a-negative-port-is-refused", SEND(void, id)(empty(), S("setPort:"), number(-1)));
	REFUSED("a-broken-percent-is-refused", set(empty(), "setPercentEncodedPath:", "/%4"));
	REFUSED("a-character-of-another-part-is-refused", set(empty(), "setPercentEncodedQuery:", "a#b"));

	if (failed)
		printf("PROBE-FAIL url-components-probe: %d of %d cases failed\n", failed, total);
	else
		printf("PROBE-OK url-components-probe: %d cases\n", total);
	fflush(stdout);
	return failed != 0;
}
