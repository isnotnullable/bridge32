#!/bin/sh
# Merges pull request N into main as a merge commit stamped in UTC, and pushes
# it. GitHub marks the pull request merged once main contains its head.
#
#   tools/merge_pr.sh N
#
# Use this (or the same steps by hand) instead of the merge button on
# github.com, which stamps the commit with the merging browser's time zone.
# Needs git and gh. Check that CI is green on the pull request first.
set -eu

n=${1:?usage: tools/merge_pr.sh N}
repo=${BRIDGE32_REPO:-isnotnullable/bridge32}

title=$(gh api "repos/$repo/pulls/$n" --jq .title)
state=$(gh api "repos/$repo/pulls/$n" --jq .state)
[ "$state" = open ] || { echo "PR #$n is $state" >&2; exit 1; }

TZ=UTC
export TZ
git fetch origin "pull/$n/head"
head=$(git rev-parse FETCH_HEAD)
git fetch origin main
git checkout -B main origin/main
git merge --no-ff -m "Merge PR #$n: $title" "$head"
git log -1 --format='%h %ad / %cd %s' --date=iso
git push origin main
