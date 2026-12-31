#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Scott Parlane
# SPDX-License-Identifier: GPL-3.0-only
"""Make ext3 disks that weren't finished with, and see if the driver does what e2fsck does with them.

test.py PROGRAM WORK [SEED [COUNT]]. PROGRAM is test.c. WORK is a new directory.
"""
import os
import random
import shutil
import struct
import subprocess
import sys

MAGIC = 0xC03B3998
SUPER = 1024
RECOVER, STATE, ORPHAN = SUPER + 0x60, SUPER + 0x3A, SUPER + 0xE8
WRITABLE, READONLY, NO, STOPPED = 0, 1, 2, 3


def run(*command, ok=(0,)):
    """Run something. Returns what it said."""
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    if done.returncode not in ok:
        raise SystemExit(f"{command} returned {done.returncode}:\n{done.stdout}{done.stderr}")
    return done.stdout


class Disk:
    """An ext3 disk, where we can write what's in its journal."""

    def __init__(self, path, block, seed, size=8):
        self.path, self.block = path, block
        self.random = random.Random(seed)
        root = path + ".root"
        if os.path.exists(path):
            os.unlink(path)
        os.makedirs(root + "/some")
        for i in range(12):
            with open(f"{root}/some/file{i}", "wb") as f:
                f.write(self.random.randbytes(self.random.randrange(100000)))
        with open(path, "wb") as f:
            f.truncate(size << 20)
        run("mke2fs", "-q", "-F", "-t", "ext3", "-O", "^resize_inode,^dir_index", "-b", str(block), "-J", "size=1" if block == 1024 else "size=4",
            "-d", root, path)
        shutil.rmtree(root)
        numbers = [int(n) for n in run("debugfs", "-R", "blocks <8>", path).split()]
        self.journal = self.follow(numbers)
        self.first, self.count = struct.unpack(">2I", self.read(self.journal[0])[20:24] + self.read(self.journal[0])[16:20])

    def follow(self, numbers):
        """Its journal's blocks, from its inode: numbers has those that have the numbers of others too."""
        each = self.block // 4
        inode = bytes(int(x, 16) for line in run("debugfs", "-R", "inode_dump <8>", self.path).splitlines() if line[:4].isalnum()
                      for part in line[5:45].split() for x in (part[:2], part[2:]))
        direct = struct.unpack("<15I", inode[40:100])
        found = [n for n in direct[:12] if n]

        def go(number, levels):
            if number == 0:
                return
            if levels == 0:
                found.append(number)
                return
            for n in struct.unpack(f"<{each}I", self.read(number)):
                go(n, levels - 1)
        for level in range(3):
            go(direct[12 + level], level + 1)
        if not set(found) <= set(numbers):
            raise SystemExit("couldn't find the journal")
        return found

    def read(self, block):
        """One of its blocks."""
        with open(self.path, "rb") as f:
            f.seek(block * self.block)
            return f.read(self.block)

    def write(self, block, data):
        """Change one."""
        with open(self.path, "r+b") as f:
            f.seek(block * self.block)
            f.write(data)

    def poke(self, at, form, value):
        """Change a number."""
        with open(self.path, "r+b") as f:
            f.seek(at)
            f.write(struct.pack(form, value))

    def peek(self, at, form):
        """Look at one."""
        with open(self.path, "rb") as f:
            f.seek(at)
            return struct.unpack(form, f.read(struct.calcsize(form)))[0]

    def fill_journal(self, changes, targets, finished=True, sequence=None):
        """Put some random changes in it. What's in each block that's changed is random too."""
        r = self.random
        at = r.randrange(self.first, self.count)
        sequence = r.choice([1, 77, 0xFFFFFFFE]) if sequence is None else sequence
        start, first = at, sequence
        room = self.count - self.first - 2

        def put(data):
            nonlocal at, room
            self.write(self.journal[at], data.ljust(self.block, b"\0"))
            at = at + 1 if at + 1 < self.count else self.first
            room -= 1

        for change in range(changes):
            header = lambda kind: struct.pack(">3I", MAGIC, kind, sequence)  # pylint: disable=cell-var-from-loop
            for _ in range(r.randrange(1, 4)):
                if r.random() < 0.4:
                    blocks = r.sample(targets, r.randrange(1, min(len(targets), 30)))
                    put(header(5) + struct.pack(f">I{len(blocks)}I", 16 + 4 * len(blocks), *blocks))
                    continue
                # (as many as there's room for in the list, sometimes)
                most = (self.block - 12 - 16) // 8
                blocks = [r.choice(targets) for _ in range(r.choice([1, 3, most]))]
                if room < len(blocks) + 5:
                    break
                tags, datas = b"", []
                for i, block in enumerate(blocks):
                    data = r.randbytes(self.block)
                    flags = (2 if i > 0 else 0) | (8 if i == len(blocks) - 1 else 0)
                    if r.random() < 0.2:
                        flags |= 1
                        data = bytes(4) + data[4:]
                    tags += struct.pack(">2I", block, flags) + (b"" if i > 0 else r.randbytes(16))
                    datas.append(data)
                put(header(1) + tags)
                for data in datas:
                    put(data)
            if finished or change < changes - 1:
                put(header(2))
                sequence = (sequence + 1) & 0xFFFFFFFF
        super_block = bytearray(self.read(self.journal[0]))
        struct.pack_into(">2I", super_block, 24, first, start)
        struct.pack_into(">I", super_block, 4, 4)
        struct.pack_into(">I", super_block, 40, 1)  # (some of it can be revoked)
        self.write(self.journal[0], bytes(super_block))
        self.poke(RECOVER, "<I", self.peek(RECOVER, "<I") | 4)

    def used_by_file(self, name):
        """The blocks that have what's in a file."""
        return [int(n) for n in run("debugfs", "-R", f"blocks {name}", self.path).split()]


