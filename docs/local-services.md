# Local services

One process of a user offers operations, other processes of the same user call them.
`aios/service.h` is the offering side, `aios/client.h` the using side; both are part of
`libaios` on Linux. Python has them as `aios.Service` and `aios.Client`.

This is optional. An application that uses the runtime inside its own process
([external-integration.md](external-integration.md)) needs neither a socket nor another process,
and nothing here is started unless somebody calls `aios_service_create`.

## When it is worth it

| Situation | Use |
|---|---|
| The code can be linked, or loaded, into the process that needs it | the runtime directly |
| A program with a life of its own (a model server, an indexer) is to be used by the desktop | a service |
| A crash on one side must not end the other | a service |
| Large data that both sides read | one process, and a shared resource; see "Not included" |

A call through a socket costs tens of microseconds, one within the process a fraction of that
([integration-performance.md](integration-performance.md) has the figures).

## Offering a service

```c
static int serve(void *user, aios_call *call, aios_lane_view *lane) {
    aios_call_info c;
    if (aios_call_describe(call, &c) != AIOS_OK || c.operation != 1) return -1;
    int rc = aios_call_answer(call, 0, c.data, c.bytes);
    return rc == AIOS_BUSY ? AIOS_TASK_DEFER : rc;   /* full: run again when there is room */
}
aios_service *service;
aios_service_config config = {.name = "echo", .serve = serve};
aios_service_create(&parts, &config, &service);      /* parts of any instance */
```

* **A connection is a context.** It is admitted when the peer has introduced itself, with a budget
  that holds all it will ever need: a place for each message, the queue of unsent answers, and
  `private_bytes` for the application. Nothing is allocated for it later. `connected` may attach
  a state to the context (`aios_context_set_state`), `disconnected` takes it away again.
* **A call is a request.** It runs on a lane that the runtime grants, under the same entitlement as
  everything else in the process. No lane granted: it waits, and the peer can ask and is told so.
* **An answer never blocks a lane.** `aios_call_answer` returns `AIOS_BUSY` when the peer does not
  keep up. The function then returns `AIOS_TASK_DEFER`; it is called again when half of the queue
  is free. `aios_call_set_state` remembers how far it had got.
* **Every accepted call ends once**, with `ended` telling what became of it, also if it never ran.
* It costs one thread, which sleeps until something arrives.

Who owns what:

| | Allocated by | Freed by |
|---|---|---|
| Message of a call | the service, at admission | the service; valid until the call has ended |
| Answer | the application | the application, at once: `aios_call_answer` copies |
| State of a call | the application | the application, in `ended` |
| State of a connection | the application | the application, in `disconnected` |
| Blocks allocated in the connection's context | the application | the application, or the runtime when the context is retired |

## Using a service

```c
char why[200]; aios_client *client; aios_client_event e; uint64_t id;
if (aios_client_connect(&(aios_client_config){.service = "echo"}, &client, why, sizeof why) != AIOS_OK)
    return puts(why);
aios_client_call(client, 1, "hello", 5, 0, &id);
while (aios_client_next(client, UINT64_MAX, &e) == AIOS_OK && e.type != AIOS_CLIENT_END)
    fwrite(e.data, 1, e.bytes, stdout);
aios_client_close(client);
```

The using side has no thread and needs no runtime. With an event loop, wait for the descriptor and
then call `aios_client_next` with no timeout until it says `AIOS_BUSY`.

The end of a call has an outcome:

| Outcome | Did it run? | code |
|---|---|---|
| `DONE` | yes | 0 |
| `FAILED` | yes | chosen by the service, negative |
| `CANCELLED` | perhaps partly | |
| `EXPIRED` | perhaps partly: longer than the service allows, waiting included | |
| `REFUSED` | no | an `aios_status` |
| `LOST` | **unknown**: the connection ended first | 0 |

Nothing is repeated automatically. After `LOST` only the application knows whether calling again
does harm. Neither does the library reconnect; `aios_client_connect` again is all it takes when a
service has been restarted.

## Finding services

A service `NAME` is the socket `$XDG_RUNTIME_DIR/aios/services/NAME.sock`. That directory is the
registry: there is no list kept anywhere else, no daemon, and nothing on a network is searched.
What a service is called, what it can do and how it is doing it says itself when somebody connects.

```console
$ aiosctl services
NAME                 STATE                  CONNECTIONS  TITLE
demo                 ready                  0 of 2       Echo service of aiosctl demo
$ aiosctl service demo
$ aiosctl call demo 1 hello
```

`aiosctl demo` offers one to try. A socket elsewhere can be used by its absolute path. A name belongs
to the process that holds a lock on `NAME.lock`; the kernel releases it when the process ends, however
that happens, and whoever takes the name next removes the old socket.

