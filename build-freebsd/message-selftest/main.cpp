// Host test of darlingserver's Message and MessageQueue, linked with the server's own message.cpp and driven through
// real unix sockets. Built and run by run.sh.
#include <darlingserver/message.hpp>
#include <darlingserver/rpc.h>
#include <darlingserver/rpc-supplement.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <exception>
#include <string>
#include <vector>

using DarlingServer::Address;
using DarlingServer::Message;
using DarlingServer::MessageQueue;

// what message.cpp takes from the rest of the server
void dsdiagRingEventRet(int, int, int, uint64_t, uint64_t) {}
uint64_t dsdiagAddrHash(const struct sockaddr_un*) { return 0; }

static int failures;
static std::string directory;

static void expect(bool ok, const char* what, long got = 0, long want = 0) {
	if (!ok) {
		++failures;
		printf("  FAIL %s (got %ld, want %ld)\n", what, got, want);
	}
}

static struct sockaddr_un pathOf(const char* name) {
	struct sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s/%s", directory.c_str(), name);
	return address;
}

static int boundSocket(const char* name, bool credentials) {
	int s = socket(AF_UNIX, SOCK_DGRAM, 0);
	auto address = pathOf(name);
	const int on = 1;
	if (s < 0 || bind(s, (struct sockaddr*)&address, sizeof(address)) != 0) {
		perror("bound socket");
		exit(2);
	}
	if (credentials && setsockopt(s, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on)) != 0
#ifdef LOCAL_CREDS_PERSISTENT
		&& setsockopt(s, 0, LOCAL_CREDS_PERSISTENT, &on, sizeof(on)) != 0
#endif
	) {
		perror("credentials option");
		exit(2);
	}
	return s;
}

static bool isOpen(int fd) {
	return fcntl(fd, F_GETFD) >= 0;
}

static bool sameFile(int a, int b) {
	struct stat x, y;
	return fstat(a, &x) == 0 && fstat(b, &y) == 0 && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}

static int someFile() {
	std::string name = directory + "/file.XXXXXX";
	int fd = mkstemp(&name[0]);
	if (fd < 0) {
		perror("mkstemp");
		exit(2);
	}
	unlink(name.c_str());
	return fd;
}

// a request with descriptors, the way a guest thread sends one: no credentials of its own, the kernel adds them
static void sendRequest(int from, const char* to, const std::vector<int>& fds) {
	auto address = pathOf(to);
	char byte = 'r';
	struct iovec data = { &byte, 1 };
	char control[CMSG_SPACE(sizeof(int) * 8)] = {};
	struct msghdr message = {};
	message.msg_name = &address;
	message.msg_namelen = sizeof(address);
	message.msg_iov = &data;
	message.msg_iovlen = 1;
	if (!fds.empty()) {
		message.msg_control = control;
		message.msg_controllen = CMSG_SPACE(sizeof(int) * fds.size());
		auto header = CMSG_FIRSTHDR(&message);
		header->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
		header->cmsg_level = SOL_SOCKET;
		header->cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(header), fds.data(), sizeof(int) * fds.size());
	}
	if (sendmsg(from, &message, 0) != 1) {
		perror("send request");
		exit(2);
	}
}

static Message receiveRequest(int socket) {
	MessageQueue queue;
	queue.receiveMany(socket);
	auto message = queue.pop();
	if (!message) {
		printf("  FAIL no request arrived\n");
		exit(1);
	}
	return std::move(*message);
}

static Message textTo(const char* to, const char* text) {
	Message message(strlen(text), 0);
	memcpy(message.data().data(), text, strlen(text));
	message.setAddress(Address(pathOf(to)));
	return message;
}

