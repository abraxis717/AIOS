"""A Python program that offers a service, and one that uses it.

    service.py serve [NAME]        until Ctrl-C
    service.py ask [NAME] [TEXT]

The answer is a generator: each piece goes out when it is ready, and a peer that does not
keep up holds back only its own call. docs/local-services.md has the protocol, which a C
or Rust program speaks as well.
"""
import signal
import sys

import aios

WORDS = 1           # the operation; kind 0: a word of the answer, kind 1: how many so far


def words(call):
    if call.operation != WORDS:
        raise aios.Error("no such operation", -1)
    for number, word in enumerate(call.data.split(), 1):
        yield word[::-1] + b" "
        yield 1, b"%d" % number


def serve(name):
    with aios.Runtime() as runtime:
        with aios.Service(runtime, name, words, title="Turns words around", connections=2,
                          ended=lambda call, outcome: print("call", call.id, outcome.name, flush=True)):
            print(name, "is offered", flush=True)
            signal.sigwait({signal.SIGINT, signal.SIGTERM})


def ask(name, text):
    try:
        with aios.Client(name) as client:
            for kind, piece in client.stream(WORDS, text.encode(), timeout=30):
                if kind == 0:
                    print(piece.decode(), end="", flush=True)
            print()
    except aios.Error as error:
        sys.exit(str(error))


def main(what="", name="words", *text):
    if what == "serve":
        signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT, signal.SIGTERM})
        serve(name)
    elif what == "ask":
        ask(name, " ".join(text) or "never odd or even")
    else:
        sys.exit(__doc__)


main(*sys.argv[1:])
