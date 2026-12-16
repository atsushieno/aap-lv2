#!/usr/bin/env bash
#
# Prepares the aap-core source tree at external/aap-core and records which
# revision it is at in external/aap-core.resolved-rev.
#
# - external/aap-core missing:
#     clone it at the revision in aap-core.ref if that file exists, otherwise
#     at aap-core's upstream `main` HEAD.
# - external/aap-core present, no aap-core.ref:
#     leave it untouched (local aap-core development); only record its state.
# - external/aap-core present, aap-core.ref exists:
#     sync it to that revision. Refuses when it has uncommitted changes or
#     commits that no ref would keep; pass --force to override.
#
# Nothing is written inside external/aap-core other than what git itself does.
# The record file has one line: "<full commit> <source> [dirty]", where
# source is "aap-core.ref", "main" or "local".
#
# Environment:
#   AAP_CORE_REPO  clone URL (default: https://github.com/atsushieno/aap-core.git)

set -euo pipefail

force=0
for arg in "$@"; do
    case "$arg" in
        --force) force=1 ;;
        -h|--help) sed -n '2,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $arg" >&2; exit 2 ;;
    esac
done

repo_root=$(cd "$(dirname "$0")/.." && pwd)
core_dir="$repo_root/external/aap-core"
ref_file="$repo_root/aap-core.ref"
record_file="$repo_root/external/aap-core.resolved-rev"
remote_url=${AAP_CORE_REPO:-https://github.com/atsushieno/aap-core.git}

pinned_ref=""
if [ -f "$ref_file" ]; then
    pinned_ref=$(sed -e 's/#.*//' -e 's/[[:space:]]//g' "$ref_file" | grep -v '^$' | head -n 1 || true)
    if [ -z "$pinned_ref" ]; then
        echo "error: $ref_file exists but names no revision" >&2
        exit 1
    fi
fi

git_core() { git -C "$core_dir" "$@"; }

is_dirty() {
    [ -n "$(git_core status --porcelain --untracked-files=no)" ]
}

if [ ! -e "$core_dir/.git" ]; then
    if [ -e "$core_dir" ] && [ -n "$(ls -A "$core_dir")" ]; then
        echo "error: $core_dir exists, is not empty and is not a git checkout" >&2
        exit 1
    fi
    if [ -n "$pinned_ref" ]; then
        target="$pinned_ref"; source="aap-core.ref"
    else
        target="refs/heads/main"; source="main"
    fi
    echo "cloning aap-core ($source: $target) from $remote_url"
    mkdir -p "$core_dir"
    git_core init -q
    git_core remote add origin "$remote_url"
    git_core fetch -q --depth 1 origin "$target"
    git_core checkout -q --detach FETCH_HEAD
    git_core submodule update -q --init --recursive --depth 1
elif [ -n "$pinned_ref" ]; then
    source="aap-core.ref"
    if is_dirty && [ $force -eq 0 ]; then
        echo "error: $core_dir has uncommitted changes; not syncing to $pinned_ref (use --force to override)" >&2
        git_core status --short --untracked-files=no >&2
        exit 1
    fi
    git_core fetch -q origin "$pinned_ref"
    target_rev=$(git_core rev-parse "FETCH_HEAD^{commit}")
    current_rev=$(git_core rev-parse HEAD)
    if [ "$current_rev" != "$target_rev" ]; then
        # Commits only reachable from a detached HEAD would become unreachable.
        if [ -z "$(git_core for-each-ref --contains HEAD)" ] \
            && ! git_core merge-base --is-ancestor HEAD "$target_rev" \
            && [ $force -eq 0 ]; then
            echo "error: HEAD ($current_rev) has commits no branch or tag keeps; not syncing to $pinned_ref (use --force to override)" >&2
            exit 1
        fi
        branch=$(git_core symbolic-ref -q --short HEAD || true)
        [ -n "$branch" ] && echo "note: leaving branch '$branch' (it keeps its commits)"
        if [ $force -eq 1 ]; then
            git_core checkout -q --force --detach "$target_rev"
        else
            git_core checkout -q --detach "$target_rev"
        fi
    fi
    git_core submodule update -q --init --recursive
else
    source="local"
    echo "aap-core.ref not found; leaving $core_dir as it is"
fi

rev=$(git_core rev-parse HEAD)
line="$rev $source"
is_dirty && line="$line dirty"
echo "$line" > "$record_file"
echo "aap-core: $line"

# The version aap-core publishes must be the one we ask Maven Local for.
# Only warn: local aap-core work may legitimately differ.
toml_version() {
    sed -n 's/^aap-core[[:space:]]*=[[:space:]]*"\(.*\)".*/\1/p' "$1" | head -n 1
}
ours=$(toml_version "$repo_root/gradle/libs.versions.toml")
theirs=""
[ -f "$core_dir/gradle/libs.versions.toml" ] && theirs=$(toml_version "$core_dir/gradle/libs.versions.toml")
if [ -n "$theirs" ] && [ "$ours" != "$theirs" ]; then
    echo "warning: aap-core publishes version $theirs, but gradle/libs.versions.toml asks for $ours" >&2
    [ -n "${GITHUB_ACTIONS:-}" ] && echo "::warning::aap-core publishes version $theirs, but gradle/libs.versions.toml asks for $ours"
fi
exit 0
