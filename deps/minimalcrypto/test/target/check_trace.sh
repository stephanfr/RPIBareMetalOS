#!/bin/bash
# Copyright 2026 Stephan Friedl. All rights reserved.
# Use of this source code is governed by a BSD-style
# license that can be found in the LICENSE file.

#  Checks that a program runs the same instructions, in the same order, whatever secret it is given, so that no branch
#      in the code as compiled for the target depends on one:
#
#      check_trace.sh PROGRAM

set -u -o pipefail

program=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

#  The digest of every instruction's address, and how many there were.  Each line is "Trace 0: HOST [BASE/PC/...] ".

trace() {
    qemu-aarch64 -one-insn-per-tb -d exec,nochain -D /dev/stderr "$program" < "$1" 2>&1 >/dev/null |
        cut -d/ -f2 | awk -v count="$2.count" '{ print } END { print NR > count }' | sha256sum > "$2.digest"
}

head -c 32 /dev/zero > "$work/zeros"
head -c 32 /dev/zero | tr '\0' '\377' > "$work/ones"
printf 'a secret made of ordinary text..' > "$work/text"

for secret in zeros ones text; do
    trace "$work/$secret" "$work/$secret" &
done
wait

count=$(cat "$work/zeros.count")

if [ "$count" -lt 1000000 ]; then
    echo "ERROR: only $count instructions were traced"
    exit 1
fi

for secret in ones text; do
    if ! cmp -s "$work/zeros.digest" "$work/$secret.digest"; then
        echo "ERROR: the instructions run depend on the secret ($secret)"
        exit 1
    fi
done

echo "OK (the same $count instructions for 3 secrets)"
