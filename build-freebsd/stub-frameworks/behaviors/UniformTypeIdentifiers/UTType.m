/* UniformTypeIdentifiers behaviour: UTType and the UTType* constants.
 *
 * Contract: a declared type is one instance which lives as long as the process, one per row of uti-table.h (generated
 * from the declarations of CoreServices); a type which is not declared is a new instance, dynamic when it was made
 * for a tag. Nothing shared changes after it was published, so every message may come from any thread. There is no
 * LaunchServices database in the guest to ask. Hand written: gen-objc-class-stubs.py leaves the class alone. */
#include "../../root-class-methods.h"
#include "uti-table.h"

/* START_UNIFORMTYPEIDENTIFIERS_UTTYPE */
extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern id objc_msgSend(id self, SEL op, ...);
extern id class_createInstance(Class cls, unsigned long extraBytes);
extern id object_dispose(id object);
/* CoreFoundation, which this image links: Foundation may not be in the process */
extern id CFStringCreateWithCString(const void *allocator, const char *s, unsigned int encoding);
extern unsigned char CFStringGetCString(id string, char *to, long size, unsigned int encoding);
#define UTF8 0x08000100u
extern void free(void *block);
extern char *strdup(const char *s);
extern char *strchr(const char *s, int c);
extern unsigned long strlen(const char *s);
extern int strcmp(const char *a, const char *b);
extern int strncmp(const char *a, const char *b, unsigned long n);
extern void *memcpy(void *to, const void *from, unsigned long n);
extern int snprintf(char *to, unsigned long size, const char *format, ...);

#define SEND(ret, ...) ((ret (*)(id, SEL, ##__VA_ARGS__))objc_msgSend)
#define NEW(cls, factory) SEND(id)((id)objc_getClass(cls), sel_registerName(factory))

#define TAG_EXTENSION "public.filename-extension"
#define TAG_MIME "public.mime-type"
#define ANY_DATA "public.data"
/* a tag or an identifier longer than this is not one */
#define NAME_MAX_LENGTH 256
/* the declarations are far shallower; this only bounds a cycle among them */
#define CONFORMANCE_DEPTH 16

@interface NSObject (UTTypeRoot)
+ (id)class;
- (id)retain;
- (void)release;
- (id)autorelease;
- (void)dealloc;
- (BOOL)isKindOfClass:(Class)cls;
@end

@interface UTType : NSObject {
@private
	const struct uti_row *_row; /* 0 for a type which is not declared */
	char *_name;                /* the identifier of such a type */
}
- (id)identifier;
+ (id)importedTypeWithIdentifier:(id)identifier;
@end

static id string_of(const char *s)
{
	return s ? SEND(id)(CFStringCreateWithCString(0, s, UTF8), sel_registerName("autorelease")) : 0;
}

static void fold_case(char *s)
{
	for (; *s; s++)
		if (*s >= 'A' && *s <= 'Z')
			*s += 'a' - 'A';
}

/* copies the characters of a string which can be a tag or an identifier; 0 for what cannot be one */
static int take_string(char *to, id string)
{
	return string && CFStringGetCString(string, to, NAME_MAX_LENGTH, UTF8) && *to;
}

/* the next item of a comma separated list; an item too long to be a name is passed over */
static int next_item(const char **rest, char *item)
{
	while (**rest) {
		const char *from = *rest, *comma = strchr(from, ',');
		unsigned long length = comma ? (unsigned long)(comma - from) : strlen(from);

		*rest = from + length + (comma != 0);
		if (length && length < NAME_MAX_LENGTH) {
			memcpy(item, from, length);
			item[length] = 0;
			return 1;
		}
	}
	return 0;
}

static int has_tag(const char *list, const char *lowered)
{
	char item[NAME_MAX_LENGTH];

	while (next_item(&list, item)) {
		fold_case(item);
		if (!strcmp(item, lowered))
			return 1;
	}
	return 0;
}

static const struct uti_row *declared_row(const char *identifier)
{
	int i;

	if (identifier)
		for (i = 0; i < UTI_ROWS; i++)
			if (!strcmp(uti_rows[i].identifier, identifier))
				return &uti_rows[i];
	return 0;
}

