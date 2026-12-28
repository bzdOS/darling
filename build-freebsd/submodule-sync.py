#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/submodule-sync.py
# PURPOSE: put every submodule working tree into the one state the branch describes.
# INTENT: content of a submodule = the commit recorded by the superproject + its patches from
#         patches/series. git computes that tree; nothing else (archives, checksum lists) is a source.
# DEPENDENCIES: git, python3. Called by build-all.sh, build-mldr-only.sh, build-darlingserver.sh,
#         build-stub-data.sh, build-appkit.sh.
#         framework-rebuild-guard.sh asks --key whether the images built from a submodule are current.
# PUBLIC_API: submodule-sync.py [--check] [submodule ...] | --key|--parts <submodule> [submodule ...]
# END_AI_HEADER
"""Sync submodule working trees to <recorded commit> + patches/series.

  submodule-sync.py [--check] [name ...]     name = directory under src/external (default: all)
  submodule-sync.py --key name [name ...]    print the identity of the wanted content, one line per name
                                             in order ("-" when it is no submodule), touch nothing
  submodule-sync.py --parts name [name ...]  print what those identities are made of, touch nothing

--check says what a sync would do (is every commit here, does every patch apply, which files differ)
and touches no working file.

Only files whose content differs are rewritten, so an unchanged tree keeps its mtimes. A submodule
found in the wanted state is remembered by the stat of every file and directory in it; while commit,
patches, HEAD and all those stats stay the same, git is not asked about it again. A missing
commit is fetched from the checkout this tree was cloned from (its local "origin" remote).

Work that the branch does not record is never overwritten and never silently left out of a build:
an edit that is in neither the commit nor the series, or a submodule commit the superproject does
not point to, is an error that names the files or the commit. A file that is back at its content in the
submodule commit (git restore, git checkout) holds no such work: the series is put on it again and a
SUBMODULE-REVERT line names it.
The very first sync of an old tree has
no record of what was put there; it saves the old content under refs/darling/replaced/ and goes on.

A submodule nobody ever checked out is reported as ABSENT and left alone, as git itself does.

Exit 0 when every submodule is in the wanted state, 1 otherwise. Env: DARLING_SRC_DIR.
"""
import concurrent.futures
import fcntl
import hashlib
import json
import os
import shutil
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from spawn_tool import run_tool  # noqa: E402
SRC = os.path.abspath(os.environ.get("DARLING_SRC_DIR") or os.path.dirname(HERE))
PATCHES = os.path.join(SRC, "build-freebsd", "patches")
EXTERNAL = "src/external/"
# The work is one lstat per file. On a host at its vnode limit (kern.maxvnodes) each of them recycles a vnode under
# one kernel lock, so more threads only wait for each other: all submodules took 10 to 18 s with 2, over 60 s with 20.
WORKERS = 2
UNCHANGED = []      # submodules the stamp answered for


class SyncError(Exception):
    pass


# START_GIT
def git(repo, *args, index=None, ok=False):
    """Run git in repo; return stdout. A failure raises SyncError, or returns None when ok=True."""
    env = dict(os.environ, GIT_TERMINAL_PROMPT="0")
    if index:
        env["GIT_INDEX_FILE"] = index
    r = run_tool(["git", "-C", repo, *args], env=env)
    if r.returncode == 0:
        return r.stdout.strip()
    if ok:
        return None
    raise SyncError("git %s: %s" % (" ".join(args[:3]), (r.stderr.strip() or "rc %d" % r.returncode)[-400:]))
# END_GIT


# START_WANTED
def read_series():
    """patches/series as {submodule: [patch file, ...]} in series order."""
    series = {}
    with open(os.path.join(PATCHES, "series")) as f:
        for line in f:
            if not line.strip() or line.startswith("#"):
                continue
            sub, patch = line.split()[:2]
            path = os.path.join(PATCHES, patch)
            if not os.path.isfile(path):
                raise SyncError("series names %s, there is no such file" % patch)
            series.setdefault(sub, []).append(path)
    return series


