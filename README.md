# Task For Pid Escrow Engine

A root daemon giving task_for_pid ports to your ai slop

Root daemon does the privileged `task_for_pid`, hands the task send right back
to whatever non-root thing asked for it. Ask by pid, name or path, get a port
(or all of them). Ports get cached and reused, and dropped when the process
dies (dead-name notification).

Dev box only. SIP off, no entitlement, runs as root.

## Build

```sh
cmake -S . -B build
cmake --build build
```

## Install + run

```sh
sudo cmake --build build --target install
```

Builds, drops `tfpeed` in `/usr/local/libexec`, the plist in
`/Library/LaunchDaemons`, loads and starts it.

### Uninstall

```sh
sudo cmake --build build --target unload
```

## Direct Call

```sh
build/tfpee_client <pid>
build/tfpee_client name <name> [oldest|newest|all]
build/tfpee_client path <path> [oldest|newest|all]
```

By pid, or by exe name / full path. The daemon does the lookup (it's root, it
sees every path). Selector picks when a name matches more than one:

- `oldest` / `newest` by process start time, one task back
- `all` every match, as a `tasks[]` array
- left off, defaults to `newest`

```
build/tfpee_client name Finder
  pid 812 -> port 0x1a03, pid_for_task 812 (match)

build/tfpee_client name mdworker all
3 task(s):
  pid 701 -> port 0x1b03, pid_for_task 701 (match)
  pid 988 -> port 0x1c03, pid_for_task 988 (match)
  pid 990 -> port 0x1d03, pid_for_task 990 (match)
```

## Talking to the daemon

All over XPC, no spawning anything. Connect, send a dict, pull the send right(s)
out of the reply. `xpc_dictionary_copy_mach_send` / `xpc_array_copy_mach_send`
are spi, declare them yourself.

By pid (or swap in `name`/`path` + `select`, same deal):

```c
extern mach_port_t xpc_dictionary_copy_mach_send(xpc_object_t dict, const char *key);

mach_port_t task_for_pid_via_daemon(pid_t pid) {
    xpc_connection_t conn =
        xpc_connection_create_mach_service("com.tfpee", NULL, 0);
    xpc_connection_set_event_handler(conn, ^(xpc_object_t e) { (void)e; });
    xpc_connection_resume(conn);

    xpc_object_t req = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_int64(req, "pid", pid);

    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(conn, req);
    if (xpc_get_type(reply) != XPC_TYPE_DICTIONARY) return MACH_PORT_NULL;
    if (xpc_dictionary_get_int64(reply, "status") != 0) return MACH_PORT_NULL;

    return xpc_dictionary_copy_mach_send(reply, "task");  // real task port, use it
}
```

For `select=all` the reply carries arrays instead:

```c
extern mach_port_t xpc_array_copy_mach_send(xpc_object_t array, size_t index);

xpc_object_t req = xpc_dictionary_create(NULL, NULL, 0);
xpc_dictionary_set_string(req, "name", "mdworker");
xpc_dictionary_set_string(req, "select", "all");

xpc_object_t reply = xpc_connection_send_message_with_reply_sync(conn, req);
xpc_object_t tasks = xpc_dictionary_get_value(reply, "tasks");
xpc_object_t pids  = xpc_dictionary_get_value(reply, "pids");
for (size_t i = 0; i < xpc_array_get_count(tasks); i++) {
    mach_port_t task = xpc_array_copy_mach_send(tasks, i);
    int64_t pid = xpc_array_get_int64(pids, i);
    // vm_read / task_threads / whatever, no sudo on your side
}
```

The port is a normal task send right. `vm_read`, `mach_vm_region`,
`task_threads`, whatever, no sudo on your side.

## Logs

```sh
log stream --predicate 'subsystem == "com.tfpee"' --level debug
```

Or Console.app, filter `subsystem:com.tfpee`.

## No auth yet

The daemon hands a task port to anyone who asks. Root `task_for_pid` + no caller
check = any local process can grab any other process's task port. Fine on a
locked-down research box, nowhere else. Caller check goes here:
[`tfpeed.c:149`](tfpeed.c#L149).

## Protocol

XPC, mach service `com.tfpee`.

ask, one of:

- `{ pid: int64 }`
- `{ name: string, select: string? }` match on exe basename
- `{ path: string, select: string? }` match on full exe path

`select` is `oldest` | `newest` | `all`, defaults to `newest`. `pid` wins if
it's there.

back:

- single (pid, or name/path with oldest/newest): `{ status, pid, task: mach_send }`
- `all`: `{ status, pids: [int64], tasks: [mach_send] }`, parallel arrays
- `status` 0 ok, nonzero means nothing matched or the lookup flopped
