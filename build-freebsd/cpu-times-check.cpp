// Host check of darlingserver's account of CPU time, built by cpu-times-check.sh out of the server's own code: the
// blocks between its anchors are compiled into a Process which has only what they use, over a model of a host which
// divides the time as FreeBSD does. In every answer user and system time add up to the time spent, and neither part is
// less than in an earlier answer, although the proportion of the host's clock ticks moves both ways.
#include <sys/types.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#if __has_include(<darlingserver/cpu-account.hpp>)
#include <darlingserver/cpu-account.hpp>
#endif

/* START_STAND_INS: the names of the host, so that the code of the server builds here as it stands */
#define kinfo_proc check_kinfo_proc
#define sysctl check_sysctl
#define kinfo_getproc check_kinfo_getproc
#ifndef CTL_KERN
#define CTL_KERN 1
#define KERN_PROC 14
#define KERN_PROC_PID 1
#define KERN_PROC_INC_THREAD 0x10
#endif
#ifndef FSCALE
#define FSCALE 2048
#endif
#ifndef SSTOP
#define SSLEEP 3
#define SSTOP 4
#define SZOMB 5
#define SWAIT 6
#define SLOCK 7
#endif

enum dtape_thread_state_t {
	dtape_thread_state_running,
	dtape_thread_state_stopped,
	dtape_thread_state_interruptible,
	dtape_thread_state_uninterruptible,
	dtape_thread_state_dead,
};

struct kinfo_proc {
	pid_t ki_tid;
	uint64_t ki_runtime;
	struct rusage ki_rusage;
	uint32_t ki_pctcpu;
	char ki_stat;
};

static int sysctl(const int* name, unsigned int namelen, void* out, size_t* size, const void* in, size_t insize);
static struct kinfo_proc* kinfo_getproc(pid_t pid);
/* END_STAND_INS */

namespace DarlingServer {
	class Process {
	public:
#include "types.inc"
		CPUUsage cpuUsage() const;
		std::optional<ThreadUsage> threadUsage(pid_t tid) const;
		bool isDead() const { return false; };
		pid_t _pid = 100;
	private:
#include "kept.inc"
	};
};

#include "usage.inc"

static uint64_t seed;

static uint64_t draw(uint64_t below) {
	seed ^= seed << 13;
	seed ^= seed >> 7;
	seed ^= seed << 17;
	return seed % below;
};

/* START_HOST_MODEL */
// How far the host is from standing still: by how much it may say less time than it has said before (the rate of its
// tick counter is corrected), and how long a thread may run before each reading.
static uint64_t wobble;
static uint64_t between;
// what the last reading of the process said of its time
static uint64_t wholeSaid;

// What the kernel holds of a thread or of a process: the time spent, the ticks of the statistics clock which caught it
// in user and in system mode, and what it last said of the two parts. FreeBSD's calcru1 divides the time in the
// proportion of the ticks and keeps each part from going back by itself.
struct Kept {
	uint64_t runtime = 0;
	uint64_t userTicks = 0;
	uint64_t systemTicks = 0;
	uint64_t saidUser = 0;
	uint64_t saidSystem = 0;
	uint64_t mostSaid = 0;

	void tell(struct kinfo_proc& out) {
		uint64_t ticks = userTicks + systemTicks;
		uint64_t user = ticks ? runtime * userTicks / ticks : 0;
		uint64_t system = ticks ? runtime * systemTicks / ticks : runtime;
		saidUser = std::max(saidUser, user);
		saidSystem = std::max(saidSystem, system);
		memset(&out, 0, sizeof(out));
		out.ki_runtime = runtime - (wobble ? std::min(draw(wobble + 1), runtime) : 0);
		mostSaid = std::max(mostSaid, out.ki_runtime);
		out.ki_rusage.ru_utime.tv_sec = saidUser / 1000000;
		out.ki_rusage.ru_utime.tv_usec = saidUser % 1000000;
		out.ki_rusage.ru_stime.tv_sec = saidSystem / 1000000;
		out.ki_rusage.ru_stime.tv_usec = saidSystem % 1000000;
		out.ki_stat = SSLEEP;
	};
};

static std::map<pid_t, Kept> hostThreads;
static Kept hostProcess;

static void run(pid_t tid, uint64_t time, uint64_t userTicks, uint64_t systemTicks) {
	for (Kept* kept: { &hostThreads[tid], &hostProcess }) {
		kept->runtime += time;
		kept->userTicks += userTicks;
		kept->systemTicks += systemTicks;
	}
};

// the threads go on running while the server reads them: something is spent before every reading
static void goOn() {
	if (!between) {
		return;
	}
	auto any = hostThreads.begin();
	std::advance(any, draw(hostThreads.size()));
	const uint64_t time = draw(between);
	const uint64_t userTicks = draw(2);
	const uint64_t systemTicks = draw(2);
	run(any->first, time, userTicks, systemTicks);
};

static int sysctl(const int* name, unsigned int, void* out, size_t* size, const void*, size_t) {
	size_t needed = hostThreads.size() * sizeof(struct kinfo_proc);
	if (name[2] != (KERN_PROC_PID | KERN_PROC_INC_THREAD) || *size < needed) {
		errno = ENOMEM;
		return -1;
	}
	goOn();
	struct kinfo_proc* entry = static_cast<struct kinfo_proc*>(out);
	for (auto& thread: hostThreads) {
		thread.second.tell(*entry);
		entry->ki_tid = thread.first;
		++entry;
	}
	*size = needed;
	return 0;
};

