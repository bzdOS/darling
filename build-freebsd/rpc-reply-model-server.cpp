// The server half of rpc-reply-model-check. The code that routes replies and keeps the interrupt records is the
// server's own, cut out of call.cpp and thread.cpp by rpc-own-reply-check.sh; Thread, Message and Server around
// it are stand-ins.
// One thread receives the datagrams (a pushed reply is routed there at once), another runs the calls in order.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <darlingserver/rpc-supplement.h>
#include "rpc.h"
#include "rpc-reply-model.h"

static std::mutex modelMutex;
static std::condition_variable modelChanged;
static long datagramsSent;
static long datagramsHandled;
static long pushesHandled;
static std::string serverLog;
static bool parked;
static bool parkedUntilPush;
static bool parkWaitsForPush = true;
static int parks;
static std::atomic<int> signalStates;
static bool parkWanted;
static bool answerTrapInSuspend;
static bool leakTrapInSuspend;

namespace DarlingServer {

struct Address {
	sockaddr_un address;
	socklen_t length;
};

class Message {
	std::vector<uint8_t> _data;
	std::vector<int> _descriptors;
	Address _address = {};
	msghdr _header = {};

public:
	Message(size_t size = 0, size_t = 0): _data(size) {}
	std::vector<uint8_t>& data() { return _data; }
	std::vector<int>& descriptors() { return _descriptors; }
	Address address() const { return _address; }
	void setAddress(const Address& address) { _address = address; }
	const msghdr& rawHeader() { _header.msg_name = &_address.address; return _header; }
	void pushDescriptor(int descriptor) { _descriptors.push_back(descriptor); }
	void replaceDescriptors(const std::vector<int>& descriptors) { _descriptors = descriptors; }
	int extractDescriptorAtIndex(size_t index) {
		if (index >= _descriptors.size()) {
			return -1;
		}
		int descriptor = _descriptors[index];
		_descriptors.erase(_descriptors.begin() + index);
		return descriptor;
	}
};

struct Log {
	static constexpr char endLog = '\n';
	bool keep;
	Log& debug() { keep = false; return *this; }
	Log& info() { keep = false; return *this; }
	Log& warning() { keep = true; return *this; }
	Log& error() { keep = true; return *this; }
	Log& operator<<(const char* text) { if (keep) { serverLog += text; } return *this; }
	Log& operator<<(char c) { if (keep) { serverLog += c; } return *this; }
	template<class T> Log& operator<<(const T&) { return *this; }
};
static Log callLog;
static Log rpcReplyLog;
static Log threadLog;

template<class... T> static void dsdiagRingEvent(T...) {}
template<class... T> static void dsdiagRingEventRet(T...) {}
static uint64_t dsdiagAddrHash(const sockaddr_un*) { return 0; }

class Call;

class Server {
public:
	int socket = -1;
	static Server& sharedInstance() {
		static Server server;
		return server;
	}
	void sendMessage(Message&& message) {
		Address to = message.address();
		if (sendto(socket, message.data().data(), message.data().size(), 0, reinterpret_cast<sockaddr*>(&to.address), to.length) < 0) {
			perror("model server: sendto");
		}
	}
};

static void dsAckPushReply(int descriptor) {
	char byte = 1;
	if (write(descriptor, &byte, 1) != 1) {
		perror("model server: ack");
	}
	close(descriptor);
}

// the client of this model is this very process
struct Process {
	bool readMemory(uint64_t address, void* destination, size_t length) {
		memcpy(destination, reinterpret_cast<const void*>(address), length);
		return true;
	}
};

struct Thread {
	struct InterruptContext {
		std::optional<Message> savedReply;
		std::deque<Message> pushedReplies;
		std::deque<Message> heldReplies;
		std::shared_ptr<Call> interruptedCall;
		bool suspendHandlerSeen = false;
		bool answered = false;
		uint64_t frame = 0;
		bool entered = false;
	};
	// both spellings the server code has used for its records
	struct Records: std::deque<InterruptContext> {
		InterruptContext& top() { return back(); }
		void pop() { pop_back(); }
	};

