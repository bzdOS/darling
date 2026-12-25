/* uttype-probe.c - UTType answers from the declarations of the system, not nil.
 *
 * START_AI_HEADER
 * MODULE: tests/src/uttype-probe.c
 * PURPOSE: extension and MIME lookup, conformance, tags, dynamic types, identity and the UTType* and UTTagClass*
 *   constants of the UniformTypeIdentifiers behaviour, sent the way Chromium sends them.
 * INTERFACE: sh build-freebsd/guest-probe.sh uttype-probe 60
 *   UTTYPE <case> ok|BAD
 *   PROBE-OK uttype-probe: N cases
 *   PROBE-FAIL uttype-probe: F of N cases failed
 * PROBE-LINK: usr/lib/libobjc.A.dylib
 * PROBE-LINK: System/Library/Frameworks/UniformTypeIdentifiers.framework/Versions/A/UniformTypeIdentifiers
 * END_AI_HEADER */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void *Class;
typedef void *SEL;
typedef void *id;

extern Class objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern void objc_msgSend(void);
extern void *objc_autoreleasePoolPush(void);

#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define S(name) sel_registerName(name)
#define C(name) ((id)objc_getClass(name))

static int cases, failed;

static void check(const char *name, int ok)
{
	cases++;
	failed += !ok;
	printf("UTTYPE %s %s\n", name, ok ? "ok" : "BAD");
	fflush(stdout);
}

static id str(const char *s)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

static int reads(id string, const char *expected)
{
	const char *got = string ? SEND(const char *)(string, S("UTF8String")) : 0;
	return expected ? got && !strcmp(got, expected) : !got;
}

static id prop(id type, const char *name)
{
	return type ? SEND(id)(type, S(name)) : 0;
}

static int flag(id type, const char *name)
{
	return type && SEND(signed char)(type, S(name));
}

static int ask(id type, const char *name, id other)
{
	return type && SEND(signed char, id)(type, S(name), other);
}

static unsigned long count(id collection)
{
	return collection ? SEND(unsigned long)(collection, S("count")) : 0;
}

static int holds(id collection, id member)
{
	return collection && SEND(signed char, id)(collection, S("containsObject:"), member);
}

static id one(const char *factory, const char *name)
{
	return SEND(id, id)(C("UTType"), S(factory), str(name));
}

