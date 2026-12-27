#!/bin/sh
# Which files do the supervisor and what it starts create or open for writing? Only those of the
# control groups and /dev/null may be among them.
#   writes.sh BUILD-DIRECTORY
set -eu
build=$1 bad=0
command -v strace >/dev/null || { echo "RESULT=NOT_RUN no strace"; exit 2; }
trace=$(mktemp) && trap 'rm -f "$trace"' EXIT
for program in test_workload test_link test_workload_faults test_process test_process_cycles test_elpis_transport; do
    strace -f -qq -o "$trace" -e trace=open,openat,openat2,creat,mkdir,mkdirat,rename,renameat,renameat2,link,linkat,symlink,symlinkat,truncate,mknod,mknodat \
        "$build/$program" >/dev/null
    # What did not happen (= -1) has written nothing.
    found=$(grep -v '= -1 ' "$trace" | grep -E 'O_(WRONLY|RDWR|CREAT|TRUNC|APPEND)|creat\(|mkdir|rename|link|truncate|mknod' |
        grep -vE '"/dev/null"|"/sys/fs/cgroup' || true)
    echo "$program: $(grep -c . "$trace") calls looked at, $(printf %s "$found" | grep -c . || true) of them writing somewhere"
    [ -z "$found" ] || { printf '%s\n' "$found" | head -5; bad=1; }
done
[ $bad = 0 ] && echo RESULT=PASS || { echo RESULT=FAIL; exit 1; }
