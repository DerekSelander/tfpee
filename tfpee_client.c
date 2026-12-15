//
//  tfpee_client.c
//  tfpee
//
//  Created by @LOLgrep
//
// ask tfpeed for a task port, then poke it to make sure it's real.
// usage: tfpee_client <pid>
//        tfpee_client name <name> [oldest|newest|all]
//        tfpee_client path <path> [oldest|newest|all]

#include <xpc/xpc.h>
#include <mach/mach.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define SERVICE_NAME "com.tfpee"

// spi, the other half of xpc_mach_send_create. pull the send right back out
// of a reply dict / array. not in the public headers.
extern mach_port_t xpc_dictionary_copy_mach_send(xpc_object_t dict, const char *key);
extern mach_port_t xpc_array_copy_mach_send(xpc_object_t array, size_t index);

static void poke(mach_port_t task, int64_t pid) {
    // if it's really a task port the kernel will hand the pid back
    pid_t got = 0;
    kern_return_t kr = pid_for_task(task, &got);
    if (kr != KERN_SUCCESS) {
        printf("  pid %lld -> port 0x%x, pid_for_task failed: %s\n",
               pid, task, mach_error_string(kr));
        return;
    }
    printf("  pid %lld -> port 0x%x, pid_for_task %d %s\n",
           pid, task, got, (got == (pid_t)pid) ? "(match)" : "(MISMATCH)");
}

static void usage(const char *me) {
    fprintf(stderr,
        "usage: %s <pid>\n"
        "       %s name <name> [oldest|newest|all]\n"
        "       %s path <path> [oldest|newest|all]\n", me, me, me);
}

int main(int argc, char **argv) {
    xpc_object_t req = xpc_dictionary_create(NULL, NULL, 0);

    if (argc == 2) {
        xpc_dictionary_set_int64(req, "pid", strtoll(argv[1], NULL, 10));
    } else if (argc >= 3 && (strcmp(argv[1], "name") == 0 || strcmp(argv[1], "path") == 0)) {
        xpc_dictionary_set_string(req, argv[1], argv[2]);
        if (argc >= 4) xpc_dictionary_set_string(req, "select", argv[3]);
    } else {
        usage(argv[0]);
        return 2;
    }

    xpc_connection_t conn =
        xpc_connection_create_mach_service(SERVICE_NAME, NULL, 0);
    xpc_connection_set_event_handler(conn, ^(xpc_object_t e) { (void)e; });
    xpc_connection_resume(conn);

    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(conn, req);
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY) {
        fprintf(stderr, "no dictionary reply (daemon not reachable?)\n");
        return 1;
    }
    if (xpc_dictionary_get_int64(reply, "status") != 0) {
        fprintf(stderr, "daemon came back empty handed\n");
        return 1;
    }

    // "all" comes back as a tasks[] / pids[] pair, everything else is one task
    xpc_object_t tasks = xpc_dictionary_get_value(reply, "tasks");
    if (tasks && xpc_get_type(tasks) == XPC_TYPE_ARRAY) {
        xpc_object_t pids = xpc_dictionary_get_value(reply, "pids");
        size_t cnt = xpc_array_get_count(tasks);
        printf("%zu task(s):\n", cnt);
        for (size_t i = 0; i < cnt; i++)
            poke(xpc_array_copy_mach_send(tasks, i),
                 pids ? xpc_array_get_int64(pids, i) : -1);
    } else {
        mach_port_t task = xpc_dictionary_copy_mach_send(reply, "task");
        if (task == MACH_PORT_NULL) {
            fprintf(stderr, "reply carried no task port\n");
            return 1;
        }
        poke(task, xpc_dictionary_get_int64(reply, "pid"));
    }
    return 0;
}