// the next datagram, "" if none; the first descriptor in it goes to *fd
static std::string next(int socket, int* fd = nullptr) {
	char bytes[8192];
	struct iovec data = { bytes, sizeof(bytes) };
	char control[512];
	struct msghdr message = {};
	message.msg_iov = &data;
	message.msg_iovlen = 1;
	message.msg_control = control;
	message.msg_controllen = sizeof(control);
	ssize_t length = recvmsg(socket, &message, MSG_DONTWAIT);
	if (fd) {
		*fd = -1;
	}
	if (length < 0) {
		return "";
	}
	for (auto header = CMSG_FIRSTHDR(&message); header; header = CMSG_NXTHDR(&message, header)) {
		if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS && fd) {
			memcpy(fd, CMSG_DATA(header), sizeof(int));
		}
	}
	return std::string(bytes, length);
}

static bool sendAll(MessageQueue& queue, int socket) {
	try {
		return queue.sendMany(socket);
	} catch (const std::exception& e) {
		++failures;
		printf("  FAIL sendMany threw, which ends the server: %s\n", e.what());
		return false;
	}
}

// what the server does with a reply a signal handler returns to it: the descriptors move from the request to the reply
static void movedDescriptorsStayOpen(int server, int client) {
	int file = someFile();
	sendRequest(client, "server", { file });
	Message reply(4, 0);
	{
		Message request = receiveRequest(server);
		auto moved = request.descriptors();
		expect(moved.size() == 1, "descriptors in the request", moved.size(), 1);
		expect(request.pid() == getpid(), "sender in the request", request.pid(), getpid());
		reply.replaceDescriptors(moved);
		request.replaceDescriptors({});
		expect(request.descriptors().empty(), "descriptors left in the request", request.descriptors().size(), 0);
		expect(request.pid() == getpid(), "sender after the descriptors moved", request.pid(), getpid());
	}
	auto held = reply.descriptors();
	expect(held.size() == 1 && isOpen(held[0]), "the moved descriptor is open once the request is gone");
	reply.setAddress(Address(pathOf("client")));
	memcpy(reply.data().data(), "held", 4);
	MessageQueue queue;
	queue.push(std::move(reply));
	sendAll(queue, server);
	int got = -1;
	expect(next(client, &got) == "held", "the reply arrived");
	expect(got >= 0 && sameFile(got, file), "the reply carries the file");
	if (got >= 0) {
		close(got);
	}
	close(file);
}

static void replacedAndGrownDescriptors(int server, int client) {
	int file = someFile();
	std::vector<int> given;
	sendRequest(client, "server", { file });
	Message request = receiveRequest(server);
	given = request.descriptors();
	for (int i = 0; i < 5; ++i) {
		given.push_back(dup(file));
		request.pushDescriptor(given.back());
	}
	expect(request.descriptors() == given, "descriptors after the block grew", request.descriptors().size(), given.size());
	expect(request.pid() == getpid(), "sender after the block grew", request.pid(), getpid());

	int other = dup(file);
	request.replaceDescriptors({ other });
	expect(request.descriptors() == std::vector<int>{ other }, "descriptors after a replacement", request.descriptors().size(), 1);
	for (int fd: given) {
		expect(isOpen(fd), "a descriptor that was given up is open");
		close(fd);
	}

	// without descriptors, and without a control block at all
	Message bare(1, 0);
	bare.replaceDescriptors({});
	expect(bare.descriptors().empty(), "descriptors of a bare message", bare.descriptors().size(), 0);
	Message moved(std::move(bare));
	expect(bare.descriptors().empty() && bare.pid() == -1, "a message that was moved from holds nothing");
	bare.replaceDescriptors({});
	close(file);
}

static void credentialsOfAReceivedMessage(int server, int client) {
	int file = someFile();
	sendRequest(client, "server", { file, file });
	Message request = receiveRequest(server);
	auto before = request.descriptors();
	request.setPID(4242);
	expect(request.pid() == 4242, "pid that was set", request.pid(), 4242);
	expect(request.uid() == getuid(), "uid that was not touched", request.uid(), getuid());
	expect(request.descriptors() == before, "descriptors after the credentials were written", request.descriptors().size(), before.size());
	for (int fd: request.descriptors()) {
		expect(sameFile(fd, file), "a descriptor names its file");
	}
	close(file);
}

