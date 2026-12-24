// Host check of the server side of the frame token: the generated InterruptEnter class, with stand-ins for
// the server's Call, Thread and Message, serves a request with the token and the handler's frame, one from a
// guest which sends the token alone and one from a guest which sends neither. Built and run by
// rpc-own-reply-check.sh, which cuts the class out of the generated internal header.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>

#include <darlingserver/rpc-supplement.h>
#include "rpc.h"

struct Address {};

struct Message {
	std::vector<uint8_t> bytes;
	Message(size_t size = 0, size_t = 0): bytes(size) {}
	std::vector<uint8_t>& data() { return bytes; }
	Address address() const { return {}; }
	void setAddress(Address) {}
};

struct ReplyLog {
	static constexpr int endLog = 0;
	ReplyLog& debug() { return *this; }
	template<class T> ReplyLog& operator<<(const T&) { return *this; }
} rpcReplyLog;

class Call;

struct Thread {
	Message reply;
	void pushCallReply(std::shared_ptr<Call>, Message&& message) { reply = std::move(message); }
};

class Call {
public:
	enum class Number { InterruptEnter = dserver_callnum_interrupt_enter };
	class InterruptEnter;

protected:
	std::weak_ptr<Thread> _thread;
	Address _replyAddress;
	dserver_rpc_callhdr_t _header;

public:
	Call(std::shared_ptr<Thread> thread, Address address, dserver_rpc_callhdr_t* header): _thread(thread), _replyAddress(address), _header(*header) {}
	virtual ~Call() {}
	virtual Number number() const = 0;
	virtual void processCall() = 0;
	virtual void sendBasicReply(int resultCode) = 0;
	static void sendReply(Message&&) {}
};

#include "interrupt_enter.inc"

void Call::InterruptEnter::processCall() {
	_sendReply(0);
}

// what the server does with a datagram of this call: build the class, run it, return the reply
static Message serve(const void* request_bytes, size_t length, dserver_call_interrupt_enter_t* seen = nullptr) {
	auto thread = std::make_shared<Thread>();
	Message request(length);

	memcpy(request.data().data(), request_bytes, length);
	auto call = std::make_shared<Call::InterruptEnter>(thread, reinterpret_cast<dserver_rpc_call_interrupt_enter_t*>(request.data().data()), std::move(request));
	call->processCall();
	if (seen) {
		*seen = call->body();
	}
	return std::move(thread->reply);
}

static int failures;
static int cases;

static void result(const char* name, bool ok) {
	++cases;
	if (!ok) {
		++failures;
	}
	printf("%s %s\n", ok ? "ok  " : "FAIL", name);
}

int main(int argc, char** argv) {
	// as the client lays it out: the token sits between the header and the arguments
	struct {
		dserver_rpc_callhdr_t header;
		uint64_t token;
		dserver_call_interrupt_enter_t body;
	} request = {};
	dserver_rpc_replyhdr_t header;
	uint64_t token = 0;
	std::string log_path;
	char log[1024] = {0};

	if (argc != 2) {
		return 2;
	}
	log_path = std::string(argv[1]) + "/server.log";
	if (!freopen(log_path.c_str(), "w", stderr)) {
		return 2;
	}

	request.header.number = dserver_callnum_interrupt_enter;
	request.token = 0x1122334455667788;
	request.body = { 0x7000, 0x1000, 0x8000 };

	dserver_call_interrupt_enter_t seen = { 1, 1, 1 };
	Message old_reply = serve(&request, sizeof(request.header), &seen);
	const bool none_without_token = seen.frame == 0 && seen.stack_base == 0 && seen.stack_size == 0;
	serve(&request, sizeof(request.header));
	fflush(stderr);
	if (FILE* file = fopen(log_path.c_str(), "r")) {
		size_t ignored = fread(log, 1, sizeof(log) - 1, file);
		(void)ignored;
		fclose(file);
	}
	bool ok = old_reply.data().size() == sizeof(dserver_rpc_reply_interrupt_enter_t);
	if (ok) {
		memcpy(&header, old_reply.data().data(), sizeof(header));
		ok = header.number == dserver_callnum_interrupt_enter && header.code == 0;
	}
	result("request without the token: the bare reply, as before", ok);

	const char* first = strstr(log, "interrupt_enter without a frame token: received 16 bytes, expected 24");
	result("request without the token: reported once", first && !strstr(strstr(first, "without a frame token") + 1, "without a frame token"));

	seen = { 1, 1, 1 };
	serve(&request, offsetof(decltype(request), body), &seen);
	result("request without the frame: the server takes it as unknown", none_without_token && seen.frame == 0 && seen.stack_base == 0 && seen.stack_size == 0);

	Message reply = serve(&request, sizeof(request), &seen);
	result("request with the frame: the server reads it behind the token", seen.frame == 0x7000 && seen.stack_base == 0x1000 && seen.stack_size == 0x8000);
	ok = reply.data().size() == sizeof(dserver_rpc_reply_interrupt_enter_t) + sizeof(token);
	if (ok) {
		memcpy(&token, reply.data().data() + sizeof(dserver_rpc_reply_interrupt_enter_t), sizeof(token));
		ok = token == request.token;
	}
	result("request with the token: the reply carries it back", ok);

	printf("RPC-FRAME-TOKEN-SERVER-CHECK %s n=%d bad=%d\n", failures ? "FAIL" : "pass", cases, failures);
	return failures != 0;
}
