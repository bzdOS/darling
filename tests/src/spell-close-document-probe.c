/* spell-close-document-probe: closing a spell document releases its per-tag ignored words, and closing a tag that has
 * no document is an absent-key no-op rather than a stop.
 *
 * START_AI_HEADER
 * MODULE: tests/src/spell-close-document-probe.c
 * PURPOSE: the closeSpellDocumentWithTag: behavior from the exact-stub census. The probe records an ignored word for a
 *   live document tag, closes that tag, and reads the ignored list again: the per-tag data must be gone, so the list is
 *   empty. It then closes tag 0 (no document) and re-closes the tag while another live tag holds an ignored word:
 *   absent keys must not stop the call or disturb live document data.
 *   The old NSUnimplementedMethod() body only logs and returns, leaving the per-tag data in place, so the post-close
 *   check is red on the unfixed code and green with the cocotron implementation.
 * INTERFACE: sh build-freebsd/guest-probe.sh spell-close-document-probe 60
 *   SPELL <case> ok|FAIL
 *   PROBE-OK spell-close-document-probe: N cases
 *   PROBE-FAIL spell-close-document-probe: F of N cases failed
 * The only link dependency is libSystem; AppKit and objc_msgSend are resolved at run time, and no display is needed.
 * END_AI_HEADER
 */
#include <dlfcn.h>
#include <stdio.h>

typedef void *id;
typedef void *SEL;

static void *msg;
static id (*getClass)(const char *);
static SEL (*selector)(const char *);
#define C(name) getClass(name)
#define S(name) selector(name)
#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))msg)

static int failed, total;

static void check(const char *name, int ok)
{
	total++;
	printf("SPELL %s %s\n", name, ok ? "ok" : "FAIL");
	fflush(stdout);
	if (!ok)
		failed++;
}

static id nsstr(const char *s)
{
	return SEND(id, const char *)(C("NSString"), S("stringWithUTF8String:"), s);
}

/* ignoredWordsInSpellDocumentWithTag: lazily creates empty data for an unknown tag, so after a close the answer is
 * empty; before the close it carries the word ignoreWord:inSpellDocumentWithTag: recorded. */
static unsigned long ignored_count(id checker, long tag)
{
	id words = SEND(id, long)(checker, S("ignoredWordsInSpellDocumentWithTag:"), tag);
	return words ? SEND(unsigned long)(words, S("count")) : 0;
}

int main(void)
{
	id checker;
	long tag, otherTag;

	if (!dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL)) {
		printf("PROBE-FAIL spell-close-document-probe: dlopen AppKit: %s\n", dlerror());
		return 1;
	}
	msg = dlsym(RTLD_DEFAULT, "objc_msgSend");
	getClass = (id (*)(const char *))dlsym(RTLD_DEFAULT, "objc_getClass");
	selector = (SEL (*)(const char *))dlsym(RTLD_DEFAULT, "sel_registerName");
	if (!msg || !getClass || !selector || !C("NSSpellChecker")) {
		printf("PROBE-FAIL spell-close-document-probe: runtime symbols or NSSpellChecker class\n");
		return 1;
	}
	SEND(id)(SEND(id)(C("NSAutoreleasePool"), S("alloc")), S("init"));

	checker = SEND(id)(C("NSSpellChecker"), S("sharedSpellChecker"));
	if (!checker) {
		printf("PROBE-FAIL spell-close-document-probe: sharedSpellChecker\n");
		return 1;
	}

	tag = SEND(long)(C("NSSpellChecker"), S("uniqueSpellDocumentTag"));

	/* green half: the implemented ignore/ignored accessors record and read a word on both old and new code */
	SEND(void, id, long)(checker, S("ignoreWord:inSpellDocumentWithTag:"), nsstr("probe-ignore-word"), tag);
	check("ignored-word-recorded-before-close", ignored_count(checker, tag) == 1);

	/* red half: closeSpellDocumentWithTag: must release the document data. The old log-only stub leaves the word,
	 * so this check fails on the unfixed code; with removeObjectForKey: the re-read list is empty. */
	SEND(void, long)(checker, S("closeSpellDocumentWithTag:"), tag);
	check("close-with-tag-releases-document", ignored_count(checker, tag) == 0);

	/* closing tag 0 (no document) and re-closing tag must not stop and must leave a live document intact */
	otherTag = SEND(long)(C("NSSpellChecker"), S("uniqueSpellDocumentTag"));
	SEND(void, id, long)(checker, S("ignoreWord:inSpellDocumentWithTag:"), nsstr("probe-other-word"), otherTag);
	SEND(void, long)(checker, S("closeSpellDocumentWithTag:"), 0L);
	SEND(void, long)(checker, S("closeSpellDocumentWithTag:"), tag);
	check("close-without-document-is-noop", ignored_count(checker, tag) == 0 &&
			ignored_count(checker, otherTag) == 1);

	if (failed) {
		printf("PROBE-FAIL spell-close-document-probe: %d of %d cases failed\n", failed, total);
		return 1;
	}
	printf("PROBE-OK spell-close-document-probe: %d cases\n", total);
	return 0;
}