static void refusedMessageLeavesTheOthers(int server, int client) {
	MessageQueue queue;
	int stale = dup(server);
	close(stale);
	Message broken = textTo("client", "broken");
	broken.pushDescriptor(stale);
	queue.push(textTo("client", "before"));
	queue.push(std::move(broken));
	queue.push(Message(textTo("client", std::string(200000, 'x').c_str())));
	queue.push(textTo("nobody", "gone"));
	queue.push(textTo("client", "after"));
	expect(sendAll(queue, server), "the queue can still be written");
	expect(queue.empty(), "the queue is empty");
	int fd = -1;
	std::string got = next(client);
	expect(got == "before", "the message before the refused one");
	got = next(client, &fd);
	expect(got == "broken" && fd == -1, "the refused message arrives without its descriptor");
	got = next(client);
	expect(got == "after", "the message after the refused ones");
	expect(next(client).empty(), "nothing else arrives");
}

static void fullPeerKeepsItsReplies(int server, int client) {
	const int total = 200;
	int slow = boundSocket("slow", false);
	MessageQueue queue;
	char text[1024];
	for (int i = 0; i < total; ++i) {
		memset(text, 'x', sizeof(text));
		text[snprintf(text, sizeof(text), "%d", i)] = ' ';
		text[sizeof(text) - 1] = '\0';
		queue.push(textTo("slow", text));
	}
	queue.push(textTo("client", "other"));
	expect(sendAll(queue, server), "the queue can be written while one peer is full");
	expect(!queue.empty(), "replies to the full peer are kept");
	expect(next(client) == "other", "a full peer does not hold up the others");
	int arrived = 0;
	for (int pass = 0; pass < total && arrived < total; ++pass) {
		std::string got;
		while (!(got = next(slow)).empty()) {
			expect(atoi(got.c_str()) == arrived, "order of the replies", atoi(got.c_str()), arrived);
			++arrived;
		}
		sendAll(queue, server);
	}
	expect(arrived == total, "every reply to the full peer arrived", arrived, total);
	expect(queue.empty(), "the queue is empty in the end");
	close(slow);
}

static void connectedPeer() {
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
		perror("socketpair");
		exit(2);
	}
	MessageQueue queue;
	const int total = 2000;
	for (int i = 0; i < total; ++i) {
		queue.push(Message(512, 0));
	}
	bool more = sendAll(queue, pair[0]);
	expect(!more && !queue.empty(), "a full connected socket reports that it cannot be written");
	int arrived = 0;
	for (int pass = 0; pass < total && arrived < total; ++pass) {
		while (!next(pair[1]).empty()) {
			++arrived;
		}
		sendAll(queue, pair[0]);
	}
	expect(arrived == total, "every message to the connected peer arrived", arrived, total);
	close(pair[1]);
	close(pair[0]);
}

// a case that may end its process (a signal, a loop that never returns) runs in a child, so the others still run
static void inChild(void (*body)()) {
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		struct itimerval limit = {};
		limit.it_value.tv_sec = 1;
		setitimer(ITIMER_REAL, &limit, nullptr);
		failures = 0;
		body();
		fflush(stdout);
		_exit(failures ? 1 : 0);
	}
	int status = 0;
	if (child < 0 || waitpid(child, &status, 0) != child) {
		perror("child");
		exit(2);
	}
	expect(!WIFSIGNALED(status), "the case was ended by a signal", WIFSIGNALED(status) ? WTERMSIG(status) : 0, 0);
	expect(!WIFEXITED(status) || WEXITSTATUS(status) == 0, "the case failed");
}

static void recordPair(int (&pair)[2]) {
	if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) != 0) {
		perror("socketpair");
		exit(2);
	}
}

// the server ignores no signal: a send to a closed peer has to come back as an error, not as SIGPIPE
static void sendToAClosedPeer() {
	int pair[2];
	recordPair(pair);
	close(pair[1]);
	MessageQueue queue;
	queue.push(Message(16, 0));
	queue.push(Message(16, 0));
	sendAll(queue, pair[0]);
	expect(queue.empty(), "messages to a closed peer are dropped");
	close(pair[0]);
}

