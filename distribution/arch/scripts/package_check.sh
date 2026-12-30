#!/usr/bin/env bash
# Inside the builder, as root: installs the built packages in an isolated root,
# builds and runs programs of its own against them, and removes them again.
set -euo pipefail
. /aios/distribution/arch/scripts/root.sh
root=/build/stage/root; n=0
ok() { n=$((n+1)); echo "ok $n - $*"; }
listing() { (cd "$root" && find usr etc \( -path etc/ld.so.cache -o -path etc/pacman.d \) -prune -o -print | sort); }
new_root "$root" filesystem bash coreutils gcc cmake make pkgconf rust
enter_root "$root"; trap 'leave_root "$root"' EXIT
# The builder's pacman and keyring, working on that root.
pac() {
    local progress=(--noconfirm --noprogressbar); [[ "$1" != -Q* ]] || progress=()
    alone pacman --root "$root" --cachedir /var/cache/pacman/pkg "${progress[@]}" "$@"
}
no() { echo "FAIL: $*" >&2; exit 1; }
listing >/tmp/before
version=$(sed -n 's/^pkgver=//p' /aios/distribution/arch/packages/aios-runtime/PKGBUILD)
one() { find /out/packages -maxdepth 1 -name "$1-${2:-$version}-*.zst" -print; }

# The runtime alone needs nothing but the C library.
pac -U "$(one aios-runtime)" >/dev/null; ok "aios-runtime installs"
[ "$(pac -Qi aios-runtime | sed -n 's/^Depends On *: //p' | xargs)" = glibc ]; ok "aios-runtime depends on glibc only"
needed=$(in_root "$root" objdump -p /usr/lib/libaios.so.1 | awk '/NEEDED/{print $2}' | sort | xargs)
[[ "$needed" =~ ^(libc\.so\.6)(\ libm\.so\.6)?$ ]]; ok "libaios.so.1 needs $needed"
[ "$(in_root "$root" objdump -p /usr/lib/libaios.so.1 | awk '/SONAME/{print $2}')" = libaios.so.1 ]; ok "SONAME libaios.so.1"
[ ! -e "$root/usr/include/aios" ]; [ ! -e "$root/usr/lib/libaios.so" ]; ok "no development files without the devel package"

pac -U "$(one aios-runtime-devel)" "$(one aios-tools)" >/dev/null; ok "devel and tools install"
pac -Qkk aios-runtime aios-runtime-devel aios-tools >/dev/null; ok "installed files match the packages"
[ "$(in_root "$root" pkg-config --modversion aios)" = "$version" ]; ok "pkg-config finds $version"

in_root "$root" bash -c 'aiosctl inventory >/tmp/seen && grep -q "^Processors" /tmp/seen && aiosctl inventory --json | grep -q "^{\"schema\":\"aios-inventory\",\"version\":1," &&
    { aiosctl reconcile || [ $? = 1 ]; } | grep -qx "RECONCILE=UNKNOWN"'; ok "aiosctl describes the machine; that nothing says what this system was made for is no claim that it is portable"
cp -r /aios/examples "$root/tmp/examples"      # nothing else of the repository
cp /aios/tests/example_service.sh "$root/tmp/"; cp -r /aios/qualification/external "$root/tmp/fixture"
in_root "$root" bash -c 'cd /tmp && gcc -std=c11 -Wall -Wextra -Werror examples/consumer/main.c $(pkg-config --cflags --libs aios) -o by_pkgconfig && ./by_pkgconfig /usr/share/aios/profiles/live.json'
ok "C program built with pkg-config runs"
in_root "$root" bash -c 'cd /tmp && cmake -S examples/consumer -B c >/dev/null && cmake --build c >/dev/null && ./c/consumer && ./c/consumer_static &&
    ldd c/consumer | grep -q "libaios.so.1 => /usr/lib/libaios.so.1" && ! ldd c/consumer_static | grep -q libaios.so'
ok "C programs built with find_package(AIOS) run, shared and static"
in_root "$root" bash -c 'cd /tmp/examples/rust_consumer && CARGO_HOME=/tmp/cargo cargo build --offline --quiet --release && ./target/release/aios-rust-consumer &&
    ldd target/release/aios-rust-consumer | grep -q "libaios.so.1 => /usr/lib/libaios.so.1"'
