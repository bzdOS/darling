// Host test of what a kqueue channel client may do to darlingserver's event loop: the server's own kqchan.cpp and
// message.cpp, a real SOCK_SEQPACKET pair, and stand-ins for the loop, the process and the duct-taped kqchan.
// Built and run by run.sh.
#include <darlingserver/kqchan.hpp>
#include <darlingserver/server.hpp>
#include <darlingserver/thread.hpp>
#include <darlingserver/process.hpp>
#include <darlingserver/registry.hpp>
#include <darlingserver/duct-tape.h>
#include <darlingserver/rpc-supplement.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <vector>

using DarlingServer::Kqchan;
using DarlingServer::Monitor;

// what the server's sources take from the rest of it
void dsdiagRingEvent(int, int, int, uint64_t) {}
void dsdiagRingEventRet(int, int, int, uint64_t, uint64_t) {}
uint64_t dsdiagAddrHash(const struct sockaddr_un*) { return 0; }

static std::string directory;
static std::vector<std::shared_ptr<Monitor>> monitors; // the loop's
static std::vector<std::shared_ptr<Kqchan>> channels;  // the process's

DarlingServer::Server& DarlingServer::Server::sharedInstance() {
	alignas(Server) static char storage[sizeof(Server)];
	return *reinterpret_cast<Server*>(storage);
}

std::string DarlingServer::Server::prefix() const {
	return directory;
}

void DarlingServer::Server::addMonitor(std::shared_ptr<Monitor> monitor) {
	monitors.push_back(monitor);
}

void DarlingServer::Server::removeMonitor(std::shared_ptr<Monitor> monitor) {
	monitors.erase(std::remove(monitors.begin(), monitors.end(), monitor), monitors.end());
}

DarlingServer::Monitor::Monitor(std::shared_ptr<FD> descriptor, Event events, bool edgeTriggered, bool oneshot, std::function<void(std::shared_ptr<Monitor>, Event)> callback):
	_fd(descriptor),
	_userEvents(events),
	_events((uint32_t)events | (oneshot ? EPOLLONESHOT : 0) | (edgeTriggered ? EPOLLET : 0)),
	_callback(callback),
	_server(nullptr)
	{}

std::shared_ptr<DarlingServer::FD> DarlingServer::Monitor::fd() const {
	return _fd;
}

// a loop that leaves the call to the callback to Monitor::deliver where the server has it, and calls it bare where not
template<typename M, typename = void> struct HasDeliver: std::false_type {};
template<typename M> struct HasDeliver<M, std::void_t<decltype(&M::deliver)>>: std::true_type {};

template<typename M, typename Events, typename Remove, typename Bare>
static void dispatch(const std::shared_ptr<M>& monitor, Events events, Remove remove, Bare bare) {
	if constexpr (HasDeliver<M>::value) {
		M::deliver(monitor, events, remove);
	} else {
		bare(monitor, events);
	}
}

// one turn of the server's loop
void DarlingServer::Server::start() {
	const auto turn = monitors;
	for (const auto& monitor: turn) {
		struct pollfd state = { monitor->_fd->fd(), POLLIN, 0 };
		if (poll(&state, 1, 0) <= 0) {
			continue;
		}
		uint32_t events = 0;
		events |= (state.revents & POLLIN) ? EPOLLIN : 0;
		events |= (state.revents & POLLHUP) ? EPOLLHUP : 0;
		events |= (state.revents & POLLERR) ? EPOLLERR : 0;
		dispatch(monitor, static_cast<Monitor::Event>(events), [this](const std::shared_ptr<Monitor>& failed) {
			removeMonitor(failed);
		}, [](const std::shared_ptr<Monitor>& alive, Monitor::Event what) {
			alive->_callback(alive, what);
		});
	}
}

// the process behind the channels: kqchan.cpp only asks it for its task and to let channels go
void DarlingServer::Process::registerKqchan(std::shared_ptr<Kqchan> kqchan) {
	channels.push_back(kqchan);
}

void DarlingServer::Process::unregisterKqchan(std::shared_ptr<Kqchan> kqchan) {
	channels.erase(std::remove(channels.begin(), channels.end(), kqchan), channels.end());
}

