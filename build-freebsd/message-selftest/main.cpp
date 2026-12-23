// Host test of darlingserver's Message and MessageQueue, linked with the server's own message.cpp and driven through
// real unix sockets. Built and run by run.sh.
#include <darlingserver/message.hpp>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
	queue.push(Message(16, 0));
	sendAll(queue, pair[0]);
	expect(queue.empty(), "a message to a closed peer is dropped");
	close(pair[0]);
}

int main(int argc, char** argv) {
	if (argc != 2) {
		return 2;
	}
	directory = argv[1];
	signal(SIGPIPE, SIG_IGN);
	alarm(30);
	int server = boundSocket("server", true);
	int client = boundSocket("client", false);

#define RUN(test, ...) do { int before = failures; test(__VA_ARGS__); printf("message: %s %s\n", #test, failures == before ? "ok" : "FAIL"); fflush(stdout); } while (0)
	RUN(movedDescriptorsStayOpen, server, client);
	RUN(replacedAndGrownDescriptors, server, client);
	RUN(credentialsOfAReceivedMessage, server, client);
	RUN(refusedMessageLeavesTheOthers, server, client);
	RUN(fullPeerKeepsItsReplies, server, client);
	RUN(connectedPeer);
	if (failures) {
		printf("message: FAILED %d\n", failures);
		return 1;
	}
	printf("message: OK\n");
	return 0;
}