## Who may connect

The directory has mode 0700 and the socket 0600. Besides, both sides ask the kernel who the other one
is (`SO_PEERCRED`) and go on only if it is the same user or root. The service learns user, group and
process number of each peer. Every process of the user counts as that user: this is no protection
against other programs the user has started, and messages are not encrypted.

## Protocol, version 1

A stream of frames over a Unix stream socket. Every number is little-endian. A frame is 24 bytes and
what follows them:

| Offset | Size | |
|---|---|---|
| 0 | 4 | bytes after the head |
| 4 | 4 | type |
| 8 | 8 | number of the call |
| 16 | 4 | value |
| 20 | 4 | extra |

| Type | From | Number | Value | Extra | After the head |
|---|---|---|---|---|---|
| 1 `HELLO` | peer | 0 | 0 | 0 | `AIOS`, lowest version, highest version, longest piece wanted (0: any); 4 bytes each |
| 2 `WELCOME` | service | 0 | version chosen | 0 | 184 bytes, below |
| 3 `REFUSE` | service | 0 | `aios_status` | 0 | `AIOS`, lowest, highest version, and up to 160 bytes of text; the connection ends |
| 4 `CALL` | peer | chosen by the peer | operation | 0 | the message |
| 5 `CANCEL` | peer | of the call | 0 | 0 | |
| 6 `PIECE` | service | of the call | kind | 0 | part of the answer |
| 7 `END` | service | of the call | outcome | code | |
| 8 `ASK` | peer | any | 0 | 0 | |
| 9 `STATE` | service | that of the question | 0 | 0 | 24 bytes, below |

`STATE`: condition (1 ready, 2 waiting, 3 closing), lanes granted, connections, their limit, unfinished
calls, 0; 4 bytes each. `WELCOME`: `AIOS`, version, longest message, longest piece, calls at once, 0 (4
bytes each), capabilities (8), the 24 bytes of `STATE`, name (33), title (65) and software (30), padded
with zeros.

Rules:

* `HELLO` comes first and within two seconds. The service chooses the highest version both know, or
  refuses with `AIOS_FOREIGN` and says which it knows. Within a version, nothing changes its meaning;
  whatever is added gets a new one.
* Numbers of calls rise. A peer has at most as many unfinished calls as `WELCOME` allows.
* For each `CALL` there is exactly one `END`, and no `PIECE` after it. Calls overlap, so frames of
  different calls may alternate.
* `CANCEL` of a call that has ended is no error: the two may have crossed.
* Anything else (an unknown type, a message that is too long, too many calls, a number that does
  not rise) ends the connection, with a `REFUSE` if one can still be sent.
* Backpressure is that of the socket. The service stops reading when the answers of a connection are
  not taken, and so finally the peer cannot send. It never delays another connection.
* Closing the socket, or its writing half, is the way to leave. Unfinished calls are cancelled.

Limits: 256 connections and 64 calls each at most, messages of up to 16 MiB; the service says less if
it wants to. Everything a peer can make the service store is allocated when it is admitted.

## When something goes wrong

| Event | For the peer | For the service |
|---|---|---|
| The service is not running | `connect`: `AIOS_REFUSED` at once | |
| It has no capacity for another context | `connect`: `AIOS_REFUSED`, "no capacity" | existing connections stay |
| It stood still (stopped, or the machine slept), so that its last measurement is out of date | `connect` waits for the next one, at most two seconds | |
| All connections are taken | `connect`: `AIOS_BUSY` | |
| Entitlement falls to zero | calls wait; `STATE` says "waiting" | contexts, messages and queued answers stay; work goes on where it stopped |
| The service is closed | accepted calls finish, new ones end as `REFUSED`, then `AIOS_REFUSED` | |
| The service crashes or is killed | each open call ends as `LOST` | the name is free at once |
| The service hangs | no answer to `ask`; the peer decides how long to wait | |
| The peer crashes or leaves | | its calls are cancelled, its context retired |
| The peer does not read | | its own answers are deferred, nobody else's |

## Not included

* **Shared memory between processes.** It would need a lifetime for mappings, a way to take them back
  from a process that has died, and validation of whatever is read from memory another process can
  still write. Messages through the socket are copied twice; [integration-performance.md](integration-performance.md) shows
  what that costs. As long as no application is limited by it, the simpler contract is worth more.
* **Handles.** An `aios_drone`, a resource or a reference means nothing in another process, and the
  protocol has no field for one. What a peer can name is its own calls, by number.
* **A network listener, encryption, other users.** A service that wants to be reached over a network
  has its own server for that, with its own authentication.
* **A daemon that starts services.** `systemd --user`, a session's autostart or the application itself do.