/* START_UTTYPE_PROBE */
int main(void)
{
	void *framework = dlopen("/System/Library/Frameworks/UniformTypeIdentifiers.framework/Versions/A/"
	    "UniformTypeIdentifiers", RTLD_NOW);
	char name[128];
	unsigned long i;

	/* the probe's own strings are Foundation's; a program which asks for types has it loaded */
	void *foundation = dlopen("/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation", RTLD_NOW);

	objc_autoreleasePoolPush();
	if (!foundation || !framework || !C("UTType")) {
		printf("PROBE-FAIL uttype-probe: no UTType: %s\n", framework ? "no class" : dlerror());
		return 1;
	}

	static const char *const constants[][2] = {
		{ "UTTypeItem", "public.item" }, { "UTTypeData", "public.data" }, { "UTTypeContent", "public.content" },
		{ "UTTypeText", "public.text" }, { "UTTypePlainText", "public.plain-text" },
		{ "UTTypeUTF8PlainText", "public.utf8-plain-text" }, { "UTTypeImage", "public.image" },
		{ "UTTypeJPEG", "public.jpeg" }, { "UTTypePNG", "public.png" }, { "UTTypeGIF", "com.compuserve.gif" },
		{ "UTTypeWebP", "org.webmproject.webp" }, { "UTTypePDF", "com.adobe.pdf" },
		{ "UTTypeSVG", "public.svg-image" }, { "UTTypeHTML", "public.html" },
		{ "UTTypeZIP", "public.zip-archive" }, { "UTTypeMovie", "public.movie" },
		{ "UTTypeAudio", "public.audio" }, { "UTTypeFolder", "public.folder" },
		{ "UTTypeFileURL", "public.file-url" }, { "UTTypeURL", "public.url" },
		{ "UTTypeInternetLocation", "com.apple.internet-location" },
		{ "UTTypeInternetShortcut", "com.microsoft.internet-shortcut" },
	};
	for (i = 0; i < sizeof constants / sizeof constants[0]; i++) {
		id *symbol = dlsym(framework, constants[i][0]);
		check(constants[i][0], symbol && reads(prop(*symbol, "identifier"), constants[i][1]));
	}

	/* a program passes these constants as the tag class, so their values are part of the answer */
	static const char *const classes[][2] = {
		{ "UTTagClassFilenameExtension", "public.filename-extension" },
		{ "UTTagClassMIMEType", "public.mime-type" },
	};
	for (i = 0; i < sizeof classes / sizeof classes[0]; i++) {
		id *symbol = dlsym(framework, classes[i][0]);
		check(classes[i][0], symbol && reads(*symbol, classes[i][1]));
	}

	/* filename extension -> identifier */
	static const char *const extensions[][2] = {
		{ "png", "public.png" }, { "PNG", "public.png" }, { "html", "public.html" }, { "htm", "public.html" },
		{ "jpg", "public.jpeg" }, { "jpeg", "public.jpeg" }, { "svg", "public.svg-image" },
		{ "txt", "public.plain-text" }, { "pdf", "com.adobe.pdf" }, { "zip", "public.zip-archive" },
		{ "webloc", "com.apple.web-internet-location" }, { "url", "com.microsoft.internet-shortcut" },
		{ "csv", "public.comma-separated-values-text" }, { "json", "public.json" }, { "mp4", "public.mpeg-4" },
		{ "webp", "org.webmproject.webp" },
	};
	for (i = 0; i < sizeof extensions / sizeof extensions[0]; i++) {
		id type = one("typeWithFilenameExtension:", extensions[i][0]);
		snprintf(name, sizeof name, "extension-%s", extensions[i][0]);
		check(name, reads(prop(type, "identifier"), extensions[i][1]) && !flag(type, "isDynamic"));
	}

	/* MIME type -> identifier -> preferred MIME type and extension */
	static const char *const mimes[][3] = {
		{ "image/png", "public.png", "png" }, { "IMAGE/PNG", "public.png", "png" },
		{ "text/html", "public.html", "html" }, { "image/jpeg", "public.jpeg", "jpeg" },
		{ "image/svg+xml", "public.svg-image", "svg" }, { "text/plain", "public.plain-text", "txt" },
		{ "application/pdf", "com.adobe.pdf", "pdf" }, { "application/zip", "public.zip-archive", "zip" },
		{ "video/mp4", "public.mpeg-4", "mp4" }, { "image/webp", "org.webmproject.webp", "webp" },
		{ "text/csv", "public.comma-separated-values-text", "csv" },
		{ "application/json", "public.json", "json" },
	};
	for (i = 0; i < sizeof mimes / sizeof mimes[0]; i++) {
		id type = one("typeWithMIMEType:", mimes[i][0]);
		snprintf(name, sizeof name, "mime-%s", mimes[i][0]);
		check(name, reads(prop(type, "identifier"), mimes[i][1]) &&
		    reads(prop(type, "preferredFilenameExtension"), mimes[i][2]));
	}

	id png = one("typeWithFilenameExtension:", "png");
	id image = one("typeWithIdentifier:", "public.image");
	id item = one("typeWithIdentifier:", "public.item");
	id data = one("typeWithIdentifier:", "public.data");
	id html = one("typeWithFilenameExtension:", "html");
	id text = one("typeWithIdentifier:", "public.text");

	check("png-conforms", ask(png, "conformsToType:", image) && ask(png, "conformsToType:", data) &&
	    ask(png, "conformsToType:", item) && !ask(png, "conformsToType:", text));
	check("html-conforms-text", ask(html, "conformsToType:", text));
	check("webloc-is-internet-location", ask(one("typeWithFilenameExtension:", "webloc"), "conformsToType:",
	    one("typeWithIdentifier:", "com.apple.internet-location")));
	check("subtype", ask(png, "isSubtypeOfType:", image) && !ask(png, "isSubtypeOfType:", png) &&
	    ask(image, "isSupertypeOfType:", png));
	check("supertypes", holds(prop(png, "supertypes"), image) && holds(prop(png, "supertypes"), data) &&
	    !holds(prop(png, "supertypes"), png));
	check("description", SEND(unsigned long)(prop(png, "localizedDescription"), S("length")) > 0);

	/* the save and open panel filters of Chromium: the types of a MIME type, then every extension of each */
	{
		id types = SEND(id, id, id, id)(C("UTType"), S("typesWithTag:tagClass:conformingToType:"),
		    str("image/jpeg"), str("public.mime-type"), 0);
		id type = count(types) ? SEND(id, unsigned long)(types, S("objectAtIndex:"), 0) : 0;
		id tags = prop(type, "tags");
		id all = tags ? SEND(id, id)(tags, S("objectForKey:"), str("public.filename-extension")) : 0;
		check("tags", holds(all, str("jpg")) && holds(all, str("jpeg")));
	}

	/* what no declaration names is a dynamic type, never nil */
	{
		id unknown = one("typeWithFilenameExtension:", "Zzq42");
		id again = one("typeWithFilenameExtension:", "zzq42");
		id identifier = prop(unknown, "identifier");
		const char *s = identifier ? SEND(const char *)(identifier, S("UTF8String")) : 0;
		check("dynamic-extension", flag(unknown, "isDynamic") && !flag(unknown, "isDeclared") && s &&
		    !strncmp(s, "dyn.", 4) && reads(prop(unknown, "preferredFilenameExtension"), "zzq42") &&
		    reads(prop(unknown, "preferredMIMEType"), 0) && ask(unknown, "conformsToType:", data));
		check("dynamic-equal", ask(unknown, "isEqual:", again) &&
		    SEND(unsigned long)(unknown, S("hash")) == SEND(unsigned long)(again, S("hash")));
		check("dynamic-by-identifier", s && ask(unknown, "isEqual:", one("typeWithIdentifier:", s)));
		id mime = one("typeWithMIMEType:", "application/x-zzq42");
		check("dynamic-mime", flag(mime, "isDynamic") && reads(prop(mime, "preferredFilenameExtension"), 0) &&
		    reads(prop(mime, "preferredMIMEType"), "application/x-zzq42"));
	}
	check("unknown-identifier", !one("typeWithIdentifier:", "com.example.none"));
	{
		id imported = one("importedTypeWithIdentifier:", "com.example.none");
		check("imported-identifier", reads(prop(imported, "identifier"), "com.example.none") &&
		    !flag(imported, "isDynamic") && !flag(imported, "isDeclared"));
	}

	{
		id dictionary = SEND(id, id, id)(C("NSDictionary"), S("dictionaryWithObject:forKey:"), str("v"), png);
		id key = one("typeWithMIMEType:", "image/png");
		check("dictionary-key", reads(SEND(id, id)(dictionary, S("objectForKey:"), key), "v"));
	}

	/* a supertype narrows the answer: the declared type under it, else a dynamic one under it */
	{
		id svg = SEND(id, id, id)(C("UTType"), S("typeWithFilenameExtension:conformingToType:"),
		    str("svg"), image);
		id txt = SEND(id, id, id)(C("UTType"), S("typeWithFilenameExtension:conformingToType:"),
		    str("txt"), image);
		check("supertype-keeps-declared", reads(prop(svg, "identifier"), "public.svg-image"));
		check("supertype-makes-dynamic", flag(txt, "isDynamic") && ask(txt, "conformsToType:", image));
	}
	check("empty-extension", !one("typeWithFilenameExtension:", ""));
	/* any other tag has a type, so a program may use its identifier without asking first */
	{
		id odd = one("typeWithMIMEType:", "image/x-zzq42,q=1");
		check("tag-with-comma", flag(odd, "isDynamic") && prop(odd, "identifier") &&
		    reads(prop(odd, "preferredMIMEType"), "image/x-zzq42,q=1"));
	}

	/* a copy is owned by its taker; releasing copies must not free the shared type */
	for (i = 0; i < 8; i++)
		SEND(void)(SEND(id)(png, S("copy")), S("release"));
	check("copy-release", reads(prop(one("typeWithFilenameExtension:", "png"), "identifier"), "public.png"));

	if (failed)
		printf("PROBE-FAIL uttype-probe: %d of %d cases failed\n", failed, cases);
	else
		printf("PROBE-OK uttype-probe: %d cases\n", cases);
	fflush(stdout);
	return failed != 0;
}
/* END_UTTYPE_PROBE */