	std::shared_mutex _rwlock;
	Records _interrupts;
	size_t _runningLevel = 0;
	size_t _waitingInterruptEnters = 0;
	std::deque<Message> _pendingPushedReplies;
	std::optional<Message> _pendingSavedReply;
	std::deque<std::pair<std::shared_ptr<Call>, std::deque<Message>>> _unansweredExits;
	std::deque<Message> _deferredReplies;
	std::shared_ptr<Call> _pendingCall;
	std::shared_ptr<Call> _activeCall;
	bool _deferReplyForS2C = false;
	bool _interruptedForSignal = false;
	bool _suspendHandlerSeen = false;
	bool _dead = false;
	std::atomic<uint64_t> _callSeq{0};
	std::atomic<uint64_t> _suspendedCalls{0};
	int _tid = 1;
	int _nstid = 1;
	void* _dtapeThread = nullptr;

	// the calls that arrived and have not been run yet
	std::deque<std::shared_ptr<Call>> arrived;
	bool running = false;
	bool parkNextExit = false;
	size_t _abandonedStates = 0;

	bool isDead() { return _dead; }
	static void _handleInterruptEnterForCurrentThread();
	void waitWhileUserSuspended(uintptr_t threadStateAddress, uintptr_t floatStateAddress);
	void _openInterruptRecordLocked(uint64_t frame, uint64_t stackBase, uint64_t stackSize);
	bool _unwindToInterruptLocked(uint64_t frame);
	bool _dropInterruptRecordLocked();
	void _dropAbandonedInterruptStates();

	void setPendingCall(std::shared_ptr<Call> newPendingCall);
	void makeCallActive(std::shared_ptr<Call> call);
	void pushCallReply(std::shared_ptr<Call> expectedCall, Message&& reply);
	InterruptContext* _interruptedRecordLocked(const std::shared_ptr<Call>& call);
	std::deque<Message> _takeReturnedRepliesLocked(const Call* exit);
	void _sendSavedReplyLocked(Message&& reply);
	void _deactivateCallLocked(std::shared_ptr<Call> call) {
		if (_activeCall == call) {
			_activeCall = nullptr;
		}
	}
};

class Call {
public:
	enum class Number {
		InterruptEnter = dserver_callnum_interrupt_enter,
		InterruptExit = dserver_callnum_interrupt_exit,
		InterruptSuspend = dserver_callnum_interrupt_suspend,
		ThreadSelfTrap = dserver_callnum_thread_self_trap,
	};
	class InterruptEnter;
	class InterruptExit;
	class InterruptSuspend;

	static void noteSignalArrival(const std::shared_ptr<Thread>& thread);
	static void closeInterruptLevel(const std::shared_ptr<Call>& self, const std::shared_ptr<Thread>& thread, uint64_t frame, int code);

	std::weak_ptr<Thread> _thread;
	Address _replyAddress;
	dserver_rpc_callhdr_t _header;

	Call(std::shared_ptr<Thread> thread, Address address, dserver_rpc_callhdr_t* header): _thread(thread), _replyAddress(address), _header(*header) {}
	virtual ~Call() {}
	virtual Number number() const = 0;
	virtual void processCall() = 0;
	virtual void sendBasicReply(int resultCode) = 0;
	static void sendReply(Message&& reply) { Server::sharedInstance().sendMessage(std::move(reply)); }

	static std::shared_ptr<Call> routePush(std::shared_ptr<Thread> thread, Message& requestMessage) {
		static Process processStandIn;
		Process* process = &processStandIn;
		const dserver_rpc_callhdr_t* header = reinterpret_cast<const dserver_rpc_callhdr_t*>(requestMessage.data().data());
		if (header->number == dserver_callnum_push_reply) {
#include "push_branch.inc"
		return nullptr;
	}
};

#include "interrupt_enter.inc"
#include "interrupt_exit.inc"
#include "interrupt_suspend.inc"

// stands for any ordinary call of the guest
class TrapCall: public Call, public std::enable_shared_from_this<TrapCall> {
public:
	static bool holdNext;
	static std::shared_ptr<TrapCall> held;
	static unsigned int made;
	// a reply names its own call, so the client sees one which belongs to another
	const unsigned int serial;

