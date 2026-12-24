// host test of Process::sharedMemoryBytes: the function and the reader of the vm map are cut out of process.cpp by run.sh
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <libutil.h>
#include <unistd.h>
#include <fcntl.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <vector>
namespace DarlingServer { struct Process { pid_t _pid; bool isDead() const { return false; } size_t sharedMemoryBytes(uintptr_t address, size_t length, uint64_t offset) const; }; }
struct Sink { template<class T> Sink& operator<<(const T&) { return *this; } };
static struct { Sink s; Sink& warning() { return s; } int endLog = 0; } processLog;
