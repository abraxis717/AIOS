# The chat window and its service

`aios-chat` sends what you write to a program that answers, and shows the answer. That program is
**not part of AIOS**. None is included, started, searched for or downloaded, and none is configured
at first: the window then says so and everything else on the desktop works.

![The chat window while the made-up service of the test answers](images/chat.png)

## Connect one

Anything on this computer that takes JSON by HTTP POST and answers with JSON, or a
[local service](local-services.md) of AIOS, by its name:

```sh
aios-chatctl set service.endpoint http://127.0.0.1:8080/v1/chat/completions
aios-chatctl set service.endpoint service:NAME     # `aiosctl services` lists those that run
aios-chatctl test                 # connects, sends no message
aios-chatctl status               # the same, with what the service says of itself and what is configured
aios-chatctl send "Hello"         # one message; the answer goes to standard output
aios-chatctl validate             # what is wrong in the file, if anything
aios-chatctl reset                # back to no service; the file is kept as a backup
```

or in the window under *Service > Configure...*. To try it without a service, two programs give the same
made-up answers every time: `aios-chat-mock --port 8080` over HTTP, and
[`examples/python_consumer/chat.py`](../examples/python_consumer/chat.py) as a local service.

| | HTTP | `service:NAME` |
|---|---|---|
| Who can be reached | any program with a small web server | programs that use `libaios` or its protocol |
| Who can connect | every user of this computer, for a TCP port | this user only, checked by both sides |
| Found by | its address | its name, wherever it runs |
| Says about itself | that it listens | title, version, whether it has capacity at present |
| Under a memory shortage | up to the service | its work waits without a lane and goes on afterwards |

## Settings

In `~/.config/aios/chat.json`, below `service`:

| Value | Default | |
|-------|---------|---|
| `endpoint` | empty | `http://127.0.0.1:PORT/PATH`, `unix:/SOCKET:/PATH`, or `service:NAME` |
| `allow_remote` | `false` | addresses outside this computer are refused until this is on |
| `request` | `messages` | `messages`: the conversation as `role` and `content`; `text`: `{"text": "..."}` |
| `model`, `extra` | empty | sent as `"model"`; further members for every request |
| `stream` | `true` | ask for the answer piece by piece |
| `answer`, `delta` | `/choices/0/message/content`, `/choices/0/delta/content` | where the text is, as a JSON pointer: in a whole answer, in a piece |
| `progress` | `/progress` | where words about the progress are, if a line has no piece; shown below the conversation |
| `connect_timeout_ms`, `idle_timeout_ms` | 5000, 60000 | until the request is taken; longest silence |

Words, keys, window size and the longest message are in the same file; the schema describes them.

## What a service must do

### Over HTTP

Answer `POST` with status 200 and one of:

- `application/json`: one document with the text at `answer`;
- `text/event-stream`: lines `data: {...}` with a piece at `delta`, and `data: [DONE]` at the end;
- `application/x-ndjson`: one document per line, with a piece at `delta`.

Any other status is an error; a text at `/error/message` is shown if there is one.
### As a local service

Set bit 0 among the `capabilities`; without it the chat says that the service offers no conversation.
Operation 1 is a request. Its message is the JSON document that HTTP would carry in the body. The answer
comes in pieces of these kinds:

| Kind | |
|---|---|
| 0 | lines as in `application/x-ndjson` above. A piece may hold several, or a part of one; what counts are the line ends |
| 1 | one document with the text at `answer`, in one or more pieces: for `"stream": false`, or if the service cannot do anything else |
| 2 | why it is going to fail, in plain words, before the call ends as failed |

A call that ends as done is a complete answer. The chat makes one connection per request and closes it to give
up, which cancels the call. `connections` is therefore the number of conversations at the same time.

### Either way

*Stop* closes the connection, and pieces that arrived stay in the window. A service should then stop
working on the answer. Closing the window ends only its own connection. Nothing is sent a second time by
itself: after a failure the next message is a new request, and that is also all it takes to go on with a
service that has been started again.

| What happens to the service | What the window says |
|---|---|
| not running | `no service answers at ...` |
| no capacity for another connection, or all are taken | the reason that the service gives |
| takes the request while no lane is granted to it | `The service waits for capacity`, then the answer, or `did not answer in time` after `idle_timeout_ms` |
| hangs | `the service did not answer in time`, after `connect_timeout_ms` |
| ends within an answer | `the connection was lost within the answer` |
| speaks another version of the protocol | which ones it speaks, and which the chat does |

The window never waits for any of this itself.

A service that speaks something else needs a small program between the two, or another way to
carry requests: [`desktop/chat/transport.h`](../desktop/chat/transport.h) is the interface of the
modules `aios/aioshttp` and `aios/aiosservice` among Qt's plugins. The one that the endpoint asks for is
loaded with the first message. `ChatAdapter` in
[`desktop/chat/adapter.h`](../desktop/chat/adapter.h) knows no window, and window and command line use
nothing but its signals.

## What is kept

Nothing. The conversation is in the window's memory until you clear or close it, and no program logs
it. With `transcript.save` on, each conversation is written to a file under `~/Documents/Chat` or the
directory you name. Service passwords have no place in these files; for a service that wants one, put
a local proxy in front of it.