ok "Rust program runs over the C ABI"
in_root "$root" /tmp/examples/rust_consumer/target/release/graph; ok "a Rust application with dependent steps and a table of its own"
in_root "$root" bash -c 'cd /tmp && gcc -std=c11 -Wall -Wextra -Werror -shared -fPIC -pthread examples/external/adapter.c -o spare.so && examples/rust_consumer/target/release/devices ./spare.so'; ok "a Rust application uses an adapter that was built against the installed headers"
in_root "$root" bash -c 'cd /tmp && cmake -S examples/integration -B i >/dev/null && cmake --build i >/dev/null && ./i/integration /usr/lib/libc.so.6 /usr/share/aios/profiles/live.json'
ok "an application with a loop, data and algorithm of its own uses the installed runtime"
in_root "$root" bash -c 'cd /tmp && cmake -S fixture -B f >/dev/null && cmake --build f >/dev/null && ./f/external_fixture resources contexts dependencies governance service matrix devices device_matrix'
ok "the external fixture, built with the installed packages, passes"
# Programs of the documentation, from where the package puts them.
in_root "$root" bash -c 'cd /tmp && cmake -S /usr/share/doc/aios/examples/external -B e >/dev/null && cmake --build e >/dev/null && ./e/inventory >/dev/null && ./e/graph && ./e/revocation && ./e/devices ./e/libaios-spare.so none-such'
ok "dependent steps, shared and private state, revocation and recovery, a device adapter, with the installed examples"
in_root "$root" bash /tmp/example_service.sh /tmp/e/service /tmp/e/client /usr/bin/aiosctl; ok "a local service is used, killed, started again and stopped"
pac -S --needed python >/tmp/python.log 2>&1 || { tail -5 /tmp/python.log; exit 1; }
listing >/tmp/before_python
pac -U "$(one aios-python)" >/dev/null; pac -Qkk aios-python >/dev/null
in_root "$root" python /tmp/examples/python_consumer/main.py /usr/share/aios/profiles/live.json; ok "Python program runs over the C ABI"
in_root "$root" bash -c 'export XDG_RUNTIME_DIR=$(mktemp -d); cd /tmp/examples; python python_consumer/service.py serve >/tmp/words.log & serve=$!
    for _ in $(seq 100); do sleep 0.1; aiosctl service words >/dev/null 2>&1 && break; done
    rust_consumer/target/release/graph words | grep -q "words answers: reven ddo ro neve" && python python_consumer/service.py ask words abc | grep -q "^cba" &&
    [ "$(aiosctl call words 1 "abc def" 2>/dev/null)" = "cba fed " ]; seen=$?; kill -INT $serve; wait $serve && exit $seen'
ok "one local service in Python answers clients in C, Rust and Python"
pac -R aios-python >/dev/null; listing | comm -13 /tmp/before_python - >/tmp/left
[ ! -s /tmp/left ] || no "aios-python left $(head -3 /tmp/left | xargs)"; ok "aios-python is removed"
# Sessions: with nothing to browse with at first, then with the optional engine if it was built.
sessions() { in_root "$root" env XDG_RUNTIME_DIR=/tmp/run HOME=/tmp "$@"; }
keeper() { sessions sh -c "$1 setsid aios-sessions >/tmp/keeper 2>&1 & for i in \$(seq 100); do aiosctl sessions status >/dev/null 2>&1 && exit; sleep 0.1; done; cat /tmp/keeper; exit 1"; }
stopped() { in_root "$root" sh -c 'kill $(cat /tmp/run/keeper.pid 2>/dev/null || for p in /proc/[0-9]*; do [ "$(cat $p/comm 2>/dev/null)" = aios-sessions ] && echo ${p#/proc/}; done); sleep 1'; }
running() { in_root "$root" sh -c 'cat /proc/[0-9]*/comm 2>/dev/null' | grep -c "^$1" || true; }
mkdir -m 700 "$root/tmp/run"; keeper ''
sessions aiosctl sessions status >/tmp/said; grep -q '^Browser engines *none can be started here$' /tmp/said; ok "the session keeper runs without a browser engine"
if sessions aiosctl web open http://127.0.0.1:1/ 2>/tmp/said; then no "a page without an engine"; fi; ok "and says so when asked for a page: $(cat /tmp/said)"
stopped; [ "$(running aios-sessions)" = 0 ]; ok "it ends when told to"
if [ -n "$(one aios-obscura '[0-9]*')" ]; then
    listing >/tmp/before_engine
    pac -U "$(one aios-obscura '[0-9]*')" >/dev/null; pac -Qkk aios-obscura >/dev/null; ok "the optional engine installs: $(in_root "$root" du -sh /usr/lib/aios/obscura-worker | cut -f1)"
    [ -s "$root/usr/share/licenses/aios-obscura/LICENSE.obscura" ] && [ "$(wc -l <"$root/usr/share/licenses/aios-obscura/crates")" -gt 400 ]; ok "with its license and those of what is in it"
    in_root "$root" ldd /usr/lib/aios/obscura-worker | grep 'not found' && no "unresolved libraries"; ok "it finds its libraries"
    mkdir "$root/tmp/site"; printf '<title>Made up</title><h1>One page</h1><p id=p></p><script>document.getElementById("p").textContent="written by "+(40+2)</script>' >"$root/tmp/site/index.html"
    in_root "$root" sh -c 'cd /tmp/site; setsid python -m http.server 38931 --bind 127.0.0.1 >/tmp/asked 2>&1 & echo $! >/tmp/site.pid; sleep 1'
    keeper 'AIOS_WEB_LOCAL=1 AIOS_WEB_UNCONTAINED=1'
    sessions aiosctl web open http://127.0.0.1:38931/ | tee /tmp/said; id=$(awk '/Made up/{print $1}' /tmp/said)
    sessions aiosctl web read "$id" | grep -q 'written by 42'; ok "a page with a script is read in the terminal"
    [ "$(running obscura-worker)" = 1 ]; sessions aiosctl web dormant "$id" | grep -q reconstructible; [ "$(running obscura-worker)" = 0 ]; ok "dormant it needs no engine"
    sessions aiosctl web restore "$id" | grep -q active; sessions aiosctl web read "$id" | grep -q 'written by 42'; ok "and comes back"
    ! in_root "$root" grep -vE '"GET / |"GET /favicon|Serving' /tmp/asked || no "something else was asked for"; ok "with nothing but GET"
    stopped; [ "$(running obscura-worker)" = 0 ]; ok "no engine outlives the keeper"
    in_root "$root" sh -c 'kill $(cat /tmp/site.pid)'
    pac -R aios-obscura >/dev/null; listing | comm -13 /tmp/before_engine - >/tmp/left
    [ ! -s /tmp/left ] || no "aios-obscura left $(head -3 /tmp/left | xargs)"; ok "aios-obscura is removed"