	TrapCall(std::shared_ptr<Thread> thread, Address address, dserver_rpc_callhdr_t* header): Call(thread, address, header), serial(++made) {}
	Number number() const override { return Number::ThreadSelfTrap; }
	Message reply() {
		Message message(sizeof(dserver_rpc_reply_thread_self_trap_t), 0);
		auto replyStruct = reinterpret_cast<dserver_rpc_reply_thread_self_trap_t*>(message.data().data());
		replyStruct->header.number = dserver_callnum_thread_self_trap;
		replyStruct->header.code = 0;
		replyStruct->body.port_name = serial;
		message.setAddress(_replyAddress);
		return message;
	}
	void sendBasicReply(int) override {
		if (auto thread = _thread.lock()) {
			thread->pushCallReply(shared_from_this(), reply());
		}
	}
	void processCall() override {
		{
			std::unique_lock lock(modelMutex);
			if (holdNext) {
				holdNext = false;
				held = shared_from_this();
				return;
			}
		}
		sendBasicReply(0);
	}
};
bool TrapCall::holdNext = false;
std::shared_ptr<TrapCall> TrapCall::held;
unsigned int TrapCall::made = 0;

static std::shared_ptr<Thread> guest;

// the held thread stays parked until a reply is pushed back to it
static bool parkUntilPush() {
	std::unique_lock lock(modelMutex);
	if (!parkWanted) {
		return false;
	}
	parkWanted = false;
	if (!parkWaitsForPush) {
		return true;
	}
	const long before = pushesHandled;
	parked = true;
	modelChanged.notify_all();
	parkedUntilPush = modelChanged.wait_for(lock, std::chrono::seconds(MODEL_PATIENCE), [&] { return pushesHandled > before; });
	// the park goes on for a while after the push: a server that answers it at once lets the client read the
	// same reply again and again
	lock.unlock();
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	return true;
}
static bool dtape_thread_wait_while_user_suspended_exit(void*) {
	{
		std::unique_lock lock(modelMutex);
		++parks;
	}
	return parkUntilPush();
}
static void dtape_thread_sigexc_exit(void*) {
	--signalStates;
}

// what happens to the interrupted call while its thread is held in interrupt_suspend
void Thread::waitWhileUserSuspended(uintptr_t, uintptr_t) {
	std::shared_ptr<TrapCall> call;
	bool answer, leak;
	{
		std::unique_lock lock(modelMutex);
		answer = std::exchange(answerTrapInSuspend, false);
		leak = std::exchange(leakTrapInSuspend, false);
		if (answer || leak) {
			call = std::exchange(TrapCall::held, nullptr);
		}
	}
	if ((answer || leak) && !call) {
		serverLog += "no unanswered thread_self_trap\n";
	} else if (answer) {
		call->sendBasicReply(0);
	} else if (leak) {
		Server::sharedInstance().sendMessage(call->reply());
	}
	parkUntilPush();
}

void Thread::setPendingCall(std::shared_ptr<Call> newPendingCall) {
	std::unique_lock lock(_rwlock);
	if (!_pendingCall) {
		_pendingCall = newPendingCall;
	}
#include "pending_call.inc"
	std::unique_lock model(modelMutex);
	arrived.push_back(newPendingCall);
	modelChanged.notify_all();
}

// what the server does before it runs a call: the record of a call which opens a level is in place first
void Thread::makeCallActive(std::shared_ptr<Call> call) {
	std::unique_lock lock(_rwlock);
	const bool suspend = call->number() == Call::Number::InterruptSuspend;
	if (suspend || call->number() == Call::Number::InterruptEnter) {
		if (suspend) {
			const auto& frame = static_cast<Call::InterruptSuspend*>(call.get())->body();
			_openInterruptRecordLocked(frame.frame, frame.stack_base, frame.stack_size);
		} else {
			const auto& frame = static_cast<Call::InterruptEnter*>(call.get())->body();
			_openInterruptRecordLocked(frame.frame, frame.stack_base, frame.stack_size);
		}
		_interrupts.back().interruptedCall = _activeCall;
		if (parkNextExit) {
			parkNextExit = false;
			_interrupts.back().suspendHandlerSeen = true;
			_suspendHandlerSeen = true;
			parkWanted = true;
		}
		_runningLevel = _interrupts.size();
	}
	_activeCall = call;
	{
		std::unique_lock model(modelMutex);
		_pendingCall = arrived.empty() ? nullptr : arrived.front();
	}
#include "make_active.inc"
}

#include "frames.inc"
#include "push_call_reply.inc"
#include "record.inc"
#include "returned.inc"

}

using namespace DarlingServer;

void DarlingServer::Call::noteSignalArrival(const std::shared_ptr<Thread>&) {}

#include "close_level.inc"
#include "interrupt_exit_process.inc"
#include "interrupt_suspend_process.inc"

void DarlingServer::Thread::_handleInterruptEnterForCurrentThread() {
	// an earlier server kept a reply pushed while this call was pending aside until here
	if (auto thread = guest) {
		// as the server's handler does: what dropped records left goes before the state of this level is pushed
		thread->_dropAbandonedInterruptStates();
		++signalStates;
		std::unique_lock lock(thread->_rwlock);
		if (!thread->_interrupts.empty()) {
			thread->_interrupts.back().entered = true;
		}
		if (thread->_pendingSavedReply && !thread->_interrupts.empty()) {
			if (thread->_interrupts.back().savedReply) {
				serverLog += "a pending saved reply would overwrite the saved one\n";
			}
			thread->_interrupts.back().savedReply = std::move(*thread->_pendingSavedReply);
			thread->_pendingSavedReply = std::nullopt;
		}
	}
}

void DarlingServer::Call::InterruptEnter::processCall() {
	Thread::_handleInterruptEnterForCurrentThread();
	_sendReply(0);
}

static void receiveCalls() {
	auto& server = Server::sharedInstance();
	for (;;) {
		Message request(4096, 0);
		Address from = {};
		union {
			cmsghdr header;
			char space[CMSG_SPACE(sizeof(int) * 4)];
		} control;
		iovec data = { request.data().data(), request.data().size() };
		msghdr message = {};
		message.msg_name = &from.address;
		message.msg_namelen = sizeof(from.address);
		message.msg_iov = &data;
		message.msg_iovlen = 1;
		message.msg_control = control.space;
		message.msg_controllen = sizeof(control.space);
		ssize_t length = recvmsg(server.socket, &message, 0);
		if (length < 0) {
			return;
		}
		from.length = message.msg_namelen;
		request.setAddress(from);
		request.data().resize(length);
		for (cmsghdr* cmsg = CMSG_FIRSTHDR(&message); cmsg; cmsg = CMSG_NXTHDR(&message, cmsg)) {
			if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
				int descriptor;
				memcpy(&descriptor, CMSG_DATA(cmsg), sizeof(descriptor));
				request.pushDescriptor(descriptor);
			}
		}

		auto header = reinterpret_cast<dserver_rpc_callhdr_t*>(request.data().data());
		bool push = header->number == dserver_callnum_push_reply;
		std::shared_ptr<Call> call;
		if (push) {
			Call::routePush(guest, request);
		} else if (header->number == dserver_callnum_interrupt_enter) {
			call = std::make_shared<Call::InterruptEnter>(guest, reinterpret_cast<dserver_rpc_call_interrupt_enter_t*>(header), std::move(request));
		} else if (header->number == dserver_callnum_interrupt_exit) {
			call = std::make_shared<Call::InterruptExit>(guest, reinterpret_cast<dserver_rpc_call_interrupt_exit_t*>(header), std::move(request));
		} else if (header->number == dserver_callnum_interrupt_suspend) {
			call = std::make_shared<Call::InterruptSuspend>(guest, reinterpret_cast<dserver_rpc_call_interrupt_suspend_t*>(header), std::move(request));
		} else {
			call = std::make_shared<TrapCall>(guest, request.address(), header);
		}
		if (call) {
			guest->setPendingCall(call);
		}

		std::unique_lock lock(modelMutex);
		++datagramsHandled;
		if (push) {
			++pushesHandled;
		}
		modelChanged.notify_all();
	}
}