/* a dynamic identifier holds what the type was made of: dyn.<e|m>.<supertype>/<tag> */
static int read_dynamic(const char *identifier, char *kind, char *parent, const char **tag)
{
	const char *from, *slash;

	if (strncmp(identifier, "dyn.", 4) || (identifier[4] != 'e' && identifier[4] != 'm') || identifier[5] != '.')
		return 0;
	from = identifier + 6;
	slash = strchr(from, '/');
	if (!slash || slash == from || slash - from >= NAME_MAX_LENGTH || !slash[1])
		return 0;
	*kind = identifier[4];
	memcpy(parent, from, slash - from);
	parent[slash - from] = 0;
	*tag = slash + 1;
	return 1;
}

/* the comma separated supertypes of an identifier: those of its row, or the one a dynamic type was made under */
static const char *parents_of(const char *identifier, char *buffer)
{
	const struct uti_row *row = declared_row(identifier);
	const char *tag;
	char kind;

	if (row)
		return row->conforms;
	return read_dynamic(identifier, &kind, buffer, &tag) ? buffer : "";
}

static int conforms(const char *identifier, const char *target, int depth)
{
	char buffer[NAME_MAX_LENGTH], item[NAME_MAX_LENGTH];
	const char *list;

	if (!strcmp(identifier, target))
		return 1;
	if (depth < CONFORMANCE_DEPTH)
		for (list = parents_of(identifier, buffer); next_item(&list, item);)
			if (conforms(item, target, depth + 1))
				return 1;
	return 0;
}

@implementation UTType

/* C functions written inside the class may reach its ivars */
static const char *name_of(const UTType *type)
{
	return type->_row ? type->_row->identifier : type->_name ? type->_name : "";
}

static id declared_types[UTI_ROWS];

static id declared_type(const struct uti_row *row)
{
	int i;

	if (!row)
		return 0;
	i = (int)(row - uti_rows);
	if (!declared_types[i]) {
		UTType *made = class_createInstance([UTType class], 0);

		made->_row = row;
		if (!__sync_bool_compare_and_swap(&declared_types[i], (id)0, (id)made))
			object_dispose(made);
	}
	return declared_types[i];
}

/* the declared type of an identifier, else a new autoreleased one which carries it */
static id type_carrying(const char *identifier)
{
	const struct uti_row *row = declared_row(identifier);
	UTType *made;

	if (row)
		return declared_type(row);
	made = class_createInstance([UTType class], 0);
	made->_name = strdup(identifier);
	return [made autorelease];
}

/* the declared types which carry the tag and conform to parent, the preferred one first; if there is none, a dynamic
 * one. 0 for an empty or overlong tag and for an unknown tag class. */
static id types_for(id tag, id tagClass, id parent)
{
	char cls[NAME_MAX_LENGTH], lowered[NAME_MAX_LENGTH], dynamic[2 * NAME_MAX_LENGTH + 8];
	const char *above = parent ? name_of((const UTType *)parent) : ANY_DATA;
	int i, mime;
	id array;

	if (!take_string(cls, tagClass) || (strcmp(cls, TAG_EXTENSION) && strcmp(cls, TAG_MIME)) ||
	    !take_string(lowered, tag) || strlen(above) >= NAME_MAX_LENGTH)
		return 0;
	mime = !strcmp(cls, TAG_MIME);
	fold_case(lowered);
	array = NEW("NSMutableArray", "array");
	for (i = 0; i < UTI_ROWS; i++)
		if (has_tag(mime ? uti_rows[i].mimes : uti_rows[i].extensions, lowered) &&
		    (!parent || conforms(uti_rows[i].identifier, above, 0)))
			SEND(void, id)(array, sel_registerName("addObject:"), declared_type(&uti_rows[i]));
	if (!SEND(unsigned long)(array, sel_registerName("count"))) {
		snprintf(dynamic, sizeof dynamic, "dyn.%c.%s/%s", mime ? 'm' : 'e', above, lowered);
		SEND(void, id)(array, sel_registerName("addObject:"), type_carrying(dynamic));
	}
	return array;
}

static id first_type(id array)
{
	return array ? SEND(id, unsigned long)(array, sel_registerName("objectAtIndex:"), 0) : 0;
}

/* "of any data" is what the convenience factories ask for */
static id type_for_data(id tag, const char *tagClass, id parent)
{
	return first_type(types_for(tag, string_of(tagClass),
	    parent ? parent : declared_type(declared_row(ANY_DATA))));
}