static void receiveFromAClosedPeer() {
	int pair[2];
	recordPair(pair);
	if (send(pair[1], "last", 4, 0) != 4) {
		perror("send");
		exit(2);
	}
	close(pair[1]);
	MessageQueue queue;
	expect(!queue.receiveMany(pair[0]), "nothing more can be read from a closed peer");
	auto message = queue.pop();
	expect(message && message->data().size() == 4, "what was sent before the close arrived");
	expect(queue.empty(), "the end of the stream is not a message");
	expect(!queue.receiveMany(pair[0]) && queue.empty(), "reading again changes nothing");
	close(pair[0]);
}

// the peer stops writing but stays: the server gets no hang-up event, only the end of the stream
static void receiveAfterAPeerStopsWriting() {
	int pair[2];
	recordPair(pair);
	shutdown(pair[1], SHUT_WR);
	MessageQueue queue;
	expect(!queue.receiveMany(pair[0]), "nothing more can be read");
	expect(queue.empty(), "the end of the stream is not a message");
	close(pair[0]);
	close(pair[1]);
}

// a record without data but with a descriptor is not queued, and the descriptor does not stay in the server
static void emptyRecordWithADescriptor() {
	int pair[2], ends[2];
	recordPair(pair);
	if (pipe(ends) != 0) {
		perror("pipe");
		exit(2);
	}
	char control[CMSG_SPACE(sizeof(int))] = {};
	struct iovec data = { control, 0 };
	struct msghdr message = {};
	message.msg_iov = &data;
	message.msg_iovlen = 1;
	message.msg_control = control;
	message.msg_controllen = sizeof(control);
	auto header = CMSG_FIRSTHDR(&message);
	header->cmsg_len = CMSG_LEN(sizeof(int));
	header->cmsg_level = SOL_SOCKET;
	header->cmsg_type = SCM_RIGHTS;
	memcpy(CMSG_DATA(header), &ends[1], sizeof(int));
	if (sendmsg(pair[1], &message, 0) != 0) {
		perror("send an empty record");
		exit(2);
	}
	close(ends[1]);
	{
		MessageQueue queue;
		queue.receiveMany(pair[0]);
		expect(queue.empty(), "an empty record is not a message");
	}
	char byte;
	fcntl(ends[0], F_SETFL, O_NONBLOCK);
	expect(read(ends[0], &byte, 1) == 0, "the descriptor of the skipped record is closed");
	close(ends[0]);
	close(pair[0]);
	close(pair[1]);
}

// on a datagram socket a length of zero ends nothing: it is one message from one of many senders
static void emptyDatagramIsAMessage(int server, int client) {
	auto address = pathOf("server");
	if (sendto(client, "", 0, 0, (struct sockaddr*)&address, sizeof(address)) != 0 ||
		sendto(client, "x", 1, 0, (struct sockaddr*)&address, sizeof(address)) != 1) {
		perror("send datagrams");
		exit(2);
	}
	MessageQueue queue;
	expect(!queue.receiveMany(server), "the socket is drained");
	auto first = queue.pop();
	auto second = queue.pop();
	expect(first && first->data().size() == 0, "the empty datagram is a message");
	expect(second && second->data().size() == 1, "the datagram after it arrived");
	expect(queue.empty(), "nothing else");
}

// an S2C mmap the kernel refuses because of its descriptor still reaches the client, as a call it can answer
static void refusedMappingKeepsTheClientAlive(int server, int client) {
	int stale = dup(server);
	close(stale);
	Message message(sizeof(dserver_s2c_call_mmap_t), 0);
	dserver_s2c_call_mmap_t call = {};
	call.header.call_number = dserver_callnum_s2c;
	call.header.s2c_number = dserver_s2c_msgnum_mmap;
	call.length = 4096;
	call.fd = 0; // "the descriptor comes with this message"
	memcpy(message.data().data(), &call, sizeof(call));
	message.setAddress(Address(pathOf("client")));
	message.pushDescriptor(stale);
	MessageQueue queue;
	queue.push(std::move(message));
	sendAll(queue, server);
	int fd = -1;
	std::string got = next(client, &fd);
	expect(got.size() == sizeof(call) && fd == -1, "the call arrives without a descriptor", got.size(), sizeof(call));
	if (got.size() == sizeof(call)) {
		memcpy(&call, got.data(), sizeof(call));
		expect(call.fd == -1, "it no longer announces one", call.fd, -1);
		expect(call.length == 4096, "the rest of the call is unchanged", call.length, 4096);
	}
}

