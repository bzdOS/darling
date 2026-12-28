/*
 * The directory that holds the loader's filesystem RPC socket names.
 *
 * The loader (src/startup/mldr/mldr.c) binds one unix domain socket per guest thread and
 * names it under this directory. The test launcher (tests/launch-dynamic-smoke.c), which
 * runs as root, mounts that directory as an in-memory tmpfs before the server starts, so a
 * busy on-disk /tmp cannot make unlink wait on disk IO while a thread or a process exits.
 * When the tmpfs is not mounted the loader falls back to the legacy on-disk /tmp.
 *
 * Shared by the loader and the launcher the way env_switch.h is: a small host-side header
 * with no guest-only dependencies.
 */
#ifndef DARLING_RPC_SOCKET_DIR_H
#define DARLING_RPC_SOCKET_DIR_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* START_RPC_SOCKET_DIR_CONST */
/* In-memory directory the launcher mounts (tmpfs, size=16m, mode=1777). */
#define DARLING_RPC_SOCKET_DIR "/var/run/darling-rpc"
/* flock file serialising two launchers, so the second cannot stack another tmpfs over the first. */
#define DARLING_RPC_SOCKET_LOCK "/var/run/darling-rpc.lock"
/* Legacy on-disk directory used when the in-memory tmpfs is not mounted. */
#define DARLING_RPC_SOCKET_FALLBACK_DIR "/tmp"
/* Socket basename prefix; the full name is <dir>/<prefix><pid>-<fd>, and the loader sweep parses it. */
#define DARLING_RPC_SOCKET_NAME_PREFIX "darling-mldr-"
/* END_RPC_SOCKET_DIR_CONST */

/* START_RPC_SOCKET_PICK */
/* Contract: darling_rpc_socket_pick_dir answers the directory the loader must bind socket names
 * in. The in-memory directory is used only when a tmpfs is mounted exactly at that path; a missing
 * directory (statfs ENOENT: dir_exists=0, fstype/mntonname NULL) or any other filesystem keeps the
 * legacy /tmp. The facts are injected so the three cases are host-testable without a mount. */
static inline const char* darling_rpc_socket_pick_dir(int dir_exists,
                                                      const char* fstype,
                                                      const char* mntonname) {
    if (dir_exists && fstype != NULL && mntonname != NULL &&
        strcmp(fstype, "tmpfs") == 0 &&
        strcmp(mntonname, DARLING_RPC_SOCKET_DIR) == 0) {
        return DARLING_RPC_SOCKET_DIR;
    }
    return DARLING_RPC_SOCKET_FALLBACK_DIR;
}
/* END_RPC_SOCKET_PICK */

/* START_RPC_SOCKET_NAME */
/* Contract: darling_rpc_socket_name_at builds the one filesystem name for a loader RPC socket:
 * <dir>/darling-mldr-<pid>-<fd>. Bind, close and the process-exit unlink all rebuild the name
 * through here (via rpc_socket_name in mldr.c), so the on-disk format lives in exactly one place. */
static inline void darling_rpc_socket_name_at(char* out, size_t size, const char* dir,
                                              int pid, int fd) {
    snprintf(out, size, "%s/%s%d-%d", dir, DARLING_RPC_SOCKET_NAME_PREFIX, pid, fd);
}
/* END_RPC_SOCKET_NAME */

#endif /* DARLING_RPC_SOCKET_DIR_H */