def tree_entries(repo, tree):
    """(files, {path: commit} of the submodules) of a tree."""
    files, links = [], {}
    for record in git(repo, "ls-tree", "-r", "-z", tree).split("\0"):
        if record:
            meta, path = record.split("\t", 1)
            if meta.startswith("160000 "):
                links[path] = meta.split()[2]
            else:
                files.append(path)
    return files, links


def gitlinks(repo):
    """{path: commit} of the submodules recorded in the index."""
    links = {}
    for line in git(repo, "ls-files", "-s").splitlines():
        if line.startswith("160000 "):
            meta, path = line.split("\t", 1)
            links[path] = meta.split()[1]
    return links


def content_key(commit, patches):
    """Identity of commit + patches: equal keys mean equal content."""
    digest = hashlib.sha256(commit.encode())
    for patch in patches:
        with open(patch, "rb") as f:
            digest.update(hashlib.sha256(f.read()).digest())
    return digest.hexdigest()


def wanted_tree(repo, commit, patches, scratch):
    """Tree of commit with patches applied in order, built in a scratch index."""
    git(repo, "read-tree", commit, index=scratch)
    for patch in patches:
        if git(repo, "apply", "--cached", patch, index=scratch, ok=True) is not None:
            continue
        name = os.path.basename(patch)
        if git(repo, "apply", "--cached", "--reverse", "--check", patch, index=scratch, ok=True) is not None:
            raise SyncError("%s is already part of commit %s: drop its line from patches/series" % (name, commit[:9]))
        try:
            git(repo, "apply", "--cached", "--check", patch, index=scratch)
        except SyncError as e:
            raise SyncError("%s does not apply to commit %s: %s" % (name, commit[:9], e))
    return git(repo, "write-tree", index=scratch)
# END_WANTED


# START_KEYS
def print_keys(names):
    """One line per name: the gitlinks and the series are read once for all of them."""
    if not names:
        raise SyncError("--key needs a submodule name")
    links, series = gitlinks(SRC), read_series()
    for name in names:
        path = EXTERNAL + name
        print(content_key(links[path], series.get(name, [])) if path in links else "-")
    unknown = [n for n in names if EXTERNAL + n not in links]
    if unknown:
        raise SyncError("not a submodule under src/external: " + ", ".join(unknown))
    return 0
# END_KEYS


# START_PARTS
def print_parts(names):
    """What a key is made of, one "path identity" line each: the commit, then every patch of the series."""
    if not names:
        raise SyncError("--parts needs a submodule name")
    links, series = gitlinks(SRC), read_series()
    unknown = [n for n in names if EXTERNAL + n not in links]
    if unknown:
        raise SyncError("not a submodule under src/external: " + ", ".join(unknown))
    for name in names:
        print(EXTERNAL + name, links[EXTERNAL + name])
        for patch in series.get(name, []):
            with open(patch, "rb") as f:
                print(os.path.relpath(patch, SRC), hashlib.sha256(f.read()).hexdigest())
    return 0
# END_PARTS


# START_REPOSITORY
def ensure_repository(worktree, gitdir, commit, mirror):
    """Make worktree a repository that holds commit, fetching it from the mirror when absent.

    False: nobody ever checked this submodule out, neither here nor in the mirror (git's "-" status).
    """
    here = os.path.isdir(worktree) and git(worktree, "rev-parse", "--show-prefix", ok=True) == ""
    if here and git(worktree, "cat-file", "-e", commit + "^{commit}", ok=True) is not None:
        return True
    known = here and git(worktree, "rev-parse", "-q", "--verify", "HEAD^{commit}", ok=True)
    in_mirror = os.path.isdir(mirror) and git(mirror, "--git-dir=.", "rev-parse", "-q", "--verify", "HEAD^{commit}", ok=True)
    if not known and not in_mirror:
        return False
    if not here:
        os.makedirs(worktree, exist_ok=True)
        os.makedirs(os.path.dirname(gitdir), exist_ok=True)
        git(worktree, "init", "-q", "--separate-git-dir", gitdir, ".")
    if in_mirror:
        git(worktree, "fetch", "-q", "--no-tags", mirror, commit, ok=True)
    if git(worktree, "cat-file", "-e", commit + "^{commit}", ok=True) is None:
        raise SyncError("commit %s is neither here nor in %s: push it there" % (commit, mirror))
    return True