fi
cp /aios/distribution/arch/tests/idle.c "$root/tmp/"
in_root "$root" bash -c 'cd /tmp && gcc -std=c11 -Wall -Wextra -Werror idle.c $(pkg-config --cflags --libs aios) -o idle && ./idle /usr/share/aios/profiles/live.json 10' | tee /out/packages/runtime-idle.json
ok "the cost of an idle runtime is measured"
# Adapters for devices: each by itself, without a driver at first, and gone without a trace.
listing >/tmp/before_adapters
pac -U "$(one aios-cuda)" >/dev/null; pac -Qkk aios-cuda >/dev/null
[ "$(in_root "$root" objdump -p /usr/lib/libaios-cuda.so.1 | awk '/NEEDED/{print $2}' | xargs)" = libc.so.6 ]; ok "aios-cuda installs, and needs nothing of a driver"
! pac -Qq | grep -iE 'nvidia|cuda' | grep -qv '^aios-cuda$' || no "a driver came with it"; ok "no driver came with it"
said=$(in_root "$root" aios-device-qualify --backend cuda) && no "a device where there is none" || [ $? = 77 ]
grep -q '^RESULT=NOT_TESTED$' <<<"$said" && grep '^REASON=.*libcuda' <<<"$said"; ok "without a driver it says so, and nothing passes"
in_root "$root" /tmp/examples/rust_consumer/target/release/devices cuda | tail -2; ok "a program that wanted it goes on without"
pac -R aios-cuda >/dev/null
pac -S --needed vulkan-icd-loader vulkan-swrast >/tmp/vulkan.log 2>&1 || { tail -5 /tmp/vulkan.log; exit 1; }
pac -U "$(one aios-vulkan)" >/dev/null; pac -Qkk aios-vulkan >/dev/null
in_root "$root" bash -c 'aios-device-qualify --backend vulkan --memory 16M >/tmp/v; [ $? = 77 ] && grep -q "^RESULT=NOT_TESTED$" /tmp/v'; ok "a driver that is software does not count as a device"
in_root "$root" env HOME=/tmp aios-device-qualify --backend vulkan --options software --memory 16M --rounds 32 >/tmp/said; grep -E '^(DEVICE|EVIDENCE|COMPUTE|RESULT)=' /tmp/said
grep -q '^EVIDENCE=SOFTWARE_DRIVER$' /tmp/said && grep -q '^COMPUTE=PASS$' /tmp/said && grep -q '^RESULT=PASS$' /tmp/said; ok "aios-vulkan works when asked to use one"
in_root "$root" bash -c 'mkdir -p /tmp/a && cd /tmp/a && printf "cmake_minimum_required(VERSION 3.18)\nproject(a C)\nfind_package(AIOS 0.10 REQUIRED)\nadd_executable(a a.c)\ntarget_link_libraries(a PRIVATE AIOS::aios AIOS::vulkan)\n" >CMakeLists.txt &&
    printf "#include <aios/backends/vulkan.h>\nint main(void){aios_vulkan *v=0;char why[160];return aios_vulkan_create(0,&v,why,sizeof(why))==AIOS_INTERNAL;}\n" >a.c && cmake -S . -B b >/dev/null && cmake --build b >/dev/null && ./b/a'; ok "an application links it as AIOS::vulkan"