// --- direct worker reply (MessageQueue::sendOrPush) ---

// 1) empty queue: sent at once, no event-loop wakeup
static void directSendOnEmptyQueueArrivesAtOnce(int server, int client) {
	MessageQueue queue;
	int wakes = 0;
	queue.setMessageArrivalNotificationCallback([&] { ++wakes; });
	queue.sendOrPush(server, textTo("client", "hi"));
	expect(wakes == 0, "no loop wakeup for a direct send", wakes, 0);
	expect(next(client) == "hi", "the direct reply arrives immediately");
	expect(queue.empty(), "nothing stays queued");
}

// 2) same peer already queued: the direct reply waits behind it, per-peer order kept
static void queuedSamePeerKeepsOrder(int server, int client) {
	MessageQueue queue;
	queue.push(textTo("client", "a"));
	queue.sendOrPush(server, textTo("client", "b"));
	expect(next(client).empty(), "queued replies are not overtaken before the flush");
	sendAll(queue, server);
	expect(next(client) == "a", "first queued reply");
	expect(next(client) == "b", "the direct reply queued behind it keeps order");
	expect(queue.empty(), "the queue drained");
}

// 3) a non-empty queue for a DIFFERENT peer does not hold back an idle peer's direct reply
static void otherPeerQueueDoesNotBlockDirectSend(int server, int client) {
	MessageQueue queue;
	queue.push(textTo("elsewhere", "z"));
	queue.sendOrPush(server, textTo("client", "now"));
	expect(next(client) == "now", "a reply to an idle peer goes out directly");
	expect(!queue.empty(), "the other peer's queued message is left untouched");
}

// 4) full connected peer: the direct non-blocking send fails (EAGAIN/ENOBUFS), the reply is queued with one
//    wakeup; once the peer reads, sendMany delivers it. A SOCK_SEQPACKET socketpair fills deterministically.
static void fullPeerFallsBackToQueue() {
	int pair[2];
	recordPair(pair);
	char filler[512];
	memset(filler, 'f', sizeof(filler));
	for (;;) {
		if (send(pair[0], filler, sizeof(filler), MSG_DONTWAIT) < 0) {
			break; // EAGAIN/EWOULDBLOCK/ENOBUFS: peer receive and sender buffers are full
		}
	}
	MessageQueue queue;
	int wakes = 0;
	queue.setMessageArrivalNotificationCallback([&] { ++wakes; });
	const char* answer = "fullq-reply";
	size_t answerLen = strlen(answer);
	Message reply(answerLen, 0);
	memcpy(reply.data().data(), answer, answerLen);
	// no setAddress: a connected socket has no peer name; prepareOutgoingHeader nulls the empty address
	queue.sendOrPush(pair[0], std::move(reply));
	expect(wakes == 1, "a full peer fails the direct send and wakes the loop once", wakes, 1);
	expect(!queue.empty(), "the reply is kept for sendMany");
	bool flushed = false;
	for (int pass = 0; pass < 50 && !flushed; ++pass) {
		while (!next(pair[1]).empty()) {
		}
		sendAll(queue, pair[0]);
		flushed = queue.empty();
	}
	expect(flushed, "sendMany retries the full peer without ending the server");
	expect(next(pair[1]) == answer, "the queued reply reaches the peer after it reads");
	expect(queue.empty(), "the queue drained");
	close(pair[0]);
	close(pair[1]);
}

