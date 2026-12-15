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

### Self-protection (optional, off by default)

Endpoint Security can make the daemon guard itself: deny any other process
`open`/`mmap` of its on-disk binary, deny anyone grabbing its task port
(`task_for_pid` / `task_read_for_pid`, so nobody turns the daemon on itself),
and deny every signal aimed at it, SIGKILL included (ES vetoes signals before
delivery, so `kill -9` bounces).

On top of the denies it watches the notify side of the same events, so it also
sees things the denies can't stop, like `task_inspect` (no auth veto exists for
it). By default it just logs those touches. Arm the separate kill switch and it
SIGKILLs whatever process touched it instead (see step 4).

None of this runs unless you opt in on both counts: the binary has to be
signed with the ES entitlement, and `TFPEE_PROTECT` has to be set. No env var
means the ES code is never even registered.

1. Sign it. Standalone target, not wired into build or install:

   ```sh
   cmake --build build --target sign
   ```

   Ad-hoc signs with `com.apple.developer.endpoint-security.client`. Order is
   build -> sign -> install, so the signed binary is the one that ships.

2. Turn on `TFPEE_PROTECT`. Either bake it into the plist:

   ```sh
   cmake -S . -B build -DTFPEE_PROTECT=ON
   ```

   (adds an `EnvironmentVariables` block), or set `TFPEE_PROTECT=1` in the env
   if you run `tfpeed` by hand.

3. Arm it at runtime. Still dormant until you post the notification:

   ```sh
   notifyutil -p com.tfpee.protect     # arm
   notifyutil -p com.tfpee.unprotect   # disarm
   ```

   Arm it and the daemon is unkillable until you disarm or reboot. The disarm
   post is the off switch, don't lose it.

4. Kill-on-touch (optional, separate switch). Off by default: touches are only
   logged. Set `TFPEE_KILL` (env, or `-DTFPEE_KILL=ON` in the plist) to make the
   toggle available, then arm it:

   ```sh
   notifyutil -p com.tfpee.kill        # start SIGKILLing anything that touches us
   notifyutil -p com.tfpee.unkill      # back to log-only
   ```

   Only does anything while protection (step 3) is armed. A tool that so much as
   inspects the daemon gets taken out, so don't point your own debugger / sampler
   at it with this on.

Caveats:

- **stat can't be blocked.** ES has no auth event for it, only notify. open and
  mmap are the deniable ones.
- Needs AMFI to honor a self-signed ES entitlement, i.e. `amfi_get_out_of_my_way=1`
  on top of SIP off. Without it `es_new_client` comes back `NOT_ENTITLED` and
  arming just logs an error.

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
[`tfpeed.c:154`](tfpeed.c#L154).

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