# END_REPOSITORY


# START_STAMP
# The stamp stands for one full check: "with these stats the worktree held tree T of key K at HEAD H". A write,
# a restored mtime included, moves ctime; a new, removed or renamed entry moves the mtime of its directory.
def gitdir_of(worktree):
    dot = os.path.join(worktree, ".git")
    if os.path.isdir(dot):
        return dot
    with open(dot) as f:
        line = f.read().strip()
    if not line.startswith("gitdir: "):
        raise ValueError(dot)
    return os.path.realpath(os.path.join(worktree, line[len("gitdir: "):]))


def head_of(worktree, real):
    with open(os.path.join(real, "HEAD")) as f:
        line = f.read().strip()
    return git(worktree, "rev-parse", "-q", "--verify", "HEAD^{commit}", ok=True) if line.startswith("ref:") else line


def stat_digest(worktree, paths):
    """(digest of the stats of paths, newest ctime among them)."""
    digest, newest, prefix = hashlib.sha256(), 0, worktree + "/"
    for path in paths:
        st = os.lstat(prefix + path)
        newest = max(newest, st.st_ctime_ns)
        digest.update(b"%d %d %d %d %d\n" % (st.st_mode, st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns))
    return digest.hexdigest(), newest


def directories(worktree, nested):
    """Every directory, the ones without a tracked file too: a file added to any of them moves only its mtime."""
    found, todo = ["."], [""]
    while todo:
        top = todo.pop()
        with os.scandir(os.path.join(worktree, top)) as entries:
            for entry in entries:
                path = top + entry.name
                if entry.name != ".git" and path not in nested and entry.is_dir(follow_symlinks=False):
                    found.append(path)
                    todo.append(path + "/")
    return found


def time_on_disk(real):
    """The time the filesystem gives a file written now: its own clock and granularity, not ours."""
    probe = os.path.join(real, "darling-sync.probe")
    with open(probe, "w") as f:
        f.write("probe")
    written = os.lstat(probe).st_ctime_ns
    os.unlink(probe)
    return written


def unchanged(worktree, commit, key):
    """{path: commit} of the nested submodules when nothing moved since the last full check, else None."""
    try:
        real = gitdir_of(worktree)
        with open(os.path.join(real, "darling-sync.stamp"), "rb") as f:
            first, _, names = f.read().partition(b"\n")
        stamp = json.loads(first)
        with open(os.path.join(real, "darling-sync.json")) as f:
            state = json.load(f)
        if stamp["key"] != key or state["key"] != key or stamp["tree"] != state["tree"]:
            return None
        if head_of(worktree, real) != commit or stat_digest(worktree, os.fsdecode(names).split("\0"))[0] != stamp["stat"]:
            return None
        return stamp["nested"]
    except (OSError, ValueError, KeyError):
        return None     # no stamp, or a recorded file is gone: the full check answers


def remember(worktree, real, key, tree, files, nested, checked_from):
    """Record the stats after a full check that began at checked_from (time_on_disk)."""
    try:
        paths = [*directories(worktree, nested), *files]
        digest, newest = stat_digest(worktree, paths)
        if newest >= checked_from:
            return      # written while it was checked (by this sync too): the next run checks again
        stamp = os.path.join(real, "darling-sync.stamp")
        with open(stamp + ".new", "wb") as f:
            f.write(json.dumps({"key": key, "tree": tree, "stat": digest, "nested": nested}).encode() + b"\n")
            f.write(os.fsencode("\0".join(paths)))
        os.replace(stamp + ".new", stamp)
    except (OSError, UnicodeError):
        pass            # without a stamp every run does the full check
# END_STAMP


# START_REVERT_LINES
# Contract: a file which the last sync left patched and which holds the content of that sync's commit now was put
# back outside this script (git restore, git checkout). It is no unrecorded work, so the sync goes on and puts the
# series on it again; the line says that it happened. A file that a new patch is about to change for the first time
# held the commit's content all along and is not named: the comparison is with the last sync, not with the new series.
def revert_lines(name, worktree, have, state, check):
    """One line that names the files put back to their commit content since the last sync, or nothing."""
    before = state["head"] + "^{tree}"
    patched = set(changed_files(worktree, before, state["tree"]))
    back = sorted(patched - set(changed_files(worktree, before, have)))
    if not back:
        return []
    how = "the next sync puts the series on them again" if check else "the series is put on them again"
    return ["SUBMODULE-REVERT %s: %s back at commit %s; %s" % (name, some(back), state["head"][:9], how)]
