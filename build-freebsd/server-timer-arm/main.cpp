// Host test of the arm of darlingserver's host timer. The hook of server.cpp and the glue of duct-tape/src/timer.c are
// compiled as the sources have them (server-timer-arm-test.sh cuts them out), on the server's own timerfd. The queue
// behind them is a model of timer_call: a call asks for its deadline and then is queued, an expiry takes every call
// which is due and tells the head, a cancel only removes.
#include <sys/timerfd.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <map>
#include <mutex>
#include <system_error>
#include <vector>

namespace DarlingServer {
	struct Server {
#include "arm-state.inc"
		std::mutex _timerLock;
		int _timerFD = -1;
		static Server& sharedInstance();
	};
};

static DarlingServer::Server* server;

DarlingServer::Server& DarlingServer::Server::sharedInstance() {
	return *server;
}

#include "arm-hook.inc"

struct mpqueue_head {
	std::multimap<uint64_t, int> calls;
};
typedef struct mpqueue_head mpqueue_head_t;
static mpqueue_head_t timer_queue;

struct Hooks {
	void (*timer_arm)(uint64_t, bool);
};
static const Hooks hooks = { dtape_hook_timer_arm };
static const Hooks* const dtape_hooks = &hooks;

struct Call {
	uint64_t deadline;
	uint64_t served;
	bool cancelled;
};
static std::vector<Call> calls;

static uint64_t mach_absolute_time(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return now.tv_sec * 1000000000ull + now.tv_nsec;
}

static uint64_t timer_queue_expire(mpqueue_head_t* queue, uint64_t now) {
	auto& queued = queue->calls;
	while (!queued.empty() && queued.begin()->first <= now) {
		calls[queued.begin()->second].served = mach_absolute_time();
		queued.erase(queued.begin());
	}
	return queued.empty() ? UINT64_MAX : queued.begin()->first;
}

#include "timer-assign.inc"
#include "timer-fired.inc"
#include "timer-cancel.inc"

static const uint64_t NEVER = UINT64_MAX;
static const uint64_t MS = 1000000;
// a deadline which this long after its time is still queued is lost; a busy machine is late by far less
static const uint64_t PATIENCE = 5000 * MS;

static int failures;

static void expect(bool ok, const char* what) {
	if (!ok) {
		++failures;
		printf("  FAIL %s\n", what);
	}
}

static uint64_t after(uint64_t ms) {
	return mach_absolute_time() + ms * MS;
}

static void fresh(void) {
	// the server before it is left behind with its timer
	server = new DarlingServer::Server;
	server->_timerFD = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (server->_timerFD < 0) {
		perror("timerfd_create");
		exit(2);
	}
	timer_queue.calls.clear();
	calls.clear();
}

// timer_call_enter(): the arm first, the queue after it
static int enter(uint64_t deadline) {
	int id = calls.size();
	calls.push_back({ deadline, 0, false });
	timer_queue_assign(deadline)->calls.emplace(deadline, id);
	return id;
}

// timer_call_cancel()
static void cancel(int id) {
	auto range = timer_queue.calls.equal_range(calls[id].deadline);
	for (auto it = range.first; it != range.second; ++it) {
		if (it->second == id) {
			timer_queue.calls.erase(it);
			calls[id].cancelled = true;
			timer_queue_cancel(&timer_queue, calls[id].deadline, timer_queue.calls.empty() ? NEVER : timer_queue.calls.begin()->first);
			return;
		}
	}
}

static bool readable(int ms) {
	struct pollfd timer = { server->_timerFD, POLLIN, 0 };
	return poll(&timer, 1, ms) > 0;
}

// what the main loop of the server does with an expiry, if one comes within ms
static bool expiry(int ms) {
	uint64_t expirations;
	if (!readable(ms) || read(server->_timerFD, &expirations, sizeof(expirations)) != (ssize_t)sizeof(expirations)) {
		return false;
	}
	dtape_timer_fired();
	return true;
}

static bool served(int id) {
	while (!calls[id].served) {
		if (mach_absolute_time() > calls[id].deadline + PATIENCE) {
			return false;
		}
		expiry(5);
	}
	return true;
}

static void never_keeps_the_armed(void) {
	fresh();
	int first = enter(after(50));
	enter(NEVER);
	expect(served(first), "a call without a deadline took the armed deadline away");
	expect(!calls[first].served || calls[first].served >= calls[first].deadline, "served before its deadline");
}

static void never_after_cancel(void) {
	fresh();
	int first = enter(after(100));
	int second = enter(after(150));
	cancel(first);
	enter(NEVER);
	expect(served(second), "a call without a deadline took the deadline of a queued call away");
}

static void never_alone(void) {
	fresh();
	enter(NEVER);
	expect(!readable(100), "an expiry for a call without a deadline");
	expect(served(enter(after(30))), "nothing is armed after a call without a deadline");
}

static void earlier_takes_over(void) {
	fresh();
	int middle = enter(after(150));
	int soon = enter(after(40));
	expect(server->_currentTimerDeadline == calls[soon].deadline, "the earlier deadline did not take over");
	int last = enter(after(300));
	expect(server->_currentTimerDeadline == calls[soon].deadline, "the later deadline pushed the armed one back");
	for (int id : { soon, middle, last }) {
		expect(served(id) && calls[id].served >= calls[id].deadline, "a deadline was lost or served before its time");
	}
}

// a host timer which expires before the head is due: the expiry arms from the head again
static void early_expiry_arms_again(void) {
	fresh();
	int first = enter(after(150));
	dtape_hook_timer_arm(after(20), true);
	expect(served(first) && calls[first].served >= calls[first].deadline, "an early expiry left the head unarmed");
}

static void empty_queue_disarms(void) {
	fresh();
	cancel(enter(after(50)));
	expect(expiry(PATIENCE / MS), "no expiry for the cancelled call");
	expect(!readable(100), "the timer expires again with nothing queued");
	expect(served(enter(after(30))), "nothing is armed after the queue was empty");
}

static void enters_and_cancels(void) {
	fresh();
	srand(1);
	std::vector<int> live;
	const uint64_t end = after(700);
	while (mach_absolute_time() < end) {
		const int choice = rand() % 10;
		if (choice == 0) {
			enter(NEVER);
		} else if (choice < 3 && !live.empty()) {
			cancel(live[rand() % live.size()]);
		} else {
			live.push_back(enter(after(1 + rand() % 20)));
		}
		expiry(rand() % 3);
	}
	// no expiry is left over to arm from the head again: the last word before the silence stands
	while (expiry(0)) {
	}
	live.push_back(enter(after(20)));
	enter(NEVER);
	for (int id : live) {
		if (!calls[id].cancelled && !served(id)) {
			expect(false, "a deadline was lost among enters and cancels");
			break;
		}
	}
}

int main(void) {
	setvbuf(stdout, NULL, _IOLBF, 0);
	never_keeps_the_armed();
	never_after_cancel();
	never_alone();
	earlier_takes_over();
	early_expiry_arms_again();
	empty_queue_disarms();
	enters_and_cancels();
	if (failures) {
		printf("SERVER-TIMER-ARM FAIL checks=%d\n", failures);
		return 1;
	}
	printf("SERVER-TIMER-ARM pass\n");
	return 0;
}