pac -R aios-vulkan >/dev/null; listing | grep -i aios | comm -13 <(grep -i aios /tmp/before_adapters) - >/tmp/left
[ ! -s /tmp/left ] || no "an adapter left $(head -3 /tmp/left | xargs)"; ok "both are removed"
in_root "$root" /tmp/by_pkgconfig /usr/share/aios/profiles/live.json >/dev/null; ok "the runtime works as before"
in_root "$root" aiosctl version; in_root "$root" aiosctl doctor | tail -1 | grep -q 'works here'; ok "aiosctl doctor"
in_root "$root" bash -c 'aios-topology || [ $? = 1 ]' >/tmp/said; grep -q '^RESULT=' /tmp/said; ! grep -q '^RESULT=INCONSISTENT' /tmp/said; ok "aios-topology prints its receipt"
in_root "$root" aiosctl config list >/tmp/said; grep -q '^live ' /tmp/said; ok "profiles are found where they are installed"
# Not into grep -q, which stops reading at the first match and so breaks the pipe.
in_root "$root" aios-qualify --soak 5 --output /tmp/qualify >/tmp/said; grep -q '^RUNTIME_SOAK=PASS$' /tmp/said; ok "aios-qualify finds the soak, which passes"

if [ -n "$(one aios-desktop)" ]; then
    manager=$(one aios-fvwm3 '[0-9]*')
    pac -U "$manager" "$(one aios-desktop)" >/tmp/desktop.log 2>&1 || { tail -20 /tmp/desktop.log; exit 1; }; ok "aios-desktop installs with its dependencies"
    pac -Qkk aios-fvwm3 >/dev/null; in_root "$root" fvwm3 --version | grep -q '^fvwm3 '; ok "$(in_root "$root" fvwm3 --version | sed -n 1p), as a window manager for it"
    [ -s "$root/usr/share/licenses/aios-fvwm3/COPYING" ]; ok "its license is with it"
    pac -Qkk aios-desktop >/dev/null; ok "aios-desktop files match the package"
    if pac -Qi aios-runtime | grep '^Required By' | grep -q aios-desktop; then no "the runtime package knows the desktop"; fi; ok "desktop and runtime do not require each other"
    for p in "$root"/usr/bin/aios-* "$root"/usr/bin/fvwm3 "$root"/usr/lib/fvwm3/*/* "$root"/usr/lib/qt6/plugins/{aios,styles}/*; do
        [ -f "$p" ] && head -c4 "$p" | grep -q ELF || continue
        if in_root "$root" ldd "${p#"$root"}" | grep 'not found'; then no "unresolved libraries in $p"; fi
    done; ok "every desktop program finds its libraries"
    in_root "$root" env HOME=/root aios-config validate; ok "shipped configuration is valid"
    if [ -n "$(one aios-live-profile)" ]; then
        pac -U "$(one aios-live-profile)" "$(one aios-live-desktop)" >/dev/null; pac -Qkk aios-live-profile aios-live-desktop >/dev/null; ok "the packages of the live system install"
        ! pac -Qi aios-live-profile | grep '^Depends On' | grep -q desktop || no "the live profile wants a desktop"; ok "without the desktop, if need be"
        [ -z "$(find "$root/etc/systemd/system" -lname '*aios*')" ] || no "enabled by itself"
        ! grep -q '^aios:' "$root/etc/passwd" || no "makes an account"; ok "it enables nothing and makes no account"
        pac -R aios-live-desktop aios-live-profile >/dev/null; ok "they are removed"
    fi
    pac -R aios-desktop aios-fvwm3 >/dev/null; ok "aios-desktop is removed"
    in_root "$root" aiosctl version >/dev/null; ok "the runtime works without the desktop"
fi
pac -R aios-tools aios-runtime-devel aios-runtime >/dev/null; ok "packages are removed"
listing >/tmp/after
if comm -13 /tmp/before /tmp/after | grep -i aios; then no "files left"; fi; ok "no file of ours is left"
if in_root "$root" /tmp/by_pkgconfig 2>/dev/null; then no "still runs"; fi; ok "programs no longer find the library"
echo "SUITE=packages ASSERTIONS=$n RESULT=PASS"
