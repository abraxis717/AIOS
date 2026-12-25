"""A made-up service for the chat window. It answers by rule, always the same.

    chat.py [NAME]        until Ctrl-C. Then, elsewhere:
    aios-chatctl set service.endpoint service:NAME
    aios-chatctl send "Hello"

It understands nothing: it shows what a program has to do that does, and tests the window.
docs/chat.md describes the messages. These make it behave differently: /slow /silent
/progress /error /garbage /empty /crash
"""
import json
import os
import signal
import sys
import threading

import aios

CONVERSATION = 1                    # the capability by which the chat window knows such a service
CONVERSE = 1                        # the operation
LINES, DOCUMENT, WORDS = 0, 1, 2    # kinds of pieces


def line(**members):
    return LINES, json.dumps(members).encode() + b"\n"


def words_of(text, turns):
    if text == "/slow":
        return ["piece %d " % n for n in range(1, 201)]
    words = ("This is message %d with %d characters: %s" % (turns, len(text), text)).split(" ")
    return [w + " " for w in words[:-1]] + words[-1:]


class Chat:
    def __init__(self, runtime, name, pause=0.02):
        self.pause = pause
        self.service = aios.Service(runtime, name, self.answer, title="Made-up conversation", capabilities=CONVERSATION,
                                    connections=4, calls=1, message_bytes=1 << 20)

    def later(self, call):
        """Waiting is done without a lane: others may run meanwhile."""
        def again():
            try:
                self.service.resume(call)
            except aios.Error:
                pass                # it has ended since
        timer = threading.Timer(self.pause, again)
        timer.daemon = True
        timer.start()
        return aios.DEFER

    def answer(self, call):
        if call.operation != CONVERSE:
            raise aios.Error("no such operation", -1)
        asked = json.loads(call.data)
        messages = asked.get("messages") or [{"role": "user", "content": asked.get("text", "")}]
        text, turns = messages[-1]["content"], sum(m["role"] == "user" for m in messages)
        if text == "/silent":
            yield aios.DEFER        # nobody resumes it
        if text == "/error":
            yield WORDS, b"refused as asked"
            raise aios.Error("refused", -5)
        if text == "/garbage":
            yield LINES, b"{this is not json\n"
        if text == "/crash":
            os.kill(os.getpid(), signal.SIGKILL)
        if text in ("/garbage", "/empty"):
            return
        if text == "/progress":
            for part in range(1, 4):
                yield line(progress="Part %d of 3" % part)
                yield self.later(call)
        words = words_of(text, turns)
        if not asked.get("stream"):
            whole = {"choices": [{"message": {"role": "assistant", "content": "".join(words)}}]}
            yield DOCUMENT, json.dumps(whole).encode()
            return
        for word in words:
            yield line(choices=[{"delta": {"content": word}}])
            yield self.later(call)


def main(name="chat"):
    signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGINT, signal.SIGTERM})
    with aios.Runtime() as runtime:
        chat = Chat(runtime, name)
        print("service:" + name, flush=True)
        signal.sigwait({signal.SIGINT, signal.SIGTERM})
        chat.service.close(cancel=True, timeout=5)


if __name__ == "__main__":
    if len(sys.argv) > 2 or sys.argv[1:2] in (["-h"], ["--help"]):
        sys.exit(__doc__)
    main(*sys.argv[1:])