static void runCalls() {
	for (;;) {
		std::shared_ptr<Call> call;
		{
			std::unique_lock lock(modelMutex);
			modelChanged.wait(lock, [] { return !guest->arrived.empty(); });
			call = guest->arrived.front();
			guest->arrived.pop_front();
			guest->running = true;
		}
		guest->makeCallActive(call);
		call->processCall();
		std::unique_lock lock(modelMutex);
		guest->running = false;
		modelChanged.notify_all();
	}
}

extern "C" void model_server_start(int socket) {
	guest = std::make_shared<Thread>();
	Server::sharedInstance().socket = socket;
	std::thread(receiveCalls).detach();
	std::thread(runCalls).detach();
}

extern "C" void model_server_sent(void) {
	std::unique_lock lock(modelMutex);
	++datagramsSent;
}

extern "C" int model_server_settle(void) {
	std::unique_lock lock(modelMutex);
	return modelChanged.wait_for(lock, std::chrono::seconds(MODEL_PATIENCE), [] {
		return datagramsHandled >= datagramsSent && guest->arrived.empty() && !guest->running;
	});
}

extern "C" void model_server_hold_trap(void) {
	std::unique_lock lock(modelMutex);
	TrapCall::holdNext = true;
}

static std::shared_ptr<TrapCall> heldTrap() {
	model_server_settle();
	std::unique_lock lock(modelMutex);
	auto call = TrapCall::held;
	TrapCall::held = nullptr;
	if (!call) {
		serverLog += "no unanswered thread_self_trap\n";
	}
	return call;
}