static void add_above(const char *identifier, id set, int depth)
{
	char buffer[NAME_MAX_LENGTH], item[NAME_MAX_LENGTH];
	const char *list;

	if (depth >= CONFORMANCE_DEPTH)
		return;
	for (list = parents_of(identifier, buffer); next_item(&list, item);) {
		const struct uti_row *row = declared_row(item);

		if (row)
			SEND(void, id)(set, sel_registerName("addObject:"), declared_type(row));
		add_above(item, set, depth + 1);
	}
}

/* the tags of one class: of the row, or the one a dynamic type was made for */
static const char *tags_of(const UTType *type, int mime)
{
	char kind, parent[NAME_MAX_LENGTH];
	const char *tag;

	if (type->_row)
		return mime ? type->_row->mimes : type->_row->extensions;
	if (read_dynamic(name_of(type), &kind, parent, &tag) && kind == (mime ? 'm' : 'e'))
		return tag;
	return "";
}

/* the next tag of a type: a row holds a list, a dynamic type the one tag it was made for, which may hold a comma */
static int next_tag(const UTType *type, const char **rest, char *item)
{
	if (type->_row)
		return next_item(rest, item);
	if (!**rest)
		return 0;
	snprintf(item, NAME_MAX_LENGTH, "%s", *rest);
	*rest += strlen(*rest);
	return 1;
}

+ (id)typeWithIdentifier:(id)identifier
{
	char name[NAME_MAX_LENGTH], parent[NAME_MAX_LENGTH], kind;
	const char *tag;

	if (!take_string(name, identifier))
		return 0;
	if (!declared_row(name) && !read_dynamic(name, &kind, parent, &tag))
		return 0;
	return type_carrying(name);
}

+ (id)importedTypeWithIdentifier:(id)identifier
{
	char name[NAME_MAX_LENGTH];

	return take_string(name, identifier) ? type_carrying(name) : 0;
}

+ (id)exportedTypeWithIdentifier:(id)identifier
{
	return [self importedTypeWithIdentifier:identifier];
}

+ (id)typeWithFilenameExtension:(id)extension
{
	return type_for_data(extension, TAG_EXTENSION, 0);
}

+ (id)typeWithFilenameExtension:(id)extension conformingToType:(id)supertype
{
	return type_for_data(extension, TAG_EXTENSION, supertype);
}

+ (id)typeWithMIMEType:(id)mime
{
	return type_for_data(mime, TAG_MIME, 0);
}

+ (id)typeWithMIMEType:(id)mime conformingToType:(id)supertype
{
	return type_for_data(mime, TAG_MIME, supertype);
}

+ (id)typeWithTag:(id)tag tagClass:(id)tagClass conformingToType:(id)supertype
{
	return first_type(types_for(tag, tagClass, supertype));
}

+ (id)typesWithTag:(id)tag tagClass:(id)tagClass conformingToType:(id)supertype
{
	id types = types_for(tag, tagClass, supertype);

	return types ? types : NEW("NSMutableArray", "array");
}

- (id)identifier
{
	return string_of(name_of(self));
}

- (id)description
{
	return [self identifier];
}

- (id)preferredFilenameExtension
{
	const char *list = tags_of(self, 0);
	char item[NAME_MAX_LENGTH];

	return next_tag(self, &list, item) ? string_of(item) : 0;
}

- (id)preferredMIMEType
{
	const char *list = tags_of(self, 1);
	char item[NAME_MAX_LENGTH];

	return next_tag(self, &list, item) ? string_of(item) : 0;
}

- (id)localizedDescription
{
	return _row ? string_of(_row->description) : 0;
}

/* a dictionary of the tag class to the array of its tags, the preferred one first */
- (id)tags
{
	id tags = NEW("NSMutableDictionary", "dictionary");
	int mime;

	for (mime = 0; mime < 2; mime++) {
		const char *list = tags_of(self, mime);
		id array = NEW("NSMutableArray", "array");
		char item[NAME_MAX_LENGTH];

		while (next_tag(self, &list, item))
			SEND(void, id)(array, sel_registerName("addObject:"), string_of(item));
		if (SEND(unsigned long)(array, sel_registerName("count")))
			SEND(void, id, id)(tags, sel_registerName("setObject:forKey:"), array,
			    string_of(mime ? TAG_MIME : TAG_EXTENSION));
	}
	return tags;
}

/* every declared type above this one */
- (id)supertypes
{
	id set = NEW("NSMutableSet", "set");

	add_above(name_of(self), set, 0);
	return set;
}

