# The chat window and its service

`aios-chat` sends what you write to a program that answers, and shows the answer. That program is
**not part of AIOS**. None is included, started, searched for or downloaded, and none is configured
at first: the window then says so and everything else on the desktop works.

![The chat window while the made-up service of the test answers](images/chat.png)

## Connect one

Anything on this computer that takes JSON by HTTP POST and answers with JSON:

```sh
aios-chatctl set service.endpoint http://127.0.0.1:8080/v1/chat/completions
aios-chatctl test                 # connects, sends no message
aios-chatctl send "Hello"         # one message; the answer goes to standard output
```

or in the window under *Service > Configure...*. To try it without a service, `aios-chat-mock --port 8080`
gives the same made-up answers every time.

## Settings

In `~/.config/aios/chat.json`, below `service`:

| Value | Default | |
|-------|---------|---|
| `endpoint` | empty | `http://127.0.0.1:PORT/PATH`, or `unix:/SOCKET:/PATH` |
| `allow_remote` | `false` | addresses outside this computer are refused until this is on |
| `request` | `messages` | `messages`: the conversation as `role` and `content`; `text`: `{"text": "..."}` |
| `model`, `extra` | empty | sent as `"model"`; further members for every request |
| `stream` | `true` | ask for the answer piece by piece |
| `answer`, `delta` | `/choices/0/message/content`, `/choices/0/delta/content` | where the text is, as a JSON pointer: in a whole answer, in a piece |
| `connect_timeout_ms`, `idle_timeout_ms` | 5000, 60000 | until the request is taken; longest silence |

Words, keys, window size and the longest message are in the same file; the schema describes them.

## What a service must do

Answer `POST` with status 200 and one of:

- `application/json`: one document with the text at `answer`;
- `text/event-stream`: lines `data: {...}` with a piece at `delta`, and `data: [DONE]` at the end;
- `application/x-ndjson`: one document per line, with a piece at `delta`.

Any other status is an error; a text at `/error/message` is shown if there is one.
*Stop* closes the connection, and pieces that arrived stay in the window. A service should then stop
working on the answer. Closing the window ends only its own connection.

A service that speaks something else needs a small program between the two, or another way to
carry requests: [`desktop/chat/transport.h`](../desktop/chat/transport.h) is the interface of the
module `aios/aioshttp` among Qt's plugins, which is loaded with the first message. `ChatAdapter` in
[`desktop/chat/adapter.h`](../desktop/chat/adapter.h) knows no window, and window and command line use
nothing but its signals.

## What is kept

Nothing. The conversation is in the window's memory until you clear or close it, and no program logs
it. With `transcript.save` on, each conversation is written to a file under `~/Documents/Chat` or the
directory you name. Service passwords have no place in these files; for a service that wants one, put
a local proxy in front of it.
