//
//  tfpeed.c
//  tfpee
//
//  Created by @LOLgrep
//
// root daemon, does the task_for_pid and ships the send right back over xpc.
// SIP off dev box, no entitlement.

#include <xpc/xpc.h>
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/mach_traps.h>
#include <mach/notify.h>
#include <os/log.h>
#include <libproc.h>
#include <sys/proc_info.h>
#include <libgen.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// spi, in libxpc but not the public headers. bumps its own ref, doesn't eat
// ours, so the cached port is still good for the next caller.
extern xpc_object_t xpc_mach_send_create(mach_port_t send);

#define SERVICE_NAME "com.tfpee"
#define MAX_CACHE 256
#define MAX_MATCH 512

// pid -> task send right. good until the dead-name notification says otherwise.
static struct {
    pid_t pid;
    mach_port_t task;   // send right name, also what the dead-name msg hands back
} g_cache[MAX_CACHE];
static int g_cache_len = 0;

static mach_port_t g_notify_port = MACH_PORT_NULL;  // dead-name msgs land here
static os_log_t g_log;  // filter in Console: subsystem:com.tfpee

static mach_port_t cache_find(pid_t pid) {
    for (int i = 0; i < g_cache_len; i++)
        if (g_cache[i].pid == pid) return g_cache[i].task;
    return MACH_PORT_NULL;
}

static void cache_remove_by_task(mach_port_t task) {
    for (int i = 0; i < g_cache_len; i++) {
        if (g_cache[i].task == task) {
            mach_port_deallocate(mach_task_self(), task);
            g_cache[i] = g_cache[--g_cache_len];  // swap-remove
            return;
        }
    }
}

// grab the task port for pid, reusing a cached one. MACH_PORT_NULL on failure.
static mach_port_t task_for(pid_t pid) {
    mach_port_t task = cache_find(pid);
    if (task != MACH_PORT_NULL) {
        os_log_debug(g_log, "cache hit pid=%d port=0x%x", pid, task);
        return task;
    }

    kern_return_t kr = task_for_pid(mach_task_self(), pid, &task);
    if (kr != KERN_SUCCESS) {
        os_log_error(g_log, "task_for_pid(%d) failed: %{public}s", pid, mach_error_string(kr));
        return MACH_PORT_NULL;
    }

    // want a ping when this task dies so we can drop it
    mach_port_t prev = MACH_PORT_NULL;
    kr = mach_port_request_notification(mach_task_self(), task,
                                        MACH_NOTIFY_DEAD_NAME, 0,
                                        g_notify_port, MACH_MSG_TYPE_MAKE_SEND_ONCE,
                                        &prev);
    if (kr != KERN_SUCCESS) {
        os_log_error(g_log, "dead-name request for %d failed: %{public}s", pid, mach_error_string(kr));
        mach_port_deallocate(mach_task_self(), task);
        return MACH_PORT_NULL;
    }
    if (prev != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), prev);

    if (g_cache_len < MAX_CACHE) {
        g_cache[g_cache_len].pid = pid;
        g_cache[g_cache_len].task = task;
        g_cache_len++;
        os_log(g_log, "cached pid=%d port=0x%x (%d entries)", pid, task, g_cache_len);
    } else {
        os_log_error(g_log, "cache full (%d), not tracking pid=%d", MAX_CACHE, pid);
    }
    return task;
}

// eat everything on the notify port. one dead-name msg == one dead cache entry.
static void drain_notifications(void) {
    for (;;) {
        mach_dead_name_notification_t msg;
        mach_msg_return_t r = mach_msg(&msg.not_header, MACH_RCV_MSG | MACH_RCV_TIMEOUT,
                                       0, sizeof(msg), g_notify_port, 0, MACH_PORT_NULL);
        if (r != MACH_MSG_SUCCESS) break;  // timed out, queue's empty
        if (msg.not_header.msgh_id == MACH_NOTIFY_DEAD_NAME) {
            os_log(g_log, "task died, dropping port=0x%x", msg.not_port);
            cache_remove_by_task(msg.not_port);
        }
    }
}

// every pid whose exe matches. by_path: full path, else basename. count out.
static int find_pids(const char *match, bool by_path, pid_t *out, int max) {
    int n = proc_listpids(PROC_ALL_PIDS, 0, NULL, 0);
    if (n <= 0) return 0;
    pid_t *pids = calloc(n, sizeof(pid_t));
    n = proc_listpids(PROC_ALL_PIDS, 0, pids, n * sizeof(pid_t)) / sizeof(pid_t);

    int cnt = 0;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    for (int i = 0; i < n && cnt < max; i++) {
        if (pids[i] <= 0) continue;
        if (proc_pidpath(pids[i], path, sizeof(path)) <= 0) continue;
        const char *cmp = by_path ? path : basename(path);
        if (strcmp(cmp, match) == 0) out[cnt++] = pids[i];
    }
    free(pids);
    return cnt;
}

// process start time in microseconds, for oldest/newest. 0 if we can't tell.
static uint64_t proc_start(pid_t pid) {
    struct proc_bsdinfo bi;
    if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) != sizeof(bi)) return 0;
    return (uint64_t)bi.pbi_start_tvsec * 1000000ull + bi.pbi_start_tvusec;
}

