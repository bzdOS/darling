/* CoreServices behaviour: relocatable memory (Handle) and MemError.
 *
 * Contract: a Handle is the address of the first field of its cell, which holds the address of the block. The cell never
 * moves, so a Handle stays good across SetHandleSize; the block may move. A NULL Handle is an answer, not a crash. */
#include "carbon-types.h"

struct cell {
	Ptr block; /* first: *handle is the block */
	Size size;
	SInt8 state;
};

enum { kHandleLocked = -128 };

struct carbon_errors *carbon_errors(void)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static pthread_key_t key;
	static int made;
	static struct carbon_errors shared; /* when there is no memory for a thread's own */
	struct carbon_errors *mine;

	pthread_mutex_lock(&lock);
	if (!made)
		made = pthread_key_create(&key, free) == 0;
	pthread_mutex_unlock(&lock);
	if (!made)
		return &shared;
	mine = pthread_getspecific(key);
	if (!mine) {
		mine = calloc(1, sizeof(*mine));
		if (!mine || pthread_setspecific(key, mine) != 0) {
			free(mine);
			return &shared;
		}
	}
	return mine;
}

static struct cell *cell_of(Handle handle)
{
	carbon_errors()->mem = handle ? noErr : nilHandleErr;
	return (struct cell *)handle;
}

OSErr MemError(void)
{
	return carbon_errors()->mem;
}

Handle NewEmptyHandle(void)
{
	struct cell *cell = calloc(1, sizeof(*cell));

	carbon_errors()->mem = cell ? noErr : memFullErr;
	return (Handle)cell;
}

static Handle new_handle(Size size)
{
	struct cell *cell;

	if (size < 0) {
		carbon_errors()->mem = memFullErr;
		return NULL;
	}
	cell = (struct cell *)NewEmptyHandle();
	if (!cell)
		return NULL;
	cell->block = calloc(1, size ? (usize)size : 1); /* a block of size 0 has an address too */
	cell->size = size;
	if (!cell->block) {
		free(cell);
		carbon_errors()->mem = memFullErr;
		return NULL;
	}
	return (Handle)cell;
}

Handle NewHandle(Size size)
{
	return new_handle(size);
}

Handle NewHandleClear(Size size)
{
	return new_handle(size);
}

void DisposeHandle(Handle handle)
{
	struct cell *cell = cell_of(handle);

	if (cell) {
		free(cell->block);
		free(cell);
	}
}

Size GetHandleSize(Handle handle)
{
	struct cell *cell = cell_of(handle);

	return cell && cell->block ? cell->size : 0;
}

void SetHandleSize(Handle handle, Size size)
{
	struct cell *cell = cell_of(handle);
	Ptr block;

	if (!cell)
		return;
	block = size < 0 ? NULL : realloc(cell->block, size ? (usize)size : 1);
	if (!block) {
		carbon_errors()->mem = memFullErr; /* the old block stays as it was */
		return;
	}
	if (size > cell->size)
		memset(block + cell->size, 0, (usize)(size - cell->size));
	cell->block = block;
	cell->size = size;
}

void HLock(Handle handle)
{
	struct cell *cell = cell_of(handle);

	if (cell)
		cell->state |= kHandleLocked;
}

void HUnlock(Handle handle)
{
	struct cell *cell = cell_of(handle);

	if (cell)
		cell->state &= ~kHandleLocked;
}

SInt8 HGetState(Handle handle)
{
	struct cell *cell = cell_of(handle);

	return cell ? cell->state : 0;
}

void HSetState(Handle handle, SInt8 state)
{
	struct cell *cell = cell_of(handle);

	if (cell)
		cell->state = state;
}

OSErr PtrToHand(const void *from, Handle *to, Size size)
{
	Handle made = new_handle(size);

	if (made && size)
		memcpy(*made, from, (usize)size);
	*to = made;
	return carbon_errors()->mem;
}

OSErr HandToHand(Handle *handle)
{
	struct cell *cell = cell_of(*handle);

	return cell ? PtrToHand(cell->block, handle, cell->block ? cell->size : 0) : nilHandleErr;
}