void DarlingServer::Process::registerListeningKqchan(std::shared_ptr<Kqchan::Process>) {}
void DarlingServer::Process::unregisterListeningKqchan(uintptr_t) {}
std::shared_ptr<DarlingServer::Process> DarlingServer::Process::parentProcess() const { return nullptr; }
std::shared_ptr<DarlingServer::Process> DarlingServer::Process::currentProcess() { return nullptr; }
DarlingServer::Process::ID DarlingServer::Process::id() const { return 1; }
DarlingServer::Process::NSID DarlingServer::Process::nsid() const { return 1; }

// no thread is registered: every thread a client names is unknown
DarlingServer::Registry<DarlingServer::Thread>& DarlingServer::threadRegistry() {
	static Registry<Thread> registry;
	return registry;
}

DarlingServer::Registry<DarlingServer::Process>& DarlingServer::processRegistry() {
	static Registry<Process> registry;
	return registry;
}

std::shared_ptr<DarlingServer::Thread> DarlingServer::Thread::currentThread() { return nullptr; }
DarlingServer::Thread::ID DarlingServer::Thread::id() const { return 1; }
DarlingServer::Thread::NSID DarlingServer::Thread::nsid() const { return 1; }
void DarlingServer::Thread::impersonate(std::shared_ptr<Thread>) {}
void DarlingServer::Thread::kernelAsync(std::function<void()> work) { work(); }

// the duct-taped kqchan: nothing ever happens on its port
static int portStandIn;

extern "C" {
dtape_kqchan_mach_port_t* dtape_kqchan_mach_port_create(dtape_task_t*, uint32_t, uint64_t, uint64_t, uint64_t, dtape_kqchan_mach_port_notification_callback_f, void*) {
	return reinterpret_cast<dtape_kqchan_mach_port_t*>(&portStandIn);
}
void dtape_kqchan_mach_port_destroy(dtape_kqchan_mach_port_t*) {}
void dtape_kqchan_mach_port_modify(dtape_kqchan_mach_port_t*, uint64_t, uint64_t, uint64_t) {}
void dtape_kqchan_mach_port_disable_notifications(dtape_kqchan_mach_port_t*) {}
bool dtape_kqchan_mach_port_fill(dtape_kqchan_mach_port_t*, dserver_kqchan_reply_mach_port_read_t*, uint64_t, uint64_t) { return false; }
bool dtape_kqchan_mach_port_has_events(dtape_kqchan_mach_port_t*) { return false; }
}

static int failures;

static void expect(bool ok, const char* what, long got = 0, long want = 0) {
	if (!ok) {
		++failures;
		printf("  FAIL %s (got %ld, want %ld)\n", what, got, want);
	}
}

// kqchan.cpp logs its process through the process's first base, so that much of a process has to be real
struct LoggedProcess: DarlingServer::Loggable {
	void logToStream(DarlingServer::Log::Stream& stream) const override {
		stream << "[test process]";
	}
};

// zeroes but for that: nothing else of it is read
static std::shared_ptr<DarlingServer::Process> standInProcess() {
	alignas(DarlingServer::Process) static char storage[sizeof(DarlingServer::Process)];
	new (storage) LoggedProcess();
	return std::shared_ptr<DarlingServer::Process>(std::make_shared<int>(0), reinterpret_cast<DarlingServer::Process*>(storage));
}

// opens a channel the way the open calls do; returns the client's end
static int openChannel() {
	static const auto process = standInProcess();

	auto channel = std::make_shared<Kqchan::MachPort>(process, 1, 0, 0, 0);
	int client = channel->setup();
	channels.push_back(channel);
	return client;
}

template<typename Call>
static void request(int client, dserver_kqchan_msgnum_t number, Call call) {
	call.header.number = number;
	call.header.pid = 1;
	call.header.tid = 4242;
	expect(send(client, &call, sizeof(call), MSG_NOSIGNAL) == (ssize_t)sizeof(call), "the request was sent", errno, 0);
}

// the reply's code; 1 if nothing of that shape arrived
static int replyCode(int client, dserver_kqchan_msgnum_t number, size_t size) {
	char buffer[512];
	ssize_t length = recv(client, buffer, sizeof(buffer), MSG_DONTWAIT);
	expect(length == (ssize_t)size, "a reply arrived", length, size);
	if (length != (ssize_t)size) {
		return 1;
	}
	auto header = reinterpret_cast<const dserver_kqchan_replyhdr_t*>(buffer);
	expect(header->number == number, "the reply answers the request", header->number, number);
	return header->code;
}