# END_REVERT_LINES


# START_SYNC_ONE
def sync_one(name, worktree, gitdir, commit, patches, mirror, check):
    """Bring one submodule (and the submodules inside it) to commit + patches; return report lines."""
    key = content_key(commit, patches)
    nested = unchanged(worktree, commit, key)
    if nested is not None:
        UNCHANGED.append(name)
        return sync_nested(name, worktree, gitdir_of(worktree), nested, mirror, check)
    if not ensure_repository(worktree, gitdir, commit, mirror):
        return ["ABSENT %s: never checked out here or in the mirror, left as it is" % name]
    real = git(worktree, "rev-parse", "--absolute-git-dir")
    state_file, applied, scratch = (os.path.join(real, "darling-sync" + s) for s in (".json", ".index", ".scratch"))
    state = {}
    if os.path.exists(state_file) and os.path.exists(applied):
        with open(state_file) as f:
            state = json.load(f)

    try:
        want = state["tree"] if state.get("key") == key else wanted_tree(worktree, commit, patches, scratch)
        files, nested = tree_entries(worktree, want)
        checked_from = time_on_disk(real)
        have = content_on_disk(worktree, want, nested, state, applied, scratch)
        head = git(worktree, "rev-parse", "-q", "--verify", "HEAD^{commit}", ok=True)
        reverted = []
        if state:
            reverted = revert_lines(name, worktree, have, state, check)
            refuse_unrecorded_work(worktree, commit, want, have, head, state)
        if check:
            differs = changed_files(worktree, have, want)
            report = reverted + (["DIFFERS %s from %s: %s" % (name, commit[:9], some(differs))] if differs else [])
        else:
            report = reverted + move_worktree(name, worktree, commit, want, have, head, state, scratch)
            with open(state_file + ".new", "w") as f:
                json.dump({"key": key, "tree": want, "head": commit}, f)
            os.replace(scratch, applied)
            os.replace(state_file + ".new", state_file)
        if have == want and (not check or head == commit and state.get("key") == key):
            remember(worktree, real, key, want, files, nested, checked_from)
    finally:
        for leftover in (scratch, scratch + ".lock"):
            if os.path.exists(leftover):
                os.unlink(leftover)
    return report + sync_nested(name, worktree, real, nested, mirror, check)


def sync_nested(name, worktree, real, nested, mirror, check):
    report = []
    for path, sha in nested.items():
        report += sync_one(name + "/" + path, os.path.join(worktree, path), os.path.join(real, "modules", path),
                           sha, [], os.path.join(mirror, "modules", path), check)
    return report


def content_on_disk(worktree, want, nested, state, applied, scratch):
    """Tree of the files that are on disk now; scratch becomes its index.

    Starts from the index of the last sync: only files with a changed stat are hashed again.
    """
    if state:
        shutil.copy2(applied, scratch)     # with its mtime: git rehashes files as new as their index
    else:
        git(worktree, "read-tree", want, index=scratch)
    git(worktree, "add", "-A", ".", index=scratch)
    for path, sha in nested.items():
        git(worktree, "update-index", "--add", "--cacheinfo", "160000,%s,%s" % (sha, path), index=scratch)
    return git(worktree, "write-tree", index=scratch)


def changed_files(worktree, old, new):
    return [] if old == new else git(worktree, "diff-tree", "-r", "--name-only", old, new).splitlines()


def some(names):
    return ", ".join(names[:8]) + (" and %d more" % (len(names) - 8) if len(names) > 8 else "")


