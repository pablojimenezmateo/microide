#!/usr/bin/env bash
# Refreshes the package lists from the Ubuntu archives only.
#
# GitHub's ubuntu-24.04 image ships an apt source for packages.microsoft.com.
# No job installs anything from it, yet when that host answers 403,
# `apt-get update` exits 100 and every job stops before building. Each such
# source is removed first, so the update still fails on any error from the
# archives the jobs do install from.

set -euo pipefail

sources_dir="${MICROIDE_APT_SOURCES_DIR:-/etc/apt/sources.list.d}"

mapfile -t microsoft_sources < <(grep -lE 'packages\.microsoft\.com' "$sources_dir"/* 2>/dev/null || true)
if ((${#microsoft_sources[@]} > 0)); then
  printf 'apt-update: dropping %s\n' "${microsoft_sources[@]}"
  sudo rm -f -- "${microsoft_sources[@]}"
fi

sudo apt-get -o Acquire::Retries=5 update