static void modifyNamingAnUnknownThread(int client) {
	request(client, dserver_kqchan_msgnum_mach_port_modify, dserver_kqchan_call_mach_port_modify_t {});
	DarlingServer::Server::sharedInstance().start();
	int code = replyCode(client, dserver_kqchan_msgnum_mach_port_modify, sizeof(dserver_kqchan_reply_mach_port_modify_t));
	expect(code == -ESRCH, "the modification is refused", code, -ESRCH);
	expect(monitors.size() == 1 && channels.size() == 1, "the channel stays", monitors.size(), 1);
}

static void readNamingAnUnknownThread(int client) {
	// twice: the refusal must leave the channel able to answer again
	for (int i = 0; i < 2; ++i) {
		request(client, dserver_kqchan_msgnum_mach_port_read, dserver_kqchan_call_mach_port_read_t {});
		DarlingServer::Server::sharedInstance().start();
		int code = replyCode(client, dserver_kqchan_msgnum_mach_port_read, sizeof(dserver_kqchan_reply_mach_port_read_t));
		expect(code == -ESRCH, "the read is refused", code, -ESRCH);
	}
	expect(monitors.size() == 1 && channels.size() == 1, "the channel stays", monitors.size(), 1);
}

// a channel whose callback fails is dropped, and nothing else is
static void droppedAlone(int client, const void* bytes, size_t size) {
	int other = openChannel();
	expect(send(client, bytes, size, MSG_NOSIGNAL) == (ssize_t)size, "the request was sent", errno, 0);
	DarlingServer::Server::sharedInstance().start();
	expect(monitors.size() == 1, "only its monitor is removed", monitors.size(), 1);
	expect(channels.size() == 1, "the process lets go of the channel", channels.size(), 1);

	char byte;
	ssize_t length = recv(client, &byte, sizeof(byte), MSG_DONTWAIT);
	expect(length == 0, "the client reads end of file", length < 0 ? -errno : length, 0);

	request(other, dserver_kqchan_msgnum_mach_port_modify, dserver_kqchan_call_mach_port_modify_t {});
	DarlingServer::Server::sharedInstance().start();
	int code = replyCode(other, dserver_kqchan_msgnum_mach_port_modify, sizeof(dserver_kqchan_reply_mach_port_modify_t));
	expect(code == -ESRCH, "the other channel is still served", code, -ESRCH);
	close(other);
}

static void unknownRequest(int client) {
	dserver_kqchan_callhdr_t header = {};
	header.number = dserver_kqchan_msgnum_notification; // only the server sends this one
	droppedAlone(client, &header, sizeof(header));
}

static void truncatedRequest(int client) {
	dserver_kqchan_msgnum_t number = dserver_kqchan_msgnum_mach_port_read;
	droppedAlone(client, &number, sizeof(number));
}

static void run(const char* name, void (*test)(int)) {
	int before = failures;
	monitors.clear();
	channels.clear();
	try {
		int client = openChannel();
		test(client);
		close(client);
		// closing the client's end is how a channel ends; the loop must take that too
		DarlingServer::Server::sharedInstance().start();
		expect(monitors.empty() && channels.empty(), "closed channels are let go", monitors.size() + channels.size(), 0);
	} catch (const std::exception& e) {
		++failures;
		printf("  FAIL an exception reached the loop: %s\n", e.what());
	}
	printf("monitor: %s %s\n", name, failures == before ? "ok" : "FAIL");
	fflush(stdout);
}

int main(int argc, char** argv) {
	if (argc != 2) {
		return 2;
	}
	directory = argv[1];
	signal(SIGPIPE, SIG_DFL);
	alarm(30);

#define RUN(test) run(#test, test)
	RUN(modifyNamingAnUnknownThread);
	RUN(readNamingAnUnknownThread);
	RUN(unknownRequest);
	RUN(truncatedRequest);

	if (failures) {
		printf("monitor: FAILED %d\n", failures);
		return 1;
	}
	printf("monitor: OK\n");
	return 0;
}