- (BOOL)isDynamic
{
	return !_row && !strncmp(name_of(self), "dyn.", 4);
}

- (BOOL)dynamic
{
	return [self isDynamic];
}

- (BOOL)isDeclared
{
	return _row != 0;
}

- (BOOL)declared
{
	return [self isDeclared];
}

- (BOOL)isPublicType
{
	return !strncmp(name_of(self), "public.", 7);
}

- (BOOL)publicType
{
	return [self isPublicType];
}

- (BOOL)conformsToType:(UTType *)type
{
	return type && conforms(name_of(self), name_of(type), 0);
}

- (BOOL)isSubtypeOfType:(UTType *)type
{
	return type && strcmp(name_of(self), name_of(type)) && conforms(name_of(self), name_of(type), 0);
}

- (BOOL)isSupertypeOfType:(UTType *)type
{
	return type && strcmp(name_of(self), name_of(type)) && conforms(name_of(type), name_of(self), 0);
}

- (BOOL)isEqual:(id)other
{
	if (other == (id)self)
		return YES;
	return other && SEND(BOOL, Class)(other, sel_registerName("isKindOfClass:"), [UTType class]) &&
	    !strcmp(name_of(self), name_of((UTType *)other));
}

- (unsigned long)hash
{
	const char *s = name_of(self);
	unsigned long hash = 5381;

	while (*s)
		hash = hash * 33 + (unsigned char)*s++;
	return hash;
}

/* immutable, and a copy is owned by its caller */
- (id)copyWithZone:(void *)zone
{
	(void)zone;
	return [self retain];
}

+ (BOOL)supportsSecureCoding
{
	return YES;
}

- (void)encodeWithCoder:(id)coder
{
	SEND(void, id, id)(coder, sel_registerName("encodeObject:forKey:"), [self identifier], string_of("identifier"));
}

- (id)initWithCoder:(id)coder
{
	id identifier = SEND(id, Class, id)(coder, sel_registerName("decodeObjectOfClass:forKey:"),
	    objc_getClass("NSString"), string_of("identifier"));

	[self release];
	return [[UTType importedTypeWithIdentifier:identifier] retain];
}

- (void)dealloc
{
	free(_name);
	[super dealloc];
}
@end

id UTTypeItem, UTTypeData, UTTypeContent, UTTypeText, UTTypePlainText, UTTypeUTF8PlainText, UTTypeImage, UTTypeJPEG,
    UTTypePNG, UTTypeGIF, UTTypeWebP, UTTypePDF, UTTypeSVG, UTTypeHTML, UTTypeZIP, UTTypeMovie, UTTypeAudio,
    UTTypeFolder, UTTypeFileURL, UTTypeURL, UTTypeInternetLocation, UTTypeInternetShortcut;

__attribute__((constructor)) static void uti_constants(void)
{
	static const struct { id *constant; const char *identifier; } constants[] = {
		{ &UTTypeItem, "public.item" },
		{ &UTTypeData, ANY_DATA },
		{ &UTTypeContent, "public.content" },
		{ &UTTypeText, "public.text" },
		{ &UTTypePlainText, "public.plain-text" },
		{ &UTTypeUTF8PlainText, "public.utf8-plain-text" },
		{ &UTTypeImage, "public.image" },
		{ &UTTypeJPEG, "public.jpeg" },
		{ &UTTypePNG, "public.png" },
		{ &UTTypeGIF, "com.compuserve.gif" },
		{ &UTTypeWebP, "org.webmproject.webp" },
		{ &UTTypePDF, "com.adobe.pdf" },
		{ &UTTypeSVG, "public.svg-image" },
		{ &UTTypeHTML, "public.html" },
		{ &UTTypeZIP, "public.zip-archive" },
		{ &UTTypeMovie, "public.movie" },
		{ &UTTypeAudio, "public.audio" },
		{ &UTTypeFolder, "public.folder" },
		{ &UTTypeFileURL, "public.file-url" },
		{ &UTTypeURL, "public.url" },
		{ &UTTypeInternetLocation, "com.apple.internet-location" },
		{ &UTTypeInternetShortcut, "com.microsoft.internet-shortcut" },
	};
	unsigned long i;

	for (i = 0; i < sizeof constants / sizeof constants[0]; i++)
		*constants[i].constant = declared_type(declared_row(constants[i].identifier));
}
/* END_UNIFORMTYPEIDENTIFIERS_UTTYPE */
