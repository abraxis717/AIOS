#!/usr/bin/env python3
"""Compares the Elpis profile of AIOS with a checkout of the published source.

    python3 -I qualification/elpis/reference_check.py CHECKOUT

Reads both, runs nothing of the checkout, and writes to neither. Every value that
src/integration/elpis/elpis_profile.h takes from there is looked up in the file that it is
from, whose SHA-256 is compared first: another version of the source needs another look.
"""
import hashlib
import json
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parents[2]
P = "source/native/runtime/model_protocol/"
FILES = {
    "ELPIS_SYSTEM.json": "8a49c44ebe33a685c7e826d216ce9b786c469ac5670f26f802806152a7a40c6b",
    P + "include/elpis/model_ipc.h": "6f88346f37141a7c4677eff9892c508fb4a2a5d3059f073b68fa2e71b0485afa",
    P + "include/elpis/model_protocol.h": "d735a05f83bc57dfeccf1ad1c3263dc89b1fc41e41252101272fdf9b4918738c",
    P + "src/host_loop.rs": "16969cf2c8e8f2007be1345163a824da8a1243d80657b5860fac74ac7bc71ce5",
    P + "src/host_main.rs": "fbdbaface8af2e5362f78addcfc47760facc73bb1e06ac6525c50b61d7ce6a80",
    P + "src/ipc_guard.c": "00ad290e59ecd42868754c9f8d777e90ab9d03f585d8b2a2f43b628417aebdd6",
    P + "src/model_dispatch.rs": "7860a9aa69c127236ef00a275a2e73375391f4a86ea2f59ab5a53d481e2d0195",
    P + "src/model_ipc.c": "e9a5b575cdaa7c745265bf9ad1f8d8e46109a45cf0a630665cc6441f337a039b",
    P + "src/model_protocol.c": "bc67c4e78ee96c7f7171d99d205f6cb4fe681daaf41544660839f4c8ce01a33b",
}
# constant of the profile, file, pattern whose group is the published value
VALUES = [
    ("ELPIS_FRAME_MAX", "include/elpis/model_ipc.h", r"CR6_IPC_MAX=(\d+)"),
    ("ELPIS_PACKET_MAX", "include/elpis/model_ipc.h", r"CR6_IPC_PACKET=(\d+)"),
    ("ELPIS_PACKET_MAX", "src/ipc_guard.c", r"_PC_PIPE_BUF\)<(\d+)"),
    ("ELPIS_MODEL_LANE", "include/elpis/model_ipc.h", r"CR6_IPC_MODEL=(\d+)"),
    ("ELPIS_OPERATOR_LANE", "include/elpis/model_ipc.h", r"CR6_IPC_OPERATOR=(\d+)"),
    ("ELPIS_REQUESTS", "src/host_loop.rs", r"const OP_LIMIT:u64=(\d+);"),
    ("ELPIS_REQUESTS", "src/model_dispatch.rs", r"const MAX_ATTEMPTS:u64=(\d+);"),
    ("ELPIS_TICKS", "src/host_loop.rs", r"const TICKS:u32=(\d+);"),
    ("ELPIS_POLL_MS", "src/host_loop.rs", r"poll\(&mut m,&mut o,(100)\)"),
    ("ELPIS_LANDLOCK_ABI", "src/ipc_guard.c", r"CHECK\(abi>=(\d+)\)"),
    ("ELPIS_GUARD_EXIT", "src/ipc_guard.c", r"_exit\((\d+)\); \} \} while"),
    ("ELPIS_INSPECT_REQUEST", "include/elpis/model_protocol.h", r"EMP_HEADER=(\d+)"),
    ("ELPIS_INSPECT_ERROR", "include/elpis/model_protocol.h", r"EMP_HEADER=(\d+)"),
    ("ELPIS_STATUS_REQUEST", "src/host_loop.rs", r"if n!=(\d+)\|\|"),
    ("ELPIS_STATUS_REPLY", "src/host_loop.rs", r"fn reply\(.*\)->\[u8;(\d+)\]"),
]
# what the profile does without a number, and where the source says so
TEXTS = [
    ("INSPECT is operation 1 and its answer has 128 bytes after the header", "src/model_protocol.c",
     r"ans\[\]=\{0,128,"),
    ("a request has no status, and one of INSPECT no payload", "src/model_protocol.c", r"req\[\]=\{0,0,"),
    ("requests begin with ELQ1, answers with ELR1", "src/model_protocol.c", r'resp\?"ELR1":"ELQ1"'),
    ("numbers on the model lane have no gap", "src/model_dispatch.rs", r"req\.request_id!=self\.next"),
    ("the operator lane: ELO1, version 1, numbers without a gap", "src/host_loop.rs",
     r'b"ELO1"\|\|u16at\(&b,4\)!=1\|\|u64at\(&b,8\)!=seq\|\|seq>OP_LIMIT'),
    ("STATUS is operation 1 and names no proposal", "src/host_loop.rs", r"\(op==1\)!=\(id==0\)"),
    ("the coordinate of STATUS begins at 32", "src/host_loop.rs", r"put_coord\(&mut b\[32\.\.\],&v\)"),
    ("a program without arguments", "src/host_main.rs", r"args_os\(\)\.count\(\)!=1"),
    ("lanes on 3, 4 and 5, 6", "src/model_ipc.c", r"return 3\+2\*l->role;.*\n.*return in_fd\(l\)\+1;"),
    ("a part of a frame written ends the lane", "include/elpis/model_ipc.h", r"never retries a\n \* partial write"),
    ("the end of a lane by its peer", "src/model_ipc.c", r"POLLERR\|POLLHUP\|POLLNVAL"),
    ("128 MiB to 4 GiB and no swap", "src/ipc_guard.c", r"mem<128ULL\*1024\*1024 \|\| mem>4294967296ULL \|\| swap \|\| used"),
    ("no swap on the machine", "src/ipc_guard.c", r'fopen\("/proc/swaps"'),
    ("an ordinary user without capabilities", "src/ipc_guard.c", r"getuid\(\)!=0 && geteuid\(\)==getuid\(\)"),
    ("one task", "src/ipc_guard.c", r"CHECK\(one_task\(\)\)"),
    ("six different anonymous pipes", "src/ipc_guard.c", r"CHECK\(pipes_distinct\(\)\)"),
    ("ready", "src/ipc_guard.c", r'printf\("GUARD_ARMED=PASS ABI=%d\\n",abi\)'),
    ("a clean end", "src/host_loop.rs", r'println!\("HOST_LOOP_CLOSE=PASS"\)'),
]


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    there = pathlib.Path(sys.argv[1]).resolve()
    ours = (HERE / "src/integration/elpis/elpis_profile.h").read_text()

    def git(*what):
        return subprocess.run(["git", "-C", there, *what], check=True, capture_output=True, text=True).stdout.strip()

    bad = 0

    def tell(ok, what):
        nonlocal bad
        bad += not ok
        print("same     " if ok else "DIFFERENT", what)

    commit, tree = git("rev-parse", "HEAD"), git("rev-parse", "HEAD^{tree}")
    tell(f'ELPIS_COMMIT "{commit}"' in ours, f"commit {commit}")
    tell(f'ELPIS_TREE "{tree}"' in ours, f"tree {tree}")
    tell(not git("status", "--porcelain", "--ignored"), "the checkout has no changes and no other files")
    texts = {}
    for name, digest in FILES.items():
        data = (there / name).read_bytes()
        texts[name] = data.decode()
        tell(hashlib.sha256(data).hexdigest() == digest, f"sha256 {digest} {name}")
    for name, file, pattern in VALUES:
        mine, found = re.search(rf"\b{name}=(\d+)", ours), re.search(pattern, texts[P + file])
        tell(bool(mine and found) and mine[1] == found[1], f"{name} = {mine and mine[1]}  {file}")
    for what, file, pattern in TEXTS:
        tell(bool(re.search(pattern, texts[P + file])), f"{what}  {file}")
    limits = json.dumps(json.loads(texts["ELPIS_SYSTEM.json"]))
    for key, name in (("max_packet", "ELPIS_PACKET_MAX"), ("poll_max_ms", "ELPIS_POLL_MS"), ("host_ticks", "ELPIS_TICKS"),
                      ("model_attempts", "ELPIS_REQUESTS"), ("operator_commands", "ELPIS_REQUESTS")):
        mine, found = re.search(rf"\b{name}=(\d+)", ours), re.search(rf'"{key}\w*": (\d+)', limits)
        tell(bool(mine and found) and mine[1] == found[1], f"{name} = {found and found[1]}  ELPIS_SYSTEM.json {key}")
    print("RESULT=" + ("FAIL" if bad else "PASS"))
    return bool(bad)


sys.exit(main())