def refuse_unrecorded_work(worktree, commit, want, have, head, state):
    """Raise if moving have -> want would drop work done since the last sync that no commit holds."""
    edited = set(changed_files(worktree, state["tree"], have))
    edited &= set(changed_files(worktree, state["head"] + "^{tree}", have))     # the rest is in the commit already
    lost = sorted(edited & set(changed_files(worktree, have, want)))
    if lost:
        raise SyncError("edits that the branch does not record (commit them in the submodule and stage it in the "
                        "superproject, or add a patch to patches/series): " + some(lost))
    if head and head not in (commit, state["head"]) \
            and git(worktree, "merge-base", "--is-ancestor", head, commit, ok=True) is None:
        raise SyncError("submodule commit %s is not recorded by the branch, which points to %s: stage the submodule "
                        "in the superproject or check out the recorded commit" % (head[:9], commit[:9]))


def move_worktree(name, worktree, commit, want, have, head, state, scratch):
    """Rewrite the files that differ between have and want; HEAD and the index go to commit."""
    report = []
    if have != want:
        changed = changed_files(worktree, have, want)
        if not state and git(worktree, "ls-tree", have):
            ref = "refs/darling/replaced/" + time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
            saved = git(worktree, "-c", "user.name=submodule-sync", "-c", "user.email=submodule-sync@localhost",
                        "commit-tree", have, "-m", "content before the first sync", *(["-p", head] if head else []))
            git(worktree, "update-ref", ref, saved)
            report.append("SAVED %s: previous content is %s" % (name, ref))
        git(worktree, "read-tree", "-m", "-u", have, want, index=scratch)
        report.append("SYNCED %s to %s: %s" % (name, commit[:9], some(changed)))
    if head != commit:
        git(worktree, "update-ref", "--no-deref", "HEAD", commit)
        git(worktree, "read-tree", commit)
    return report
# END_SYNC_ONE


# START_MAIN
def reexec_as_owner():
    """Under sudo run as the owner of the tree: root-owned files in it break the next build."""
    owner = os.stat(SRC).st_uid
    if os.getuid() == 0 and owner != 0:
        import pwd
        os.execvp("sudo", ["sudo", "-u", pwd.getpwuid(owner).pw_name, "DARLING_SRC_DIR=" + SRC,
                           sys.executable, os.path.abspath(__file__), *sys.argv[1:]])


def main(argv):
    if "-h" in argv or "--help" in argv:
        print(__doc__)
        return 0
    if argv[:1] == ["--key"]:
        reexec_as_owner()   # git refuses a tree of another user, and a build asks as root
        return print_keys(argv[1:])
    if argv[:1] == ["--parts"]:
        reexec_as_owner()
        return print_parts(argv[1:])
    check = "--check" in argv
    names = [a for a in argv if a != "--check"]
    reexec_as_owner()
    started = time.time()
    common = git(SRC, "rev-parse", "--path-format=absolute", "--git-common-dir")
    lock = open(os.path.join(common, "darling-sync.lock"), "w")
    fcntl.flock(lock, fcntl.LOCK_EX)
    origin = git(SRC, "config", "remote.origin.url", ok=True) or ""
    links = {p[len(EXTERNAL):]: c for p, c in gitlinks(SRC).items() if p.startswith(EXTERNAL)}
    series = read_series()
    unknown = [n for n in list(series) + names if n not in links]
    if unknown:
        raise SyncError("not a submodule under src/external: " + ", ".join(sorted(set(unknown))))
    todo = names or sorted(links)
    failed = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=WORKERS) as pool:
        runs = {n: pool.submit(sync_one, n, os.path.join(SRC, EXTERNAL, n), os.path.join(common, "modules", EXTERNAL, n),
                               links[n], series.get(n, []), os.path.join(origin, ".git", "modules", EXTERNAL, n), check)
                for n in todo}
        for n, run in runs.items():
            try:
                for line in run.result():
                    print(line)
            except (SyncError, OSError) as e:
                failed += 1
                print("FAIL %s: %s" % (n, e))
    print("SUBMODULE-SYNC %s submodules=%d patches=%d failed=%d unchanged=%d seconds=%.1f" % (
        "FAIL" if failed else "ok", len(todo), sum(len(series.get(n, [])) for n in todo), failed, len(UNCHANGED),
        time.time() - started))
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except SyncError as e:
        print("SUBMODULE-SYNC FAIL %s" % e)
        sys.exit(1)
# END_MAIN