// collapse a match list down to the single oldest or newest pid.
static pid_t pick_one(pid_t *pids, int n, bool oldest) {
    int best = 0;
    for (int i = 1; i < n; i++) {
        uint64_t a = proc_start(pids[i]), b = proc_start(pids[best]);
        if (oldest ? (a < b) : (a > b)) best = i;
    }
    return pids[best];
}

static void handle_request(xpc_object_t msg) {
    if (xpc_get_type(msg) != XPC_TYPE_DICTIONARY) return;

    // TODO: check who's asking before handing out a task port. grab the audit
    // token (xpc_dictionary_get_audit_token), make a SecCode out of it and run
    // SecCodeCheckValidity against a req string (team id / DR). bail if it
    // doesn't match. right now anyone on the box gets whatever they ask for.

    xpc_connection_t remote = xpc_dictionary_get_remote_connection(msg);
    xpc_object_t reply = xpc_dictionary_create_reply(msg);
    if (!reply) return;

    // figure out which pids the caller wants and whether they want them all
    pid_t pids[MAX_MATCH];
    int npids = 0;
    bool as_array = false;
    const char *sel = xpc_dictionary_get_string(msg, "select");  // may be NULL

    if (xpc_dictionary_get_value(msg, "pid")) {
        pids[0] = (pid_t)xpc_dictionary_get_int64(msg, "pid");
        npids = 1;
        os_log(g_log, "request pid=%d", pids[0]);
    } else {
        const char *path = xpc_dictionary_get_string(msg, "path");
        const char *name = xpc_dictionary_get_string(msg, "name");
        const char *match = path ? path : name;
        if (!match) {
            os_log_error(g_log, "request with no pid/name/path");
            xpc_dictionary_set_int64(reply, "status", -1);
            xpc_connection_send_message(remote, reply);
            return;
        }
        npids = find_pids(match, path != NULL, pids, MAX_MATCH);
        os_log(g_log, "request %s=%{public}s select=%{public}s -> %d match",
               path ? "path" : "name", match, sel ? sel : "newest", npids);

        if (sel && strcmp(sel, "all") == 0) {
            as_array = true;  // hand back everything, even if it's one
        } else if (npids > 1) {
            // oldest / newest / default(newest): down to a single pid
            pids[0] = pick_one(pids, npids, sel && strcmp(sel, "oldest") == 0);
            npids = 1;
        }
    }

    if (npids == 0) {
        xpc_dictionary_set_int64(reply, "status", -1);
        xpc_connection_send_message(remote, reply);
        return;
    }

    if (as_array) {
        xpc_object_t tasks = xpc_array_create(NULL, 0);
        xpc_object_t pidarr = xpc_array_create(NULL, 0);
        int ok = 0;
        for (int i = 0; i < npids; i++) {
            mach_port_t t = task_for(pids[i]);
            if (t == MACH_PORT_NULL) continue;
            xpc_array_append_value(tasks, xpc_mach_send_create(t));
            xpc_array_set_int64(pidarr, XPC_ARRAY_APPEND, pids[i]);
            ok++;
        }
        xpc_dictionary_set_value(reply, "tasks", tasks);
        xpc_dictionary_set_value(reply, "pids", pidarr);
        xpc_dictionary_set_int64(reply, "status", ok > 0 ? 0 : -1);
    } else {
        mach_port_t t = task_for(pids[0]);
        if (t != MACH_PORT_NULL) {
            // wrap a fresh send ref for the caller, we keep ours
            xpc_dictionary_set_value(reply, "task", xpc_mach_send_create(t));
            xpc_dictionary_set_int64(reply, "pid", pids[0]);
            xpc_dictionary_set_int64(reply, "status", 0);
        } else {
            xpc_dictionary_set_int64(reply, "status", -1);
        }
    }

    xpc_connection_send_message(remote, reply);
}

int main(void) {
    g_log = os_log_create(SERVICE_NAME, "daemon");
    os_log(g_log, "tfpeed starting, service=%{public}s", SERVICE_NAME);

    // receive right for the dead-name notifications, pumped by a dispatch source
    kern_return_t kr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &g_notify_port);
    if (kr != KERN_SUCCESS) {
        os_log_error(g_log, "cannot allocate notify port: %{public}s", mach_error_string(kr));
        return 1;
    }
    dispatch_source_t src = dispatch_source_create(DISPATCH_SOURCE_TYPE_MACH_RECV,
                                                    g_notify_port, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(src, ^{ drain_notifications(); });
    dispatch_resume(src);

    xpc_connection_t listener =
        xpc_connection_create_mach_service(SERVICE_NAME, dispatch_get_main_queue(),
                                           XPC_CONNECTION_MACH_SERVICE_LISTENER);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;  // some error obj
        xpc_connection_set_event_handler(peer, ^(xpc_object_t msg) {
            if (xpc_get_type(msg) == XPC_TYPE_DICTIONARY) handle_request(msg);
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(listener);

    dispatch_main();
    return 0;
}