def same(disk, ours, theirs):
    """Are these the same, but for when they were written ? Returns where the first thing that isn't is."""
    with open(ours, "rb") as a, open(theirs, "rb") as b:
        for number in range(os.path.getsize(ours) // disk.block):
            x, y = bytearray(a.read(disk.block)), bytearray(b.read(disk.block))
            if number == disk.journal[0]:
                x[24:28] = y[24:28] = bytes(4)  # (it only has to be later than what's there)
            if number == SUPER // disk.block:
                at = SUPER % disk.block
                for start, end in ((0x2C, 0x38), (0x3A, 0x3C), (0x40, 0x44), (0x178, 0x180)):  # (times, how often, its state, how much was written)
                    x[at + start:at + end] = y[at + start:at + end] = bytes(end - start)
            if x != y:
                at = next(i for i in range(disk.block) if x[i] != y[i])
                return f"{number} at {at:#x} (it has {x[at:at + 8].hex()}, and not {y[at:at + 8].hex()})"
    return None


def try_random(program, work, seed):
    """A random journal: is what's on the disk the same as with e2fsck ?"""
    r = random.Random(seed)
    block = r.choice([1024, 2048, 4096])
    disk = Disk(f"{work}/{seed}.img", block, seed, 8 if block == 1024 else 32)
    targets = [n for i in range(12) for n in disk.used_by_file(f"/some/file{i}")][:r.choice([5, 60, 1000])]
    disk.fill_journal(r.randrange(1, 12), targets, r.random() < 0.6)
    theirs, stopped = disk.path + ".theirs", disk.path + ".stopped"
    shutil.copy(disk.path, theirs)
    shutil.copy(disk.path, stopped)
    run("e2fsck", "-E", "journal_only", "-y", theirs, ok=(0, 1))
    run(program, disk.path)
    if (wrong := same(disk, disk.path, theirs)) is not None:
        raise SystemExit(f"seed {seed}: block {wrong} isn't what e2fsck makes it ({block} byte blocks)")
    # (and if the computer stops while we're doing that, once or a few times)
    for _ in range(3):
        run(program, stopped, str(r.randrange(40)), ok=(WRITABLE, STOPPED))
    run(program, stopped)
    if (wrong := same(disk, stopped, theirs)) is not None:
        raise SystemExit(f"seed {seed}: block {wrong} is wrong after it stopped and was started again")
    for path in (disk.path, theirs, stopped):
        os.unlink(path)


def field(disk, inode, name, value):
    """Change part of an inode."""
    run("debugfs", "-w", "-R", f"set_inode_field <{inode}> {name} {value}", disk.path)


def try_orphans(program, work, block):
    """Files that were being deleted, and one that was being made shorter."""
    disk = Disk(f"{work}/orphans{block}.img", block, block, 8 if block == 1024 else 32)
    with open(f"{work}/long", "wb") as f:
        f.write(random.Random(1).randbytes(block * 12 + block * (block // 4) + block * 40))
    run("debugfs", "-w", "-R", f"write {work}/long long", disk.path)
    numbers = {}
    for name in ("some/file1", "some/file2", "long", "some/file3"):
        numbers[name] = int(run("debugfs", "-R", f"stat {name}", disk.path).split("Inode: ")[1].split()[0])
    with open(f"{work}/long", "rb") as f:
        kept = f.read()
    shorter = {"long": block * 12 + block * (block // 4) + block * 7 + 100, "some/file3": 10}
    before = {}
    for name, size in shorter.items():
        before[name] = kept if name == "long" else subprocess.run(["debugfs", "-R", f"cat {name}", disk.path], check=True, capture_output=True).stdout
        field(disk, numbers[name], "size", size)
    for name in ("some/file1", "some/file2"):
        run("debugfs", "-w", "-R", f"unlink {name}", disk.path)
        field(disk, numbers[name], "links_count", 0)
    chain = list(numbers.values())
    for this, following in zip(chain, chain[1:] + [0]):
        field(disk, this, "dtime", f"@{following}")
    disk.poke(ORPHAN, "<I", chain[0])
    disk.poke(RECOVER, "<I", disk.peek(RECOVER, "<I") | 4)
    said = run(program, disk.path)
    if "or made shorter: 4" not in said:
        raise SystemExit(f"it didn't finish with them: {said}")
    print(run("e2fsck", "-fn", disk.path).splitlines()[-1])
    for name, size in shorter.items():
        found = subprocess.run(["debugfs", "-R", f"cat {name}", disk.path], check=True, capture_output=True).stdout
        if found != before[name][:size]:
            raise SystemExit(f"{name} is wrong")
    last = disk.read(disk.used_by_file("long")[-1])
    if last[100:] != bytes(block - 100):
        raise SystemExit("there's something after the end of a file")


def try_others(program, work):
    """Ones that can't be used, or only read."""
    def disk(name):
        d = Disk(f"{work}/{name}.img", 1024, 5)
        d.fill_journal(4, d.used_by_file("/some/file0") or [500], True, 9)
        return d

    def expect(what, d, code, *more):
        done = subprocess.run([program, d.path, *more], capture_output=True, text=True, check=False)
        if done.returncode != code or "WRONG" in done.stdout:
            raise SystemExit(f"{what}: {done.returncode}, not {code}: {done.stdout}{done.stderr}")

    d = disk("readonly")
    with open(d.path, "rb") as f:
        was = f.read()
    expect("it can't be written to", d, NO, "readonly")
    with open(d.path, "rb") as f:
        if f.read() != was:
            raise SystemExit("it was changed")
    expect("but then it can", d, WRITABLE)
    expect("and it's still all right", d, WRITABLE)
    expect("and can only be read", d, READONLY, "readonly")
    d = disk("unknown")
    d.poke(d.journal[0] * 1024 + 40, ">I", 3)
    expect("its journal has something else", d, NO)
    d = disk("start")
    d.poke(d.journal[0] * 1024 + 28, ">I", d.count)
    expect("it starts after the end", d, NO)
    d = disk("size")
    d.poke(d.journal[0] * 1024 + 16, ">I", 1 << 20)
    expect("it's larger than its file", d, NO)
    d = disk("empty")
    d.poke(d.journal[0] * 1024 + 28, ">I", 0)
    expect("there's nothing in it", d, WRITABLE)
    d = disk("far")
    d.poke(d.journal[d.peek(d.journal[0] * 1024 + 28, ">I")] * 1024 + 4, ">I", 1)
    d.poke(d.journal[d.peek(d.journal[0] * 1024 + 28, ">I")] * 1024 + 12, ">I", 0xFFFFFF)
    expect("it's for a block that isn't there", d, NO)
    d = disk("error")
    d.poke(STATE, "<H", 3)
    expect("Linux found something wrong with it", d, READONLY)
    d = disk("orphan")
    d.poke(ORPHAN, "<I", 0xFFFFF)
    expect("an orphan that isn't there", d, READONLY)


def try_changes(program, work, seed):
    """The computer stops somewhere in the middle of a lot of changes. Then Linux has to agree with us about what's there, and nothing that
    was safe can be lost."""
    r = random.Random(seed)
    path, log = f"{work}/changes{seed}.img", f"{work}/changes{seed}.log"
    block = r.choice([1024, 1024, 4096])
    if os.path.exists(path):
        os.unlink(path)
    with open(path, "wb") as f:
        f.truncate((r.choice([3, 8]) if block == 1024 else 24) << 20)
    # (small groups, so there are more of them to change)
    run("mke2fs", "-q", "-F", "-t", "ext3", "-O", "^resize_inode,^dir_index", "-b", str(block), "-g", str(r.choice([1024, 8192]) if block == 1024 else 32768),
        "-J", "size=1" if block == 1024 else "size=4", path)
    writes, most = r.randrange(1, 3000), r.choice([1, 8, 20, 128])
    what = f"changes {seed} (stopped after {writes} writes, at most {most} at once)"

    def look(command, ok):
        done = subprocess.run(command, capture_output=True, text=True, check=False)
        if done.returncode not in ok or "WRONG" in done.stdout:
            raise SystemExit(f"{what}: {command[0]}: {done.returncode}\n{done.stdout}{done.stderr[-3000:]}")
        return done.stdout
    look([program, path, "change", str(seed * 2 + 1), str(writes), str(most), log], (STOPPED,))
    theirs = path + ".theirs"
    shutil.copy(path, theirs)
    look(["e2fsck", "-E", "journal_only", "-y", theirs], (0, 1))
    # (-p would do the files that weren't finished with too: that's all that it should find)
    look(["e2fsck", "-p", theirs], (0, 1))
    look(["e2fsck", "-fn", theirs], (0,))
    look([program, theirs, "check", str(seed * 2 + 1), log], (0,))
    if r.random() < 0.5:
        look([program, path, str(r.randrange(60))], (0, STOPPED))
    look([program, path], (0,))
    look(["e2fsck", "-fn", path], (0,))
    found = look([program, path, "check", str(seed * 2 + 1), log], (0,))
    for left in (path, theirs, log):
        os.unlink(left)
    return found


def try_damaged(program, work, seed):
    """Something in it is wrong. It doesn't matter what we make of it, as long as it ends, and nothing's used that isn't there."""
    r = random.Random(seed)
    disk = Disk(f"{work}/damaged{seed}.img", 1024, seed)
    disk.fill_journal(8, disk.used_by_file("/some/file0") + disk.used_by_file("/some/file1") + [600])
    start = disk.peek(disk.journal[0] * 1024 + 28, ">I")
    with open(disk.path, "rb") as f:
        whole = f.read()
    for _ in range(25):
        with open(disk.path, "wb") as f:
            f.write(whole)
        for _ in range(r.randrange(1, 6)):
            index = r.choice([0, start, min(start + r.randrange(40), disk.count - 1)])
            disk.poke(disk.journal[index] * 1024 + r.randrange(0, 200), "<B", r.randrange(256))
        run("timeout", "20", program, disk.path, ok=(WRITABLE, READONLY, NO))
    os.unlink(disk.path)


def main():
    """Try them all."""
    program, work = sys.argv[1:3]
    seed = int(sys.argv[3]) if len(sys.argv) > 3 else 1
    count = int(sys.argv[4]) if len(sys.argv) > 4 else 60
    try_others(program, work)
    for block in (1024, 2048, 4096):
        try_orphans(program, work, block)
    for i in range(count):
        try_random(program, work, seed * 10000 + i)
    for i in range(count * 3):
        try_changes(program, work, seed * 10000 + i)
    for i in range(count // 6):
        try_damaged(program, work, seed * 10000 + i)
    print(f"{count} journals, all the same as e2fsck's, and {count * 3} times that it stopped while it was writing")
    print("PASS")


if __name__ == "__main__":
    main()
