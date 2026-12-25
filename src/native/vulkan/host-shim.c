/* Host test build only: the elfcalls the bridge asks for, over this system's own dynamic loader. */
#include <dlfcn.h>
#include <elfcalls.h>

static void* open_lazy(const char* name) { return dlopen(name, RTLD_LAZY); }
static void* symbol(void* library, const char* name) { return dlsym(library, name); }
static struct elf_calls calls = { .dlopen = open_lazy, .dlsym = symbol, .dlerror = dlerror };
struct elf_calls* _elfcalls = &calls;
