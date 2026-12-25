// Host test of darlingserver's user directories: what user-dirs.dirs says, and the entry the guest then gets.
#include "user-dirs.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace fs = std::filesystem;

static int failures = 0;

static void check(bool ok, const char* name)
{
	std::printf("  %s %s\n", ok ? "ok  " : "FAIL", name);
	failures += !ok;
}

static bool says(const std::string& line, const char* expected)
{
	auto value = xdg_user_dir(line, "/users/u", "DESKTOP");
	return expected == nullptr ? !value : value && *value == expected;
}

static bool links(const std::string& entry, const std::string& target)
{
	char held[4096];
	ssize_t length = readlink(entry.c_str(), held, sizeof(held));
	return length > 0 && std::string(held, length) == target;
}

static bool ownDirectory(const std::string& entry)
{
	struct stat status;
	return lstat(entry.c_str(), &status) == 0 && S_ISDIR(status.st_mode);
}

int main()
{
	check(says("XDG_DESKTOP_DIR=\"/abs/path\"\n", "/abs/path"), "absolute path");
	check(says("XDG_DESKTOP_DIR=\"$HOME/Desktop\"\n", "/users/u/Desktop"), "$HOME/ expansion");
	check(says("XDG_DESKTOP_DIR=\"$HOME\"\n", "/users/u"), "$HOME alone");
	check(says("XDG_DESKTOP_DIR=\"$HOME/\"\n", "/users/u/"), "directory switched off");
	check(says("  XDG_DESKTOP_DIR = \"$HOME/spaced\"\n", "/users/u/spaced"), "blanks");
	check(says("XDG_DESKTOP_DIR=\"$HOME/a\\\"b\\\\c\\$d\"\n", "/users/u/a\"b\\c$d"), "escaping");
	check(says("XDG_DESKTOP_DIR=\"\\$HOME/x\"\n", nullptr), "quoted dollar is not HOME");
	check(says("XDG_DESKTOP_DIR=\"/a/$HOME/b\"\n", "/a/$HOME/b"), "HOME only at the start");
	check(says("XDG_DESKTOP_DIR=\"$HOMEWORK/x\"\n", nullptr), "longer variable name");
	check(says("XDG_DESKTOP_DIR=\"relative/path\"\n", nullptr), "relative skipped");
	check(says("XDG_DESKTOP_DIR=\"/open\n", nullptr), "open quote skipped");
	check(says("# XDG_DESKTOP_DIR=\"/no\"\nXDG_DESKTOP_DIR=\"/yes\"\n", "/yes"), "comment skipped");
	check(says("XDG_DESKTOP_DIR=\"/first\"\nXDG_DESKTOP_DIR=\"/second\"\n", "/second"), "last wins");
	check(says("XDG_DESKTOP_DIR=\"/first\"\nXDG_DESKTOP_DIR=\"second\"\n", "/first"), "bad line changes nothing");
	check(says("XDG_DOWNLOAD_DIR=\"/other\"\n", nullptr), "missing name");
	check(says("XDG_DESKTOP_DIR=\"/last\"", "/last"), "no trailing newline");

	char base[] = "/tmp/user-dirs-entry.XXXXXX";
	if (!mkdtemp(base))
		return 2;
	const std::string root = base;
	const std::string host = root + "/host", absent = root + "/absent", entry = root + "/entry";
	const std::string target = "/Volumes/SystemRoot" + host;
	fs::create_directory(host);

	check(place_user_dir(entry, host, target) == 0 && links(entry, target), "link to the host directory");
	check(place_user_dir(entry, host, target) == 0 && links(entry, target), "second start");
	fs::remove(entry);
	fs::create_symlink("/nowhere", entry);
	check(place_user_dir(entry, host, target) == 0 && links(entry, target), "wrong link replaced");
	check(place_user_dir(entry, absent, "/Volumes/SystemRoot" + absent) == 0 && ownDirectory(entry),
		"link to a directory which is gone becomes a directory");
	check(place_user_dir(entry, absent, "/Volumes/SystemRoot" + absent) == 0 && ownDirectory(entry),
		"own directory without a host one");
	check(place_user_dir(entry, host, target) == 0 && links(entry, target), "empty directory gives way");
	fs::remove(entry);
	fs::create_directory(entry);
	std::ofstream(entry + "/file") << "kept";
	check(place_user_dir(entry, host, target) == 0 && ownDirectory(entry) && fs::exists(entry + "/file"),
		"used directory stays");
	check(place_user_dir(root + "/no/entry", host, target) != 0, "failure is told");

	fs::remove_all(root);
	if (failures)
	{
		std::printf("user-dirs: FAILED %d\n", failures);
		return 1;
	}
	std::printf("user-dirs: OK\n");
	return 0;
}