// 5) peer gone / refused: the failed direct send is queued and sendMany owns the error and drop, process stays alive
static void missingPeerFallsBackToSendMany(int server, int client) {
	(void)client;
	MessageQueue queue;
	int wakes = 0;
	queue.setMessageArrivalNotificationCallback([&] { ++wakes; });
	queue.sendOrPush(server, textTo("nobody", "x"));
	expect(wakes == 1 && !queue.empty(), "a refused direct send queues and wakes the loop", wakes, 1);
	expect(sendAll(queue, server), "sendMany handles the missing peer and keeps the server alive");
	expect(queue.empty(), "sendMany drops the refused message");
}

// 6) a descriptor reply: open at the receiver, the sender closes its own fd exactly once via the Message destructor
static void directSendHandsDescriptorToReceiver(int server, int client) {
	int file = someFile();
	int received = -1;
	{
		Message reply(3, 1);
		reply.replaceDescriptors({ file });
		memcpy(reply.data().data(), "fdx", 3);
		reply.setAddress(Address(pathOf("client")));
		MessageQueue queue;
		queue.sendOrPush(server, std::move(reply));
		expect(next(client, &received) == "fdx", "the direct descriptor reply arrives");
		expect(received >= 0 && sameFile(received, file), "the receiver got the sent descriptor");
	}
	expect(!isOpen(file), "the sender closed its descriptor once when the Message was destroyed");
	if (received >= 0) {
		close(received);
	}
}

// 7) a send callback that re-enters the same queue runs after the lock is released: no deadlock
static void reentrantSendCallbackDoesNotHang(int server, int client) {
	MessageQueue queue;
	Message reply = textTo("client", "re");
	int reentries = 0;
	reply.setSendNotificationCallback([&] {
		++reentries;
		queue.push(textTo("client", "more"));
	});
	queue.sendOrPush(server, std::move(reply));
	expect(next(client) == "re", "the direct reply with a re-entrant callback was sent");
	expect(reentries == 1, "the send callback ran once", reentries, 1);
	sendAll(queue, server);
	expect(next(client) == "more", "the re-entrant message was queued and delivered");
}

int main(int argc, char** argv) {
	if (argc != 2) {
		return 2;
	}
	directory = argv[1];
	signal(SIGPIPE, SIG_DFL);
	alarm(30);
	int server = boundSocket("server", true);
	int client = boundSocket("client", false);

#define RUN(test, ...) do { int before = failures; test(__VA_ARGS__); printf("message: %s %s\n", #test, failures == before ? "ok" : "FAIL"); fflush(stdout); } while (0)
#define RUN_IN_CHILD(body) do { int before = failures; inChild(body); printf("message: %s %s\n", #body, failures == before ? "ok" : "FAIL"); fflush(stdout); } while (0)
	RUN(movedDescriptorsStayOpen, server, client);
	RUN(replacedAndGrownDescriptors, server, client);
	RUN(credentialsOfAReceivedMessage, server, client);
	RUN(refusedMessageLeavesTheOthers, server, client);
	RUN(fullPeerKeepsItsReplies, server, client);
	RUN(connectedPeer);
	RUN_IN_CHILD(sendToAClosedPeer);
	RUN_IN_CHILD(receiveFromAClosedPeer);
	RUN_IN_CHILD(receiveAfterAPeerStopsWriting);
	RUN_IN_CHILD(emptyRecordWithADescriptor);
	RUN(emptyDatagramIsAMessage, server, client);
	RUN(refusedMappingKeepsTheClientAlive, server, client);
	RUN(directSendOnEmptyQueueArrivesAtOnce, server, client);
	RUN(queuedSamePeerKeepsOrder, server, client);
	RUN(otherPeerQueueDoesNotBlockDirectSend, server, client);
	RUN(fullPeerFallsBackToQueue);
	RUN(missingPeerFallsBackToSendMany, server, client);
	RUN(directSendHandsDescriptorToReceiver, server, client);
	RUN(reentrantSendCallbackDoesNotHang, server, client);
	if (failures) {
		printf("message: FAILED %d\n", failures);
		return 1;
	}
	printf("message: OK\n");
	return 0;
}
