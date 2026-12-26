#!/usr/bin/env bash
# Decides whether CI must qualify HEAD. Prints required=true, or required=false
# when a commit with byte-identical buildable source already passed every
# job. Anything uncertain means true.
#
# Documentation, receipts, the desktop and the distribution are not source of the
# runtime; everything else is, including the runtime's workflows and the
# qualification script itself. The desktop has a workflow of its own.
set -u
jobs=("qualify (ubuntu-24.04 x86_64)" "qualify (archlinux container x86_64)" "processors only" "simulated devices"
    "CUDA adapter with an imitation" "Vulkan adapter with an imitation and software")
digest() {
    git ls-tree -r "$1" | grep -vE $'\t(docs/|README\\.md$|CLAUDE\\.md$|desktop/|distribution/|Makefile$|config/defaults/|config/presets/|config/schemas/(desktop|metro|chat)|\\.github/workflows/(desktop|image)|qualification/[^/]*_receipt\\.json$)' |
        sha256sum | cut -d' ' -f1
}
passed() {   # commit: did every job really run and succeed there?
    local names
    names=$(gh api "repos/$GITHUB_REPOSITORY/commits/$1/check-runs?per_page=100" \
        --jq '.check_runs[]|select(.conclusion=="success")|.name' 2>/dev/null) || return 1
    for job in "${jobs[@]}"; do grep -qxF "$job" <<<"$names" || return 1; done
}
if [ "${1:-}" = digest ]; then digest "${2:-HEAD}"; exit; fi
want=$(digest HEAD)
echo "source digest $want" >&2
for commit in $(git rev-list -n 50 HEAD); do
    [ "$(digest "$commit")" = "$want" ] || continue
    if passed "$commit"; then
        echo "::notice title=Already qualified::identical source passed at $commit" >&2
        echo "required=false"
        exit 0
    fi
done
echo "required=true"
