#!/bin/sh
# SPDX-FileCopyrightText: 2026 Scott Parlane
# SPDX-License-Identifier: GPL-3.0-only
# go.sh INCLUDE WORK [SEED [COUNT]]: build the test, and run it on ext3 disks that weren't finished with. It's for Linux. INCLUDE is
# lib's include directory, and WORK is where to put it all
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$2/include/sys"
# (not all of lib's: the rest is Linux's)
cp "$here/types.h" "$1/sys/cap.h" "$2/include/sys/"
cp -r "$1/vfs" "$1/auth" "$2/include/"
gcc -std=gnu99 -O1 -g -Wall -Wextra -Wshadow -Wvla -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$2/include" -I"$here/.." -o "$2/test" "$here/test.c" "$here/../attr.c" "$here/../owner.c" "$here/../super.c" "$here/../journal.c" \
	"$here/../cache.c" "$here/../alloc.c" "$here/../inode.c" "$here/../dir.c" "$here/../file.c"
ASAN_OPTIONS=detect_leaks=0 python3 "$here/test.py" "$2/test" "$2" "${3:-1}" "${4:-60}"