extern "C" void model_server_answer_trap(void) {
	if (auto call = heldTrap()) {
		call->sendBasicReply(0);
	}
}

extern "C" void model_server_leak_trap(void) {
	if (auto call = heldTrap()) {
		Server::sharedInstance().sendMessage(call->reply());
	}
}

extern "C" void model_server_park_next_exit(void) {
	model_server_settle();
	std::unique_lock lock(guest->_rwlock);
	guest->parkNextExit = true;
}

extern "C" void model_server_answer_trap_in_suspend(void) {
	std::unique_lock lock(modelMutex);
	answerTrapInSuspend = true;
}

extern "C" void model_server_leak_trap_in_suspend(void) {
	std::unique_lock lock(modelMutex);
	leakTrapInSuspend = true;
}

extern "C" int model_server_wait_parked(void) {
	std::unique_lock lock(modelMutex);
	return modelChanged.wait_for(lock, std::chrono::seconds(MODEL_PATIENCE), [] { return parked; });
}

extern "C" int model_server_parked_until_push(void) {
	std::unique_lock lock(modelMutex);
	return parkedUntilPush;
}

extern "C" void model_server_suspend_next_enter(void) {
	model_server_park_next_exit();
	std::unique_lock lock(modelMutex);
	parkWaitsForPush = false;
}

extern "C" int model_server_parks(void) {
	model_server_settle();
	std::unique_lock lock(modelMutex);
	return parks;
}

extern "C" int model_server_records(void) {
	model_server_settle();
	std::unique_lock lock(guest->_rwlock);
	return guest->_interrupts.size();
}

extern "C" int model_server_states(void) {
	model_server_settle();
	return signalStates.load();
}

extern "C" const char* model_server_log(void) {
	return serverLog.c_str();
}