static struct kinfo_proc* kinfo_getproc(pid_t) {
	struct kinfo_proc* out = static_cast<struct kinfo_proc*>(malloc(sizeof(*out)));
	goOn();
	hostProcess.tell(*out);
	wholeSaid = out->ki_runtime;
	return out;
};
/* END_HOST_MODEL */

/* START_RULES */
struct Parts {
	uint64_t user = 0;
	uint64_t system = 0;
};

static unsigned long answers;
static std::map<std::string, unsigned long> broken;

static void fail(const char* rule, const char* who, uint64_t got, uint64_t wanted) {
	if (broken[rule]++ == 0) {
		printf("  first %s: %s got %llu, wanted %llu (answer %lu)\n", rule, who, (unsigned long long)got,
			(unsigned long long)wanted, answers);
	}
};

static void neverLess(const char* who, const Parts& now, Parts& before) {
	if (now.user < before.user) {
		fail("user-went-back", who, now.user, before.user);
	}
	if (now.system < before.system) {
		fail("system-went-back", who, now.system, before.system);
	}
	before = now;
};

struct Guest {
	DarlingServer::Process process;
	std::map<pid_t, Parts> threads;
	Parts total;
	Parts exited;

	// thread_info, and proc_pidinfo of a thread
	void askThread(pid_t tid) {
		auto usage = process.threadUsage(tid);
		++answers;
		if (!usage) {
			fail("no-answer", "thread", 0, 1);
			return;
		}
		const Parts now = { usage->userMicros, usage->systemMicros };
		if (now.user + now.system != hostThreads.at(tid).mostSaid) {
			fail("sum", "thread", now.user + now.system, hostThreads.at(tid).mostSaid);
		}
		neverLess("thread", now, threads[tid]);
	};

	// task_info; getrusage and proc_pidinfo are told live and exited together
	void askTask() {
		auto usage = process.cpuUsage();
		++answers;
		const Parts now = { usage.liveUserMicros + usage.exitedUserMicros, usage.liveSystemMicros + usage.exitedSystemMicros };
		// exactly the time spent while the host stands still
		if (now.user + now.system < wholeSaid) {
			fail("sum", "task", now.user + now.system, wholeSaid);
		}
		if (now.user + now.system > hostProcess.runtime + 64 * wobble) {
			fail("sum", "task", now.user + now.system, hostProcess.runtime);
		}
		neverLess("task", now, total);
		neverLess("exited", { usage.exitedUserMicros, usage.exitedSystemMicros }, exited);
		// the live part holds at least what was told of each thread which is still there
		Parts told;
		for (const auto& thread: threads) {
			if (hostThreads.count(thread.first)) {
				told.user += thread.second.user;
				told.system += thread.second.system;
			}
		}
		if (usage.liveUserMicros < told.user) {
			fail("live-below-threads", "user", usage.liveUserMicros, told.user);
		}
		if (usage.liveSystemMicros < told.system) {
			fail("live-below-threads", "system", usage.liveSystemMicros, told.system);
		}
	};
};
/* END_RULES */

static void work(pid_t tid) {
	// one draw at a time: compilers differ in the order in which they evaluate arguments
	const uint64_t time = 1 + draw(20000);
	const uint64_t userTicks = draw(3);
	const uint64_t systemTicks = draw(3);
	run(tid, time, userTicks, systemTicks);
};

static void forgetHost() {
	hostThreads.clear();
	hostProcess = Kept();
	wobble = 0;
	between = 0;
};

int main() {
	// one tick in user mode, then one in system mode: the proportion says half, after all of it was said to be user
	{
		Guest guest;
		forgetHost();
		run(1, 10000, 1, 0);
		guest.askThread(1);
		guest.askTask();
		run(1, 1000, 0, 1);
		guest.askThread(1);
		guest.askTask();
	}
	// the same about a thread which has exited: the ticks of the others move the proportion of what is left
	{
		Guest guest;
		forgetHost();
		run(1, 10000, 1, 0);
		run(2, 10000, 1, 0);
		guest.askTask();
		hostThreads.erase(2);
		guest.askTask();
		run(1, 1000, 0, 4);
		guest.askTask();
	}
	// threads which start, work, are asked about and leave in any order; in every second walk the host does not stand
	// still while it is read
	for (uint64_t walk = 1; walk <= 400; ++walk) {
		Guest guest;
		forgetHost();
		if (walk % 2 == 0) {
			wobble = 3;
			between = 5000;
		}
		seed = walk * 0x9e3779b97f4a7c15ULL;
		pid_t next = 1;
		work(next++);
		for (int step = 0; step < 400; ++step) {
			auto any = hostThreads.begin();
			std::advance(any, draw(hostThreads.size()));
			const pid_t tid = any->first;
			switch (draw(8)) {
				case 0:
					work(next++);
					break;
				case 1:
					if (hostThreads.size() > 1) {
						hostThreads.erase(tid);
					}
					break;
				case 2:
				case 3:
					guest.askThread(tid);
					break;
				case 4:
				case 5:
					guest.askTask();
					break;
				default:
					work(tid);
					break;
			}
		}
	}

	if (broken.empty()) {
		printf("CPU-TIMES-CHECK pass answers=%lu\n", answers);
		return 0;
	}
	printf("CPU-TIMES-CHECK FAIL answers=%lu", answers);
	for (const auto& rule: broken) {
		printf(" %s=%lu", rule.first.c_str(), rule.second);
	}
	printf("\n");
	return 1;
};
