#!/bin/sh
# tests/fuzz/seeds.sh — write the hand-made seed inputs of the fuzz targets.
#
# Usage: sh tests/fuzz/seeds.sh DIR
#
# Writes DIR/WHAT/SEED for each target, WHAT being the name of its corpus,
# as hashmap for model_hashmap: a few inputs of the form the comment at the top of
# the target gives, that reach each of its operations and the cases that
# matter. The committed corpus, tests/fuzz/corpus/WHAT/, is these seeds and
# what fuzzing found, minimized with libFuzzer's -merge=1:
# `sh ci/fuzz.sh merge NAME DIR...` makes it again from them, itself and
# the directories given. A target that joins the lane adds a block here,
# or none when it starts from a corpus of files, as of a format's samples.

set -eu
[ $# -eq 1 ] || { echo "usage: sh tests/fuzz/seeds.sh DIR" >&2; exit 2; }
out=$1

# b N...: the bytes of the numbers given, 0 to 255.
b() {
    for v in "$@"; do
        printf "\\$(printf '%03o' "$v")"
    done
}
# u16 N, u32 N: a number, little-endian.
u16() { b $(($1 & 255)) $(($1 >> 8 & 255)); }
u32() { b $(($1 & 255)) $(($1 >> 8 & 255)) $(($1 >> 16 & 255)) $(($1 >> 24 & 255)); }
# u64 LO HI: a 64-bit number from its two 32-bit halves.
u64() { u32 "$1"; u32 "$2"; }
# t TEXT: the text's bytes.
t() { printf '%s' "$1"; }

# seed WHAT NAME: the file of seed NAME of corpus WHAT, made empty.
seed() {
    mkdir -p "$out/$1"
    file="$out/$1/$2"
    : > "$file"
}

# --- model_hashmap: operations (see model_hashmap.c) ---
#
# Kinds: 0 SET (a key, a value byte, NULL when 0 modulo 8), 1 FIND,
# 2 CONTAINS, 3 REMOVE (a key each), 4 ITERATE (a byte, where to stop),
# 5 ITERATE_REMOVE (8 bytes, which keys to remove; the others get new
# values), 6 FILL (a base and a count), 7 DESTROY (a byte, even for a map
# of ld_hashmap_create, odd for one of ld_hashmap_create_keyed with the 16
# bytes after it as its key), 8 REMOVE_IF (8 bytes, which keys to remove;
# the others get new values), 9 CLEAR (a byte, odd for a value_free, even
# for none), 10 NEXT (a byte, where to stop, then 8 bytes, which keys to
# remove; of the others every fourth runs a whole cursor's pass inside,
# and the rest get new values), 11 SHRINK (a byte, from 0xC0 up the heap
# refusing the shrink's first allocation when it is even, its second when
# odd), 12 LIMITS (limits), 13 CREATE_WITH (DESTROY's bytes, then
# limits). Limits are a byte, whose low 3 bits pick max_count: 0 none, 1
# one and (the u32 after) modulo 16, 2 the count less 2 and (the u32)
# modulo 5, 3 (the u32) modulo 512, 4 LD_NO_LIMIT less 1 and (the u32)
# modulo 2, 5 to 7 LD_NO_LIMIT; and whose next 3 bits pick max_bytes, of
# the u32 shifted right by 8: 0 none, 1 one and it modulo 1024, 2 the
# bytes the map holds less 2 and it modulo 5, 3 the bytes it holds and it
# modulo 4096, 4 one and it modulo 64, in KiB, 5 LD_NO_LIMIT less 1 and
# it modulo 2, 6 and 7 LD_NO_LIMIT. A key is a byte, odd for "k" and a byte's
# number, even for (byte >> 1) % 17 bytes of the input. The first map is
# of the caller's key 00 01 .. 0f.
#
# A SET's value byte from 0xF8 up has the heap refuse the set's first
# allocation, the key's copy, when its bit 1 is clear (0xF8, 0xF9, 0xFC,
# 0xFD), or its second, a new table or a rekey's, when it is set (0xFA,
# 0xFB, 0xFE, 0xFF).

seed hashmap basics
{
    b 0 1 1 1          # SET k1
    b 0 1 2 8          # SET k2 to NULL
    b 0 6; t abc; b 1  # SET "abc"
    b 1 1 1            # FIND k1
    b 1 1 2            # FIND k2: NULL, but there
    b 2 1 2            # CONTAINS k2
    b 2 1 3            # CONTAINS k3
    b 0 1 1 1          # SET k1 again
    b 3 1 1            # REMOVE k1
    b 3 1 1            # REMOVE k1 again
    b 1 6; t abc       # FIND "abc"
    b 0 0 1            # SET ""
    b 1 0              # FIND ""
    b 4 0              # ITERATE
    b 7 0              # DESTROY, to a map of ld_hashmap_create
    b 1 1 2            # FIND k2 after DESTROY
} >> "$file"

seed hashmap growth
{
    b 6 0 200          # FILL f0 to f199
    b 4 0              # ITERATE
    b 4 5              # ITERATE, stopping after 5
    b 3 1 7            # REMOVE k7, not there
    b 6 100 200        # FILL f100 to f299, half of them again
    b 5; u64 0x55555555 0x55555555   # ITERATE_REMOVE every other one
    b 4 0
    b 5; u64 0xffffffff 0xffffffff   # ITERATE_REMOVE all
    b 4 0
    b 7 0
} >> "$file"

seed hashmap churn
{
    i=0
    while [ $i -lt 64 ]; do
        b 0 1 $i 1
        b 3 1 $(((i * 7) % 64))
        i=$((i + 1))
    done
    b 4 0
} >> "$file"

seed hashmap kinds
{
    b 6 0 100          # FILL f0 to f99, in the first map, of key 00 01 .. 0f
    b 7 1              # DESTROY, to a map of the key ff fe .. f0
    i=255
    while [ $i -ge 240 ]; do b $i; i=$((i - 1)); done
    b 6 0 100          # FILL again: the same keys, placed otherwise
    b 3 1 7            # REMOVE k7, not there
    b 3 4; t f0        # REMOVE f0
    b 4 0              # ITERATE
    b 7 0              # DESTROY, to a map of ld_hashmap_create
    b 0 1 1 1          # SET k1: it takes its key
    b 6 50 100         # FILL f50 to f149
    b 7 2              # DESTROY, to another map of ld_hashmap_create
    b 6 0 200          # FILL: its key must not be the one before
    b 5; u64 0x0f0f0f0f 0x0f0f0f0f   # ITERATE_REMOVE some
    b 7 3              # DESTROY, to a map of the caller's key, which the
    b 0 1 2 1          # input's end cuts short: 00 01 02 01, then zeros
} >> "$file"

seed hashmap bulk
{
    b 6 0 200          # FILL f0 to f199
    b 0 1 9 0          # SET k9 to NULL
    b 8; u64 0x33333333 0x33333333   # REMOVE_IF some
    b 4 0              # ITERATE
    b 8; u64 0 0       # REMOVE_IF none
    b 9 1              # CLEAR, with a value_free: k9's NULL among them
    b 4 0              # ITERATE the empty table
    b 6 0 100          # FILL again: the same table, the same key
    b 8; u64 0xffffffff 0xffffffff   # REMOVE_IF all
    b 9 1              # CLEAR an empty map
    b 0 1 1 1          # SET k1
    b 9 0              # CLEAR, with no value_free
    b 7 0              # DESTROY, to a map of ld_hashmap_create
    b 9 1              # CLEAR a map with no table
    b 8; u64 0xffffffff 0xffffffff   # REMOVE_IF of a map with no table
} >> "$file"

seed hashmap pass-removals
{
    # Many keys of a few home slots, in runs that wrap past the table's
    # end, each removed inside a pass, by turns.
    b 6 0 12           # FILL f0 to f11: 12 keys in 16 slots
    b 5; u64 0x00000001 0   # ITERATE_REMOVE the first given
    b 5; u64 0x00000002 0   # the second
    b 5; u64 0x00000aaa 0   # every other one
    b 6 12 9           # FILL f12 to f20, to 12 keys again
    b 5; u64 0x00000fff 0   # ITERATE_REMOVE all
    b 6 0 96           # FILL f0 to f95: 96 keys in 128 slots
    b 5; u64 0x92492492 0x24924924   # ITERATE_REMOVE every third
    b 8; u64 0x92492492 0x24924924   # REMOVE_IF every third of the rest
    b 4 0
} >> "$file"

seed hashmap overwrites
{
    # Sets of keys the map holds at the growth threshold, 12 keys in 16
    # slots, where a set of a new key grows the table and theirs must not;
    # then new values inside passes.
    b 6 0 11           # FILL f0 to f10
    b 0 1 5 0          # SET k5 to NULL: 12 keys
    b 0 1 5 1          # SET k5 again: an overwrite
    b 1 1 5            # FIND k5
    b 6 0 11           # FILL f0 to f10 again: each an overwrite
    b 0 1 5 0          # SET k5 to NULL again
    b 1 1 5            # FIND k5: NULL, but there
    b 5; u64 0 0       # ITERATE_REMOVE none: every key gets new values
    b 8; u64 0x00000001 0   # REMOVE_IF the first given; the others get new values
    b 3 1 5            # REMOVE k5
    b 3 1 5            # REMOVE k5 again
    b 4 0              # ITERATE
} >> "$file"

# run N: the 3 bytes of the key "r" and N, below 2^14, as 7 bits a byte,
# each with its high bit set, so no byte is 0. Under weak_hashmap's hash
# (tests/fuzz/weak_hashmap.c), in a map whose key's first byte is even, as
# the first map's is, its home slot is N in every table of more slots;
# under model_hashmap's, it is a key like any other. With more bytes after
# it, to an odd length, it is another key of the same home slot.
run() { b 114 $((128 | ($1 >> 7 & 127))) $((128 | ($1 & 127))); }

seed hashmap shift-run
{
    # 1,300 keys, of home slots 0 to 1,299 under weak_hashmap's hash, each
    # in its home slot in a table of 2,048 slots; then one more of home
    # slot 0, which moves the 1,299 after slot 0 on a slot, into a stretch
    # past the shift bound, and the first map, of the caller's key, notes
    # its rekey skipped. Then that key removed, which moves them back, and
    # set again.
    i=0
    while [ $i -lt 1300 ]; do
        b 0 6; run $i; b 1     # SET "r" and i
        i=$((i + 1))
    done
    b 0 10; run 0; t zz; b 1   # SET another key of home slot 0
    b 3 10; run 0; t zz        # REMOVE it
    b 0 10; run 0; t zz; b 1   # SET it again
    b 1 6; run 650             # FIND one of the run
    b 8; u64 0x11111111 0x11111111   # REMOVE_IF some
    b 4 0                      # ITERATE
} >> "$file"

seed hashmap shift-run-random-key
{
    # As shift-run, in a map of ld_hashmap_create, whose key from the
    # kernel lays out the run, or not, as its first byte is even or odd:
    # where it does, the map rekeys at the key that passes the shift bound.
    b 7 0                      # DESTROY, to a map of ld_hashmap_create
    i=0
    while [ $i -lt 1300 ]; do
        b 0 6; run $i; b 1
        i=$((i + 1))
    done
    b 0 10; run 0; t zz; b 1
    b 3 10; run 0; t zz
    b 4 0
} >> "$file"

seed hashmap shift-stretch
{
    # Keys of home slots 0, 0, 1, 2 and on, set in that order: each lies a
    # slot past its home but the first, in one stretch, and no set moves an
    # entry; the set that makes the stretch longer than the shift bound
    # notes the rekey skipped. Then the first key removed, which moves the
    # stretch back, each entry to its home slot.
    b 0 6; run 0; b 1          # SET "r" and 0
    b 0 10; run 0; t zz; b 1   # SET another key of home slot 0
    i=1
    while [ $i -lt 1200 ]; do
        b 0 6; run $i; b 1
        i=$((i + 1))
    done
    b 3 6; run 0               # REMOVE the first
    b 0 6; run 0; b 1          # SET it again
    b 4 0
} >> "$file"

seed hashmap refusals
{
    b 0 1 1 249        # SET k1, its copy refused: no memory
    b 2 1 1            # CONTAINS k1: not there
    b 0 1 1 250        # SET k1, its table refused: no memory
    b 0 1 1 1          # SET k1
    b 0 1 1 251        # SET k1 again: an overwrite, which allocates nothing
    b 6 0 11           # FILL f0 to f10: 12 entries, all a table of 16 holds
    b 0 1 2 254        # SET k2, the table of 32 refused: no memory
    b 0 1 2 252        # SET k2, its copy refused: no memory
    b 0 1 2 2          # SET k2
    b 7 0              # DESTROY, to a map of ld_hashmap_create
    b 0 1 3 250        # SET k3, its first table refused: no memory, and no key
    b 0 1 3 3          # SET k3
    b 4 0
} >> "$file"

seed hashmap cursor
{
    b 6 0 100                          # FILL f0 to f99
    b 10 0; u64 0 0                    # NEXT: every key, new values, and passes inside
    b 10 10; u64 0 0                   # NEXT, stopped after 10
    b 10 0; u64 0x55555555 0x55555555  # NEXT, removing every other key it gives
    b 10 7; u64 0xffffffff 0xffffffff  # NEXT, removing 7, then stopped
    b 10 0; u64 0xffffffff 0xffffffff  # NEXT, removing every key
    b 10 0; u64 0 0                    # NEXT of an empty map: no pass
    b 0 1 1 1                          # SET k1
    b 10 1; u64 1 0                    # NEXT: k1 removed, then stopped
    b 4 0
} >> "$file"

seed hashmap shrink
{
    b 6 0 200                          # FILL f0 to f199: 512 slots
    b 5; u64 0xfffffffe 0xffffffff     # ITERATE_REMOVE all but every 64th: 4 left
    b 11 192                           # SHRINK, its table refused: no memory
    b 11 193                           # SHRINK, its second allocation refused: there is none
    b 11 0                             # SHRINK again: 16 slots already, nothing
    b 6 0 100                          # FILL: it grows again
    b 9 0                              # CLEAR
    b 11 0                             # SHRINK of no entries: no table
    b 0 1 1 1                          # SET k1: a table again
    b 10 0; u64 0 0
    b 7 0                              # DESTROY, to a map of ld_hashmap_create
    b 11 0                             # SHRINK of a map with no table
    b 6 0 100                          # FILL f0 to f99
    b 3 4; t f0                        # REMOVE f0
    b 8; u64 0xfffffff0 0xffffffff     # REMOVE_IF most
    b 11 0                             # SHRINK
    b 4 0
} >> "$file"

seed hashmap shrink-pile
{
    # Under weak_hashmap, keys of even length pile up in slot 0 under the
    # first map's key: f100 to f299, 200 of them, then half removed, and
    # the shrink to 256 slots, where the 100 left lie past the probe bound,
    # notes the rekey skipped; a map of ld_hashmap_create whose key piles
    # them rekeys, or skips the rekey whose table the heap refuses.
    b 6 100 200                        # FILL f100 to f299
    b 5; u64 0x55555555 0x55555555     # ITERATE_REMOVE every other: 100 left
    b 11 0                             # SHRINK to 256 slots
    b 11 193                           # SHRINK again: nothing
    b 7 0                              # DESTROY, to a map of ld_hashmap_create
    b 6 100 200
    b 5; u64 0x55555555 0x55555555
    b 11 193                           # SHRINK, a rekey's table refused
    b 10 0; u64 0 0
} >> "$file"

seed hashmap limits
{
    b 13 1                             # CREATE_WITH, a map of the caller's key 00 01 .. 0f,
    i=0
    while [ $i -lt 16 ]; do b $i; i=$((i + 1)); done
    b $((1 | 7 << 3)); u32 4           # at most 5 entries, and no limit on the bytes
    b 6 0 10                           # FILL f0 to f9: 5, then each refused
    b 0 1 1 1                          # SET k1: refused
    b 0 1 1 248                        # SET k1, the heap to refuse its copy: the limit comes first
    b 0 4; t f0; b 1                   # SET f0, which the map holds: a new value
    b 3 4; t f0                        # REMOVE f0
    b 0 1 1 1                          # SET k1: taken
    b 12 $((2 | 2 << 3)); u32 $((1 | 1 << 8))   # LIMITS one below the count and the bytes: refused
    b 12 $((2 | 2 << 3)); u32 $((2 | 2 << 8))   # LIMITS at them
    b 0 1 2 1                          # SET k2: refused
    b 12 0; u32 0                      # LIMITS of 0: refused
    b 12 $((7 | 7 << 3)); u32 0        # LIMITS none
    b 6 0 200                          # FILL f0 to f199
    b 12 $((7 | 2 << 3)); u32 $((2 << 8))       # LIMITS at the bytes held
    b 6 200 20                         # FILL: each refused
    b 5; u64 0x55555555 0x55555555     # ITERATE_REMOVE every other one
    b 11 0                             # SHRINK: never refused
    b 6 200 20                         # FILL: room again
    b 9 0                              # CLEAR
    b 7 0                              # DESTROY: the limits stay; a map of none
} >> "$file"

seed hashmap limit-growth
{
    b 6 0 12                           # FILL f0 to f11: 12 entries in 16 slots, 3/4 of them
    b 12 $((7 | 3 << 3)); u32 $((100 << 8))     # LIMITS 100 bytes past what the map holds
    b 0 1 1 1                          # SET k1: room for its copy, not for 32 slots
    b 0 1 1 250                        # SET k1, the heap to refuse the table: the limit comes first
    b 12 $((7 | 4 << 3)); u32 $((1 << 8))       # LIMITS 2 KiB
    b 0 1 1 1                          # SET k1: 32 slots
    b 6 20 40                          # FILL f20 to f59: up to what 2 KiB holds
    b 13 0; b $((3 | 1 << 3)); u32 $((511 << 8 | 100))   # CREATE_WITH, of ld_hashmap_create, 100 entries, 512 bytes
    b 0 1 1 1                          # SET k1: refused, as 16 slots are 512 bytes; no key taken
    b 0 0 1                            # SET "": refused too, its copy 1 byte
    b 12 $((7 | 7 << 3)); u32 0        # LIMITS none
    b 0 1 1 1                          # SET k1: it takes its key
    b 13 0; b 0; u32 0                 # CREATE_WITH limits of 0
    b 0 1 1 1                          # SET k1: refused
    b 11 0                             # SHRINK: nothing
} >> "$file"

# --- model_bytemap: operations (see model_bytemap.c) ---
#
# Kinds: 0 SET (a key, a value byte), 1 INSERT (a key, a value byte, the
# value written through the place it gives), 2 FIND, 3 CONTAINS, 4 TEXT
# (ld_hashmap_find of the key's bytes without its NULs), 5 REMOVE (a key
# each), 6 ITERATE (a byte, where to stop), 7 ITERATE_REMOVE (8 bytes),
# 8 FILL (a base and a count: keys "f", a NUL and two bytes), 9 DESTROY (a
# byte: bit 0 for a map of the caller's key, with the 16 bytes after it,
# bit 1 for borrowed keys), 10 REMOVE_IF (8 bytes), 11 CLEAR (a byte),
# 12 NEXT (a byte and 8 bytes), 13 SHRINK (a byte), 14 LIMITS (limits),
# 15 CREATE_WITH (DESTROY's bytes, then limits), 16 RESERVE (a u16, whose
# low 12 bits are how many more, then a byte, from 0xC0 up for the heap to
# refuse the table). Limits and value bytes are model_hashmap's. A key is
# a byte, whose low 2 bits pick its form: 0 for (byte >> 2) % 17 bytes of
# the input, NULs and all; 1 for "k" and the next byte; 2 for a long key
# of 64 + 8 * (byte >> 2) bytes, all 'L' but its last, the next byte; 3
# for (byte >> 2) % 4 NULs, at a NULL pointer when there are none and bit
# 4 is set, as 19 gives. The first map copies its keys, under the
# caller's key 00 01 .. 0f.

# raw TEXT...: the key spec of the bytes given, then them.
raw() { b $(($# << 2)); b "$@"; }

# The key of no bytes at a NULL pointer (spec 19) and at one that is not
# (spec 3): one key, in a map of copied keys and then one of borrowed.
seed bytemap null-empty
{
    for kind in 0 2; do
        b 9 $kind          # DESTROY, then copied keys (0) or borrowed (2)
        b 0 19 1           # SET (NULL, 0) to 1
        b 2 3              # FIND ("", 0): there
        b 1 3 2            # INSERT ("", 0): found
        b 0 3 3            # SET ("", 0): the same key
        b 0 1 7 4          # SET "k" 7
        b 12 0; u64 0 0    # NEXT over both
        b 5 19             # REMOVE (NULL, 0)
        b 3 19             # CONTAINS (NULL, 0): no
        b 1 19 5           # INSERT (NULL, 0): added
        b 6 0              # ITERATE
        b 11 0             # CLEAR
    done
} >> "$file"

seed bytemap basics
{
    b 0 1 1 1              # SET "k" 1
    b 0 1 0 2              # SET "k" NUL
    b 0; raw 97 0 98; b 3  # SET "a" NUL "b"
    b 0; raw 97 0 99; b 4  # SET "a" NUL "c"
    b 0; raw 97; b 5       # SET "a"
    b 0; raw 97 0; b 6     # SET "a" NUL
    b 0 3 8                # SET the key of no bytes, to NULL
    b 0 7 9                # SET one NUL
    b 0 11 10              # SET two NULs
    b 0 15 11              # SET three NULs
    b 0 2 65 12            # SET a long key of 64 bytes ending in "A"
    b 0 2 66 13            # SET one ending in "B": equal up to the last byte
    b 0 254 66 14          # SET one of 568 bytes ending in "B"
    b 2 1 0                # FIND "k" NUL
    b 2; raw 97 0 98       # FIND "a" NUL "b"
    b 2; raw 97 0 100      # FIND "a" NUL "d": not there
    b 2 3                  # FIND the key of no bytes: NULL, but there
    b 3 15                 # CONTAINS three NULs
    b 3 19                 # CONTAINS (19 >> 2) % 4 = 0 NULs, at NULL: the key of no bytes again
    b 3 2 67               # CONTAINS a long key ending in "C": no
    b 4; raw 97 0 98       # TEXT "ab": no
    b 4; raw 97 0          # TEXT "a"
    b 4 1 0                # TEXT "k"
    b 1 1 1 17             # INSERT "k" 1: found
    b 1 1 2 18             # INSERT "k" 2: added
    b 1 3 19               # INSERT the key of no bytes: found
    b 0 1 1 20             # SET "k" 1 again
    b 5; raw 97 0          # REMOVE "a" NUL
    b 5; raw 97 0          # REMOVE it again
    b 5 2 65               # REMOVE the long key ending in "A"
    b 0 2 65 21            # SET it again
    b 6 0                  # ITERATE
    b 6 3                  # ITERATE, stopping after 3
    b 7; u64 0x55555555 0  # ITERATE_REMOVE every other one
    b 12 0; u64 0x00000009 0   # NEXT, removing the first and the fourth
    b 10; u64 0x00000003 0     # REMOVE_IF the first two
    b 13 0                 # SHRINK
    b 11 1                 # CLEAR with a value_free
    b 0 1 1 22             # SET "k" 1 into the table kept
    b 13 0                 # SHRINK
} >> "$file"

seed bytemap borrowed
{
    b 9 2                  # DESTROY, to a map of borrowed keys of ld_bytemap_create
    b 0 1 1 1              # SET "k" 1
    b 0 1 1 2              # SET "k" 1 again: the same bytes at another address
    b 1 1 1 3              # INSERT "k" 1: found, the pointer kept
    b 0; raw 0 0 7; b 4    # SET NUL NUL 7
    b 0 2 9 5              # SET a long key
    b 8 0 40               # FILL 40, by set and by insert
    b 5 1 1                # REMOVE "k" 1: its block let go
    b 2 1 1                # FIND "k" 1: gone
    b 0 1 1 6              # SET "k" 1 again
    b 7; u64 0x0f0f0f0f 0  # ITERATE_REMOVE some, new values and pointers for the rest
    b 12 0; u64 0x30303030 0   # NEXT, removing some
    b 10; u64 0x11111111 0     # REMOVE_IF some
    b 11 1                 # CLEAR with a value_free
    b 8 100 30             # FILL 30
    b 16; u16 500; b 0     # RESERVE 500 more
    b 8 200 200            # FILL 200: no growth
    b 13 0                 # SHRINK
    b 9 3; t borrowedkeys0123  # DESTROY, to a map of borrowed keys of the caller's key
    b 0 1 1 1
    b 1 1 2 2
    b 4 1 1                # TEXT "k" 1, borrowed
    b 9 0                  # DESTROY, to a map of copied keys of ld_bytemap_create
    b 0 1 1 1
} >> "$file"

seed bytemap reserve
{
    b 16; u16 0; b 0       # RESERVE none: nothing
    b 16; u16 12; b 0      # RESERVE 12: 16 slots
    b 8 0 12               # FILL 12: no growth
    b 16; u16 1; b 0xC0    # RESERVE 1 more, its table refused
    b 16; u16 1; b 0       # RESERVE 1 more: 32 slots
    b 8 12 12              # FILL 12 more
    b 16; u16 1000; b 0    # RESERVE 1000 more: 2,048 slots
    b 8 24 255             # FILL 255
    b 16; u16 4095; b 0    # RESERVE 4,095 more
    b 13 0                 # SHRINK
    b 15 0; b $((3 | 3 << 3)); u32 $((300 << 8 | 100))   # CREATE_WITH 100 entries, 300 + bytes held
    b 16; u16 101; b 0     # RESERVE past max_count: NOSPC
    b 16; u16 50; b 0      # RESERVE 50: 128 slots, past max_bytes: NOSPC
    b 16; u16 8; b 0       # RESERVE 8: 16 slots, within
    b 15 2; b 0; u32 0     # CREATE_WITH, borrowed, limits of 0
    b 16; u16 1; b 0       # RESERVE: INVAL
    b 16; u16 0; b 0       # RESERVE none: nothing
} >> "$file"

seed bytemap refusals
{
    b 0 1 1 248            # SET "k" 1, its copy refused
    b 0 1 1 250            # SET "k" 1, its table refused
    b 0 1 1 1              # SET "k" 1
    b 0 1 1 248            # SET "k" 1 again: allocates nothing
    b 1 1 2 249            # INSERT "k" 2, its copy refused
    b 1 1 2 251            # INSERT "k" 2, its second allocation, none, refused
    b 9 2                  # DESTROY, to borrowed keys
    b 0 1 1 248            # SET "k" 1, its table refused
    b 0 1 1 1
    b 1 1 2 248            # INSERT "k" 2: no allocation to refuse
    b 13 192               # SHRINK, its table refused
} >> "$file"

seed bytemap limits
{
    b 14 $((7 | 4 << 3)); u32 $((1 << 8))   # LIMITS 2 KiB
    b 0 1 1 1
    b 8 0 60               # FILL up to what 2 KiB holds
    b 14 $((1 | 7 << 3)); u32 3   # LIMITS 4 entries: NOSPC
    b 15 2; b $((7 | 2 << 3)); u32 0   # CREATE_WITH, borrowed, max_bytes about what is held
    b 0 1 1 1
    b 0 2 9 2              # a long key: no bytes counted
} >> "$file"

seed bytemap pile
{
    # Under weak_bytemap's hash, in the first map, keys of even length pile
    # up in slot 0: "k" and a byte, and the FILL keys; past the probe bound
    # of 128 slots at the 80th, which the caller's key counts skipped.
    i=0
    while [ $i -lt 120 ]; do
        b 0 1 $i 1
        i=$((i + 1))
    done
    b 5 1 7                # REMOVE one
    b 6 0                  # ITERATE
    b 9 0                  # DESTROY, to ld_bytemap_create
    b 16; u16 1000; b 0    # RESERVE 1000: one table, and its key
    i=0
    while [ $i -lt 200 ]; do
        b 1 1 $i 1         # INSERT: a rekey, where the key piles them, and no other table
        i=$((i + 1))
    done
    b 13 0                 # SHRINK
} >> "$file"

seed bytemap shift-run
{
    # 1,200 keys "r" and two bytes of home slots 0 to 1,199 under
    # weak_bytemap's hash, then one more of home slot 0, past the shift
    # bound; in a map reserved for them.
    b 9 1; b 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15   # DESTROY, to copied keys of key 00 01 .. 0f
    b 16; u16 1300; b 0
    i=0
    while [ $i -lt 1200 ]; do
        b 0 12; run $i; b 1
        i=$((i + 1))
    done
    b 0 20; run 0; t zz; b 1   # another key of home slot 0
    b 5 20; run 0; t zz
    b 6 0
} >> "$file"

# --- diff_siphash: a key, an offset and a message (see diff_siphash.c) ---
#
# 16 bytes of key, a byte whose low 3 bits are the offset of the key and
# the message in their blocks, then the message, of any length: each of
# its prefixes of 0 to 256 bytes is hashed, and the whole of it.

# bytes FIRST COUNT: COUNT bytes, FIRST, FIRST + 1, .. modulo 256.
bytes() {
    i=0
    while [ $i -lt "$2" ]; do
        b $((($1 + i) & 255))
        i=$((i + 1))
    done
}

seed siphash empty
seed siphash key-only
bytes 0 16 >> "$file"
seed siphash short
{ bytes 0 16; b 3; bytes 0 7; } >> "$file"
seed siphash words
{ bytes 16 16; b 5; bytes 100 64; } >> "$file"
seed siphash long
{ bytes 200 16; b 7; bytes 1 300; } >> "$file"

# --- model_array: operations (see model_array.c) ---
#
# Kinds: 0 PUSH (an element), 1 POP (a byte, odd for out in the buffer,
# at the offset of a u32 after it, even for a block), 2 GET (an index),
# 3 INSERT (an index, an element), 4 REMOVE (an index), 5 RESERVE (a
# byte, modulo 6: 0 small, 1 past the capacity, 2 at the heap's budget,
# 3 at SIZE_MAX / size, 4 at SIZE_MAX / 2, 5 at SIZE_MAX; then a u32, a few
# either side), 6 CLEAR, 7 FILL (a count), 8 DESTROY, 9 CREATE (a byte,
# the size: 0 1 2 3 4 5 7 8 12 16 24 33 64 72 100 129, by its value modulo
# 16), 10 HEAP_FAIL, 11 APPEND (a range), 12 INSERT_RANGE (an index, a
# range), 13 REMOVE_RANGE (an index, a count), 14 SWAP_REMOVE (an index),
# 15 SHRINK. An element is a byte, modulo 4: 0 or 1 a new one, 2
# element (a u16) modulo the count, 3 the bytes at offset (a u32) of the
# buffer. An index is a byte, modulo 4: 0 or 1 (a u16) modulo the count,
# 2 the count and (a u16) modulo 3, 3 SIZE_MAX less (a u16) modulo 3. A
# range is a byte, modulo 5: 0 or 1 new elements, 2 the array's own from
# element (a u32) modulo the count and 1, 3 from offset (a u32) of the
# buffer, 4 at UINTPTR_MAX less (a u32) modulo 64; the u32 comes before
# the count. A count is a byte, modulo 8: 0 none, 1 to 3 one and (a u16)
# modulo 16, 4 (a u16) modulo 400, 5 the heap's budget in elements less
# 1, and (a u16) modulo 4, 6 SIZE_MAX / size, one past it when (a u16) is
# odd, 7 SIZE_MAX less (a u16) modulo 4. 16 LIMITS (limits), 17
# CREATE_WITH (CREATE's byte, then limits). Limits are a byte, whose low 3
# bits pick max_count: 0 none, 1 one and (the u32 after) modulo 16, 2 the
# capacity less 2 and (the u32) modulo 5, 3 the count and (the u32)
# modulo 64, 4 the heap's budget in elements less 2 and (the u32) modulo
# 5, 5 LD_NO_LIMIT less 1 and (the u32) modulo 2, 6 and 7 LD_NO_LIMIT;
# and whose next 3 bits pick max_bytes, of the u32 shifted right by 8: 0
# none, 1 one and it modulo 256, 2 the buffer's bytes less 2 and it modulo
# 5, 3 the count and it modulo 64, in elements, and a part of one, 4 the
# heap's budget less 2 and it modulo 5, 5 LD_NO_LIMIT less 1 and it
# modulo 2, 6 and 7 LD_NO_LIMIT. The first array is of 8-byte elements.

seed array basics
{
    b 0 0              # PUSH
    b 0 0              # PUSH
    b 2 0; u16 1       # GET 1
    b 2 2; u16 0       # GET at the count: NULL
    b 2 3; u16 0       # GET at SIZE_MAX: NULL
    b 3 0; u16 0; b 0  # INSERT at 0
    b 3 2; u16 0; b 0  # INSERT at the count
    b 3 2; u16 1; b 0  # INSERT past the count: LC_ERR_INVAL
    b 4 0; u16 1       # REMOVE 1
    b 4 2; u16 0       # REMOVE at the count: LC_ERR_INVAL
    b 4 3; u16 0       # REMOVE at SIZE_MAX: LC_ERR_INVAL
    b 1 0              # POP
    b 6                # CLEAR
    b 1 0              # POP of an empty array: false
    b 8                # DESTROY
    b 0 0              # PUSH after DESTROY
    b 8                # DESTROY
    b 8                # DESTROY again
} >> "$file"

seed array growth
{
    b 7 8              # FILL 8: the first buffer, full
    b 0 0              # PUSH: 16
    b 7 200            # FILL 200: 32, 64, 128 and 256
    b 5 0; u32 10      # RESERVE 10: no growth
    b 5 1; u32 1000    # RESERVE past the capacity
    b 5 2; u32 2       # RESERVE 8,192 of 8 bytes: the heap's budget, whole
    b 5 2; u32 3       # RESERVE 8,193: past it, refused
    b 5 3; u32 2       # RESERVE SIZE_MAX / 8: its size does not fit
    b 5 4; u32 2       # RESERVE SIZE_MAX / 2
    b 5 5; u32 0       # RESERVE SIZE_MAX
    b 6                # CLEAR: the buffer kept
    b 7 20             # FILL 20
    b 9 0              # CREATE, of 0-byte elements
    b 5 0; u32 0       # RESERVE 0: LC_ERR_INVAL
    b 0 0              # PUSH: LC_ERR_INVAL
    b 3 0; u16 0; b 0  # INSERT: LC_ERR_INVAL
    b 1 0              # POP: false
    b 9 15             # CREATE, of 129-byte elements
    b 5 2; u32 2       # RESERVE at the heap's budget
    b 7 255            # FILL 255
    b 7 255            # FILL 255: to the budget, then refused
} >> "$file"

seed array alias
{
    b 7 5              # FILL 5
    b 0 2; u16 1       # PUSH element 1
    b 0 3; u32 3       # PUSH the bytes across slots 0 and 1
    b 3 0; u16 0; b 2; u16 4    # INSERT at 0 element 4, in the tail
    b 3 0; u16 2; b 3; u32 60   # INSERT at 2 the bytes at 60, full: a growth
    b 1 0              # POP: the slot past the count holds it
    b 0 3; u32 64      # PUSH the slot just popped
    b 1 0              # POP
    b 3 0; u16 1; b 3; u32 68   # INSERT at 1 the bytes across the count
    b 1 1; u32 0       # POP into the buffer, at 0
    b 1 1; u32 4       # POP into the buffer, across two slots
    b 1 1; u32 56      # POP into the slot popped
    b 6                # CLEAR
    b 0 3; u32 8       # PUSH the bytes CLEAR left
    b 3 0; u16 0; b 3; u32 9    # INSERT at 0 the bytes across 1 and 2
} >> "$file"

seed array sizes
{
    i=0
    while [ $i -lt 16 ]; do
        b 9 $i             # CREATE of each size
        b 7 9              # FILL 9: a growth
        b 3 0; u16 3; b 3; u32 7    # INSERT at 3 the bytes at 7
        b 3 0; u16 0; b 2; u16 8    # INSERT at 0 the last element
        b 4 0; u16 0       # REMOVE 0
        b 1 1; u32 5       # POP into the buffer at 5
        b 2 0; u16 2       # GET 2
        b 5 3; u32 3       # RESERVE past SIZE_MAX / size
        i=$((i + 1))
    done
} >> "$file"

seed array nomem
{
    b 10               # HEAP_FAIL
    b 0 0              # PUSH: the first growth refused
    b 0 0              # PUSH
    b 7 7              # FILL 7: full
    b 10               # HEAP_FAIL
    b 3 0; u16 0; b 0  # INSERT at 0: refused
    b 10               # HEAP_FAIL
    b 5 0; u32 4       # RESERVE 4: no growth, so the heap stays armed
    b 4 0; u16 0       # REMOVE 0
    b 0 2; u16 2       # PUSH element 2: no growth
    b 5 1; u32 100     # RESERVE past the capacity: refused
    b 5 1; u32 100     # RESERVE again
    b 10               # HEAP_FAIL
    b 8                # DESTROY: no allocation, so it stays armed
    b 0 0              # PUSH: refused
} >> "$file"

seed array ranges
{
    b 11 0; u32 0; b 1; u16 4          # APPEND 5 new: a buffer of 8
    b 11 2; u32 0; b 1; u16 4          # APPEND its own 5, across a growth to 16
    b 11 2; u32 3; b 1; u16 15         # APPEND 16 from element 3, past the buffer's end
    b 12 0; u16 2; b 2; u32 1; b 1; u16 6        # INSERT_RANGE at 2 its own 7 from 1, across a growth
    b 12 0; u16 0; b 3; u32 13; b 1; u16 2       # INSERT_RANGE at 0 the 3 from byte 13
    b 13 0; u16 1; b 1; u16 3          # REMOVE_RANGE of 4 at 1
    b 13 2; u16 0; b 1; u16 0          # REMOVE_RANGE of 1 at the count
    b 13 0; u16 0; b 7; u16 0          # REMOVE_RANGE of SIZE_MAX at 0
    b 14 0; u16 0                      # SWAP_REMOVE 0
    b 14 2; u16 0                      # SWAP_REMOVE at the count
    b 15                               # SHRINK: 15 of 32
    b 11 0; u32 0; b 1; u16 0          # APPEND 1: a growth from 15, to 30
    b 15                               # SHRINK to 16
    b 6 15                             # CLEAR, SHRINK: the buffer freed
    b 11 0; u32 0; b 0; u16 0          # APPEND none
    b 13 0; u16 0; b 0; u16 0          # REMOVE_RANGE of none
    b 7 9                              # FILL 9
    b 12 2; u16 0; b 2; u32 9; b 1; u16 3        # INSERT_RANGE at the count of 4 from its spare capacity
} >> "$file"

seed array range-wraps
{
    b 7 20                             # FILL 20
    b 11 0; u32 0; b 6; u16 1          # APPEND SIZE_MAX / 8 + 1: its size wraps
    b 11 0; u32 0; b 6; u16 0          # APPEND SIZE_MAX / 8, from no memory
    b 11 0; u32 0; b 7; u16 0          # APPEND SIZE_MAX
    b 11 4; u32 10; b 1; u16 3         # APPEND 4 from 10 bytes below the top: wraps
    b 11 4; u32 63; b 1; u16 3         # APPEND 4 from 63 bytes below the top: none
    b 11 0; u32 0; b 5; u16 0          # APPEND the budget's elements: no memory
    b 12 0; u16 0; b 0; u32 0; b 6; u16 1        # INSERT_RANGE whose size wraps
    b 12 3; u16 0; b 0; u32 0; b 1; u16 0        # INSERT_RANGE at SIZE_MAX
    b 10                               # HEAP_FAIL
    b 11 0; u32 0; b 1; u16 15         # APPEND 16: its growth refused
    b 10 15                            # HEAP_FAIL, SHRINK: refused
    b 15                               # SHRINK
    b 9 0                              # CREATE of size 0
    b 11 0; u32 0; b 1; u16 1          # APPEND to elements of size 0
    b 12 0; u16 0; b 0; u32 0; b 1; u16 1        # INSERT_RANGE of them
    b 15                               # SHRINK: nothing
} >> "$file"

seed array limits
{
    b 17 7 $((1 | 6 << 3)); u32 10     # CREATE_WITH 8-byte elements, at most 11
    b 7 20                             # FILL: 8, then 11, then refused
    b 0 0                              # PUSH: refused
    b 3 0; u16 0; b 0                  # INSERT at 0: refused
    b 11 0; u32 0; b 1; u16 0          # APPEND 1: refused
    b 12 0; u16 0; b 0; u32 0; b 1; u16 2        # INSERT_RANGE 3 at 0: refused
    b 5 1; u32 0                       # RESERVE the capacity: nothing to do
    b 5 1; u32 1                       # RESERVE one past it: refused
    b 1 0                              # POP
    b 0 0                              # PUSH: taken again
    b 13 0; u16 0; b 1; u16 4          # REMOVE_RANGE 5 at 0
    b 11 0; u32 0; b 1; u16 7          # APPEND 8: refused
    b 11 0; u32 0; b 1; u16 4          # APPEND 5: taken
    b 15                               # SHRINK
    b 16 $((2 | 2 << 3)); u32 $((1 | 1 << 8))    # LIMITS one below the capacity and its bytes: refused
    b 16 $((2 | 2 << 3)); u32 $((2 | 2 << 8))    # LIMITS at them
    b 0 0                              # PUSH: refused
    b 16 0; u32 0                      # LIMITS of 0: refused
    b 16 $((6 | 6 << 3)); u32 0        # LIMITS none
    b 7 30                             # FILL: past 11
    b 8                                # DESTROY: the limits stay
    b 7 3
} >> "$file"

seed array limit-bytes
{
    b 17 2 $((6 | 1 << 3)); u32 $((99 << 8))     # CREATE_WITH 2-byte elements, 100 bytes: 50 of them
    b 7 60                             # FILL: 8, 16, 32, 50, then refused
    b 5 4; u32 0                       # RESERVE SIZE_MAX / 2 - 2: past the limit
    b 5 3; u32 4                       # RESERVE SIZE_MAX / 2 + 2: its size does not fit, which comes first
    b 9 7                              # CREATE 8-byte elements, no limits
    b 16 $((6 | 4 << 3)); u32 0        # LIMITS 2 bytes below the heap's budget
    b 5 2; u32 2                       # RESERVE the budget's elements: refused
    b 5 2; u32 1                       # RESERVE one fewer: taken, cut to what the limit holds
    b 17 0 $((1 | 6 << 3)); u32 0      # CREATE_WITH elements of size 0
    b 0 0                              # PUSH: refused for the size
    b 17 13 0; u32 0                   # CREATE_WITH 72-byte elements, limits of 0
    b 0 0                              # PUSH: refused
    b 5 0; u32 0                       # RESERVE 0: nothing to do
    b 15                               # SHRINK: nothing
    b 16 $((1 | 6 << 3)); u32 2        # LIMITS 3 elements
    b 7 5                              # FILL: 3, then refused
    b 10 0 0                           # HEAP_FAIL, PUSH: refused by the limit before the heap
    b 1 0 0 0                          # POP, PUSH: no growth, so the heap is not asked
} >> "$file"

# --- model_list: operations (see model_list.c) ---
#
# Kinds: 0 PUSH_FRONT, 1 PUSH_BACK (a list, a node), 2 REMOVE (a node, a
# list for a node not linked), 3 POP_FRONT, 4 POP_BACK (a list), 5
# NODE_INIT, 6 ZERO (a node), 7 INIT (a list), 8 REMOVE_SAFE (a list, 8
# bytes, which nodes to remove), 9 INSERT_BEFORE, 10 INSERT_AFTER (a
# list, a place, a node), 11 SPLICE (a list, which the other is spliced
# into, a place: 0 modulo 4 for the back, else before the node at the
# byte divided by 4). A list is a byte, even for A and odd for
# B; a node a byte, modulo 128; a place a byte, modulo the list's length. The pool's even nodes start zeroed, its
# odd ones never initialized; a push of a node that is not ready pushes
# the next that is.

seed list basics
{
    b 0 0 0            # PUSH_FRONT A 0
    b 1 0 2            # PUSH_BACK A 2
    b 1 1 4            # PUSH_BACK B 4
    b 0 0 6            # PUSH_FRONT A 6
    b 3 0              # POP_FRONT A: 6
    b 4 1              # POP_BACK B: 4
    b 4 1              # POP_BACK B, empty: NULL
    b 2 2 0            # REMOVE 2, from A
    b 2 2 1            # REMOVE 2, not linked, from B: nothing
    b 3 0              # POP_FRONT A: 0
    b 3 0              # POP_FRONT A, empty: NULL
} >> "$file"

seed list ready
{
    b 0 0 1            # PUSH_FRONT A 1, never initialized: 2 instead
    b 5 1              # NODE_INIT 1
    b 0 0 1            # PUSH_FRONT A 1
    b 6 3              # ZERO 3
    b 1 1 3            # PUSH_BACK B 3
    b 5 3              # NODE_INIT 3, in B: nothing
    b 2 1 0            # REMOVE 1
    b 2 3 0            # REMOVE 3
    b 1 0 3            # PUSH_BACK A 3
    b 4 0              # POP_BACK A
} >> "$file"

seed list init-again
{
    i=0
    # 20 nodes in A
    while [ $i -lt 20 ]; do b 1 0 $((i * 2)); i=$((i + 1)); done
    b 7 0              # INIT A: the 20 keep their links, out of both
    b 1 0 0            # PUSH_BACK A 0: not ready, so another
    b 5 2              # NODE_INIT 2
    b 1 1 2            # PUSH_BACK B 2
    b 6 4              # ZERO 4
    b 0 1 4            # PUSH_FRONT B 4
    b 7 1              # INIT B
    b 7 1              # INIT B again, empty
    b 3 0              # POP_FRONT A
} >> "$file"

seed list remove-safe
{
    i=0
    while [ $i -lt 30 ]; do b $((i % 2)) 0 $((i * 2)); i=$((i + 1)); done
    b 8 0; u64 0x55555555 0x55555555   # every other one
    b 8 0; u64 0x00000001 0            # the first
    b 8 0; u64 0 0x80000000            # the 64th, past the end
    b 8 0; u64 0xffffffff 0xffffffff   # all
    b 8 1; u64 0xffffffff 0xffffffff   # all of an empty list
} >> "$file"

seed list churn
{
    i=0
    while [ $i -lt 64 ]; do
        b $((i % 2)) $((i % 3 == 0)) $((i * 2))   # push onto A or B
        b 2 $(((i * 14) % 128)) 0                 # REMOVE another, where it is
        i=$((i + 1))
    done
    b 3 0; b 4 0; b 3 1; b 4 1
} >> "$file"

seed list insert-splice
{
    b 1 0 0  1 0 2  1 0 4              # PUSH_BACK 0, 2 and 4 onto A
    b 9 0 0 6                          # INSERT_BEFORE A's first: 6
    b 10 0 3 8                         # INSERT_AFTER A's last: 8
    b 10 0 1 10                        # INSERT_AFTER A's second: 10
    b 9 1 0 12                         # INSERT_BEFORE in B, which is empty: nothing
    b 1 1 14  1 1 16                   # PUSH_BACK 14 and 16 onto B
    b 11 0 0                           # SPLICE B into A, at its back
    b 11 1 0                           # SPLICE A into B, which is empty
    b 11 0 1                           # SPLICE B into A, which is empty: at its back
    b 1 1 18                           # PUSH_BACK 18 onto B
    b 11 0 5                           # SPLICE B into A, before its second
    b 11 0 6                           # SPLICE B, empty, into A: nothing
    b 11 1 2                           # SPLICE A into B
    b 9 1 9 20                         # INSERT_BEFORE B's first: 20
    b 4 1 3 1                          # POP_BACK, POP_FRONT of B
    b 8 1; u64 0x55555555 0x55555555   # REMOVE_SAFE of B
} >> "$file"

# --- model_ringbuf: operations (see model_ringbuf.c) ---
#
# Kinds: 0 PUSH, 1 POP, 2 PEEK, 3 FILL (a count), 4 DRAIN (a count), 5
# CLEAR, 6 INIT (a byte, the size: 0 1 2 3 4 7 8 16 24 33 64 100, by its
# value modulo 12; a byte, modulo 6: 0 small, 1 a power of 2 or one
# either side, 2 at the heap's budget, 3 at SIZE_MAX / 2, 4 past the
# elements whose size fits, 5 SIZE_MAX; then a u16), 7 DESTROY, 8 ZERO,
# 9 ADVANCE (a byte: head and tail at SIZE_MAX less it), 10 HEAP_FAIL,
# 11 PUSH_N, 12 POP_N (a count), 13 RESERVE, 14 PEEK_SPAN (a byte: the
# elements to commit or release, modulo the span and 1). A count is a
# byte, modulo 6: 0 none, 1 or 2 one and (a u16) modulo the capacity and
# 4, 3 (a u16) modulo 300, 4 SIZE_MAX / size, one past it when (a u16) is
# odd, 5 SIZE_MAX less (a u16) modulo 4. 15 INIT_WITH (INIT's bytes,
# then limits: a byte, whose low 3 bits pick max_count: 0 none, 1 one and
# (the u32 after) modulo 8, 2 the capacity less 2 and (the u32) modulo 5,
# 3 (the u32) modulo 300, 4 LD_NO_LIMIT less 1 and (the u32) modulo 2, 5
# to 7 LD_NO_LIMIT; and whose next 3 bits pick max_bytes, of the u32
# shifted right by 8: 0 none, 1 one and it modulo 256, 2 the buffer's
# bytes less 2 and it modulo 5, 3 it modulo the heap's budget and 1, 4
# LD_NO_LIMIT less 1 and it modulo 2, 5 to 7 LD_NO_LIMIT).
# The first ring is of 8-byte elements and capacity 4.

seed ringbuf basics
{
    b 0 0 2 1 2        # PUSH, PUSH, PEEK, POP, PEEK
    b 0 0 0            # PUSH three: full
    b 0                # PUSH: LC_ERR_FULL
    b 2 1 1 1 1        # PEEK, POP all
    b 1 2              # POP and PEEK of an empty ring
    b 3 9 4 9          # FILL, DRAIN
    b 0 0 5            # PUSH two, CLEAR
    b 2 1              # PEEK, POP: empty
    b 7 1 2 0 7        # DESTROY; POP, PEEK, PUSH of no buffer; DESTROY
} >> "$file"

seed ringbuf wrap
{
    i=0
    while [ $i -lt 20 ]; do
        b 3 3 2 4 2 2 0 2   # FILL 3, PEEK, DRAIN 2, PEEK, PUSH, PEEK
        i=$((i + 1))
    done
    b 6 1 1; u16 5      # INIT of 1-byte elements, capacity 32
    b 3 255 4 255
    b 6 11 0; u16 1     # INIT of 100-byte elements, capacity 1
    b 0 0 2 1 1         # PUSH, PUSH: full, PEEK, POP, POP
} >> "$file"

seed ringbuf init
{
    b 6 0 0; u16 5      # INIT of size 0: LC_ERR_INVAL
    b 0 1               # PUSH (not made), POP
    b 6 6 0; u16 0      # INIT of 8 bytes, min 0: capacity 1
    b 6 6 1; u16 10     # min 1023: capacity 1024
    b 6 6 1; u16 266    # min 1025: 2048
    b 6 6 2; u16 1      # min 8192: the heap's budget, whole
    b 6 6 2; u16 2      # min 8193: past it, refused
    b 6 6 3; u16 0      # min SIZE_MAX / 2: its size does not fit
    b 6 6 3; u16 1      # min SIZE_MAX / 2 + 1: the same
    b 6 6 3; u16 2      # min SIZE_MAX / 2 + 2: above the bound
    b 6 2 4; u16 0      # 2-byte elements, min 2^62: 2^63 bytes, refused
    b 6 3 4; u16 0      # 3-byte elements: the size does not fit
    b 6 6 5; u16 0      # min SIZE_MAX
    b 10                # HEAP_FAIL
    b 6 6 0; u16 7      # INIT: refused
    b 6 6 0; u16 7      # INIT
    b 3 9               # FILL
    b 8                 # ZERO, after DESTROY
    b 0 1 2 7           # PUSH, POP, PEEK, DESTROY of a zeroed ring
} >> "$file"

seed ringbuf spans
{
    b 13 2              # RESERVE: 4 slots from 0; commit 2
    b 14 1              # PEEK_SPAN: 2 from 0; release 1
    b 13 9              # RESERVE: 2 slots, to the end; commit none
    b 13 2              # RESERVE: commit 2, the tail round the end
    b 13 1              # RESERVE: 1 slot, at 0; commit it: full
    b 13 1              # RESERVE of a full ring: NULL and 0
    b 14 5              # PEEK_SPAN: 3 from 1, to the end; release 1
    b 14 2              # PEEK_SPAN: 2 to the end; release them
    b 14 1              # PEEK_SPAN: 1 at 0; release it
    b 14 1              # PEEK_SPAN of an empty ring: NULL and 0
    b 11 1; u16 9       # PUSH_N 2
    b 11 2; u16 6       # PUSH_N 7: 2 taken, full
    b 12 1; u16 2       # POP_N 3
    b 12 3; u16 200     # POP_N 200: 1 given
    b 11 4; u16 1       # PUSH_N SIZE_MAX / 8 + 1: its size wraps
    b 11 4; u16 0       # PUSH_N SIZE_MAX / 8: 4 taken
    b 12 5; u16 0       # POP_N SIZE_MAX: its size wraps
    b 12 4; u16 0       # POP_N SIZE_MAX / 8: 4 given
    b 9 1               # ADVANCE to SIZE_MAX - 1
    b 11 1; u16 3       # PUSH_N 4: the tail past SIZE_MAX
    b 14 9              # PEEK_SPAN: 2, to the end
    b 12 1; u16 2       # POP_N 3
    b 6 9 1; u16 4      # INIT of 33-byte elements, capacity 16
    b 13 7 13 255 14 4 14 255
    b 11 3; u16 100     # PUSH_N 100: to full
    b 7                 # DESTROY
    b 12 1; u16 3       # POP_N of no buffer: none
    b 14 0              # PEEK_SPAN of no buffer: NULL and 0
    b 11 1; u16 3       # PUSH_N of no buffer: not made, as it traps
} >> "$file"

seed ringbuf advance
{
    b 9 0               # ADVANCE: head and tail at SIZE_MAX
    b 3 4 2             # FILL 4: the tail past SIZE_MAX; PEEK
    b 4 2 2             # DRAIN 2, PEEK
    b 3 2 4 9 2         # FILL 2, DRAIN all, PEEK
    b 9 2               # ADVANCE to SIZE_MAX - 2
    b 0 0 0 0 0 2 1 2   # PUSH 4, and one too many; PEEK, POP, PEEK
    b 5                 # CLEAR
    b 6 9 1; u16 4      # INIT of 33-byte elements, capacity 16
    b 9 7               # ADVANCE to SIZE_MAX - 7
    b 3 20 4 3 3 20 4 20
} >> "$file"

seed ringbuf limits
{
    b 15 6 0; u16 16; b $((1 | 6 << 3)); u32 4   # INIT_WITH 8-byte elements, capacity 16, at most 5
    b 3 20                             # FILL: 5, then refused, LC_ERR_NOSPC
    b 0                                # PUSH: refused
    b 11 1; u16 3                      # PUSH_N 4: none taken
    b 13 4                             # RESERVE: no span
    b 1                                # POP
    b 13 4                             # RESERVE: one slot
    b 4 10                             # DRAIN
    b 11 1; u16 9                      # PUSH_N 10: 5 taken
    b 14 3                             # PEEK_SPAN, release 3
    b 13 9                             # RESERVE: 3 slots
    b 4 10 9 3                         # DRAIN, ADVANCE to SIZE_MAX - 3
    b 3 10 4 3 3 10                    # FILL past SIZE_MAX, DRAIN 3, FILL
    b 15 6 0; u16 16; b $((6 | 2 << 3)); u32 $((1 << 8))   # INIT_WITH max_bytes 1 below the buffer: refused
    b 15 6 0; u16 16; b $((6 | 2 << 3)); u32 $((2 << 8))   # INIT_WITH max_bytes the buffer's: taken
    b 15 6 0; u16 16; b 0; u32 0       # INIT_WITH limits of 0: refused
    b 15 6 0; u16 16; b $((2 | 6 << 3)); u32 2             # INIT_WITH at most the capacity
    b 3 20 0                           # FILL, PUSH: full, LC_ERR_FULL
    b 15 11 5; u16 0; b $((6 | 1 << 3)); u32 0   # INIT_WITH a capacity that cannot be sized, 1 byte: no memory comes first
    b 10                               # HEAP_FAIL
    b 15 6 0; u16 4; b $((1 | 6 << 3)); u32 1    # INIT_WITH, its buffer refused
    b 15 6 0; u16 4; b $((1 | 6 << 3)); u32 1    # INIT_WITH at most 2
    b 8 0                              # ZERO, PUSH: not made, as it traps
} >> "$file"

# --- model_bytes: operations (see model_bytes.c) ---
#
# Kinds: 0 APPEND (a byte, where from, modulo 8 with a block: 0 new
# bytes, 1 or 2 the buffer's own readable bytes, 3 bytes consumed, 4
# readable bytes and past their end, 5 the NUL or the room past it, 6
# from before the block into it, 7 a range that wraps; with no block,
# new bytes; then a u32, the offset; then a count), 1 RESERVE (a count;
# then, when it is given, a byte, modulo 4: 0 commit all the room, 1 or
# 2 commit (a u32) modulo the room and 1, 3 leave the reserve going on),
# 2 COMMIT (with a reserve going on, a u32, modulo the room and 1), 3
# CONSUME (a byte, modulo 4: 0 all, 1 past the count by 1 and (the u32)
# modulo 4, 2 SIZE_MAX less (the u32) modulo 4, 3 (the u32) modulo the
# count and 1; then a u32), 4 CLEAR, 5 SHRINK, 6 STREAM (a byte, the
# rounds modulo 64; a u16, the read: round i reads 1 and (it times i + 1)
# modulo 1500 bytes; a byte, eight times which is kept after each
# consume), 7 DESTROY, 8 CREATE_WITH (limits), 9 LIMITS (limits), 10
# HEAP_FAIL, 11 TEXT. A count is a byte, modulo 8: 0 none, 1 or 2 one
# and (a u16) modulo 16, 3 (the u16) modulo 400, 4 (the u16) modulo 5000,
# 5 about the heap's budget, 6 half of it and (the u16) modulo 64, 7
# SIZE_MAX less (the u16) modulo 4. Limits are max_count then max_bytes,
# each a byte, modulo 7, then a u16: 0 0 when the u16 is a multiple of 3,
# else none; 1 one and the u16 modulo 100; 2 the count less 2 and the u16
# modulo 5; 3 the capacity less 2 and the u16 modulo 5; 4 the heap's
# budget less 2 and the u16 modulo 5; 5 64 and the u16 modulo 4096; 6
# none. The first buffer is of the heap, with no limits.

seed bytes basics
{
    b 0 0; u32 0; b 1; u16 4        # APPEND 5 new bytes: the first block, of 64
    b 0 1; u32 2; b 1; u16 2        # APPEND 3 of its own, from 2
    b 11                            # TEXT
    b 1 1; u16 9; b 0               # RESERVE 10, commit all the room
    b 1 3; u16 100; b 1; u32 37     # RESERVE 100: a growth; commit 37
    b 1 1; u16 3; b 3               # RESERVE 4, left going on
    b 2; u32 2                      # COMMIT 2 of it
    b 2                             # COMMIT 0, with none going on
    b 3 3; u32 20                   # CONSUME 20
    b 0 1; u32 0; b 3; u16 50       # APPEND its own bytes, from the first
    b 3 0; u32 0                    # CONSUME all: the front again
    b 11 4 5                        # TEXT, CLEAR, SHRINK: freed
    b 0 0; u32 0; b 4; u16 3000     # APPEND 3000 new: the first block, of 4096
    b 3 3; u32 2000                 # CONSUME 2000
    b 0 0; u32 0; b 4; u16 2500     # APPEND 2500: a growth, with bytes consumed
    b 3 3; u32 2600; b 5            # CONSUME, SHRINK: a new block
    b 0 1; u32 0; b 3; u16 399      # APPEND its own: a reallocate
    b 5 7 4 5 11                    # SHRINK, DESTROY, CLEAR, SHRINK, TEXT of no block
} >> "$file"

seed bytes ranges
{
    b 0 0; u32 0; b 3; u16 40       # APPEND 40 new
    b 3 3; u32 10                   # CONSUME 10
    b 0 3; u32 3; b 1; u16 2        # APPEND of bytes consumed: refused
    b 0 4; u32 5; b 1; u16 0        # APPEND past the readable end: refused
    b 0 5; u32 0; b 1; u16 0        # APPEND of the NUL: refused
    b 0 5; u32 9; b 3; u16 9        # APPEND of the room: refused
    b 0 6; u32 7; b 1; u16 1        # APPEND from before the block: refused
    b 0 7; u32 3; b 1; u16 1        # APPEND of a range that wraps: refused
    b 0 0; u32 0; b 7; u16 0        # APPEND of SIZE_MAX bytes: refused, wraps
    b 0 0; u32 0; b 7; u16 1        # APPEND of SIZE_MAX - 1: no memory
    b 0 2; u32 5; b 1; u16 9        # APPEND its own: 10 from 5
    b 1 3; u16 30; b 3              # RESERVE 30, left going on
    b 0 5; u32 0; b 1; u16 5        # APPEND of the room: refused, the reserve kept
    b 0 0; u32 0; b 0; u16 0        # APPEND of 0: nothing, the reserve kept
    b 2; u32 7                      # COMMIT 7
    b 3 1; u32 0 3 2; u32 1         # CONSUME past the count, and SIZE_MAX - 1: refused
    b 3 0; u32 0                    # CONSUME all
} >> "$file"

seed bytes front
{
    b 0 0; u32 0; b 3; u16 62       # APPEND 62: the block of 64 full
    b 3 3; u32 50                   # CONSUME 50: 12 left
    b 0 0; u32 0; b 1; u16 4        # APPEND 5: the readable bytes to the front
    b 3 3; u32 4                    # CONSUME 4: 13 left, 4 at the front
    b 1 3; u16 60; b 0              # RESERVE 60: a growth, by a new block
    b 6 40; u16 333; b 30           # STREAM: 40 reads, keeping 240
    b 6 63; u16 1499; b 0           # STREAM: 63 reads, keeping none
    b 6 20; u16 77; b 255           # STREAM: 20 reads, keeping 2040
} >> "$file"

seed bytes limits
{
    b 8 1; u16 99; b 1; u16 99      # CREATE_WITH at most 100 readable and 100 held
    b 0 0; u32 0; b 3; u16 99       # APPEND 99: refused, with its NUL past 100
    b 0 0; u32 0; b 3; u16 98       # APPEND 98: the block of 64, then cut to 100
    b 0 0; u32 0; b 1; u16 0        # APPEND 1: refused
    b 1 0; u16 0; b 0               # RESERVE 0: no room; commit it
    b 3 3; u32 10                   # CONSUME 10
    b 0 0; u32 0; b 1; u16 7        # APPEND 8: at the limit, to the front
    b 9 1; u16 50; b 6; u16 0       # LIMITS of 51 readable: refused, past the count
    b 3 3; u32 60                   # CONSUME 60
    b 9 1; u16 50; b 1; u16 50      # LIMITS of 51 held: refused, the block is larger
    b 5                             # SHRINK
    b 9 1; u16 50; b 3; u16 2       # LIMITS: 51 readable, the capacity held
    b 1 1; u16 5; b 3               # RESERVE 6, left going on
    b 9 6; u16 0; b 6; u16 0        # LIMITS none: the reserve ended
    b 8 0; u16 3; b 6; u16 0        # CREATE_WITH a limit of 0
    b 0 0; u32 0; b 1; u16 1        # APPEND 2: refused
    b 1 0; u16 0                    # RESERVE 0: refused
    b 9 0; u16 3; b 6; u16 0        # LIMITS of 0: refused
    b 9 6; u16 0; b 6; u16 0        # LIMITS none
    b 0 0; u32 0; b 5; u16 4        # APPEND about the heap's budget: refused or the whole of it
} >> "$file"

seed bytes heap
{
    b 10                            # HEAP_FAIL
    b 0 0; u32 0; b 1; u16 4        # APPEND: the first block refused
    b 0 0; u32 0; b 3; u16 60       # APPEND 61
    b 10                            # HEAP_FAIL
    b 1 3; u16 100; b 0             # RESERVE: the reallocate refused
    b 3 3; u32 30                   # CONSUME 30
    b 10                            # HEAP_FAIL
    b 1 3; u16 100; b 0             # RESERVE: the new block refused
    b 10                            # HEAP_FAIL
    b 5                             # SHRINK: refused
    b 5 3 0; u32 0                  # SHRINK; CONSUME all
    b 1 6; u16 0; b 0               # RESERVE half the heap's budget
    b 1 5; u16 4; b 3               # RESERVE about the budget: refused, the reserve kept
    b 1 7; u16 0                    # RESERVE SIZE_MAX: no memory
    b 7                             # DESTROY
} >> "$file"

seed bytes refused
{
    b 0 0; u32 0; b 3; u16 60       # APPEND 61: the block of 64
    b 3 3; u32 30                   # CONSUME 30: 31 left, 30 at the front
    b 10                            # HEAP_FAIL
    b 0 0; u32 0; b 1; u16 15       # APPEND 16: the growth refused; the 31 to the front, and it succeeds
    b 3 3; u32 20                   # CONSUME 20
    b 10                            # HEAP_FAIL
    b 0 1; u32 3; b 1; u16 9        # APPEND 10 of its own: refused, moved, src with them
    b 10                            # HEAP_FAIL
    b 1 3; u16 50; b 0              # RESERVE 50: refused, and the block cannot hold it: no memory
    b 3 3; u32 10                   # CONSUME 10
    b 10                            # HEAP_FAIL
    b 1 1; u16 9; b 0               # RESERVE 10: refused, moved
    b 7                             # DESTROY
    b 0 0; u32 0; b 6; u16 0        # APPEND half the heap's budget: the block of 65,536
    b 3 3; u32 3000                 # CONSUME 3,000
    b 0 0; u32 0; b 6; u16 0        # APPEND half the budget: past it, refused; moved to the front
    b 0 0; u32 0; b 6; u16 0        # APPEND half the budget: no memory
} >> "$file"

# --- model_sort: sorts (see model_sort.c) ---
#
# Kinds: 0 SORT, 1 CHAOS, then: the comparison, a byte (SORT's, modulo
# 7: 0 memcmp, 1 memcmp reversed, 2 the first byte, 3 the last byte, 4 the
# first byte's class, 5 all equal, 6 memcmp's sign as INT32_MIN and
# INT32_MAX; CHAOS's, modulo 6: 0 by chance, 1 rock, paper and scissors,
# 2 before both ways, 3 after both ways, 4 each before itself, 5 memcmp
# turning round); a byte, the class's modulus or the calls before memcmp
# turns, eight to one; a u64, the seed of chance; a byte, the size: 1 2 3
# 4 5 7 8 9 12 15 16 17 24 31 32 33 64 100, by its value modulo 18; a
# u16, the count, modulo 41, or with its two high bits set, of as many as
# fit; a byte, base's offset past 16 bytes; a byte, the layout (0 from the
# input, 1 rising, 2 falling, 3 all equal, 4 a few values, 5 rising then
# falling, 6 rising with a few swapped); a byte, modulo 7, plus 2: how
# few values, or how many swaps; then the elements' bytes for layout 0, or
# two u16s for each swap of layout 6. 2 NOTHING: a byte (below). At most
# 16 sorts an input.

# one_sort KIND HOW SIZE COUNT LAYOUT: a sort with these and a seed of 1,
# a parameter of 3, base 5 bytes past a 16-byte boundary, and 6 values or
# swaps.
one_sort() { b "$1" "$2" 3; u64 1 0; b "$3"; u16 "$4"; b 5 "$5" 4; }

seed sort orders
{
    o=0
    while [ $o -lt 4 ]; do
        one_sort 0 $o 6 40 1; one_sort 0 $o 6 40 2
        one_sort 0 $o 6 40 3; one_sort 0 $o 2 40 4
        o=$((o + 1))
    done
} >> "$file"

seed sort more-orders
{
    o=4
    while [ $o -lt 7 ]; do
        one_sort 0 $o 6 40 1; one_sort 0 $o 6 40 2
        one_sort 0 $o 6 40 3; one_sort 0 $o 2 40 4
        o=$((o + 1))
    done
} >> "$file"

seed sort layouts
{
    one_sort 0 0 6 $((0xC000 + 1024)) 1   # 1,024 8-byte elements, rising
    one_sort 0 0 6 $((0xC000 + 1024)) 2   # falling
    one_sort 0 0 6 $((0xC000 + 1024)) 3   # all equal
    one_sort 0 4 6 $((0xC000 + 1024)) 4   # a few values, a few classes
    one_sort 0 1 5 $((0xC000 + 1000)) 5   # rising then falling, reversed
    one_sort 0 0 6 $((0xC000 + 500)) 6    # rising, with 6 pairs swapped:
    u16 0; u16 499; u16 1; u16 2; u16 7; u16 400; u16 250; u16 251
    u16 30; u16 31; u16 100; u16 300
    one_sort 0 2 0 40 0; bytes 7 40       # 1-byte elements from the input
    one_sort 0 0 17 9 0; bytes 3 900      # 100-byte elements from the input
} >> "$file"

seed sort sizes
{
    i=0
    while [ $i -lt 9 ]; do one_sort 0 0 $i 33 2; i=$((i + 1)); done
} >> "$file"

seed sort more-sizes
{
    i=9
    while [ $i -lt 18 ]; do one_sort 0 0 $i 33 2; i=$((i + 1)); done
} >> "$file"

seed sort chaos
chaos() {
    c=$1
    while [ $c -lt $2 ]; do
        one_sort 1 $c 6 40 1                  # 40 of 8 bytes, rising
        one_sort 1 $c 2 $((0xC000 + 100)) 0   # 100 of 3 bytes, from the input
        bytes $c 300
        one_sort 1 $c 6 $((0xC000 + 1000)) 2  # 1,000 of 8 bytes, falling
        c=$((c + 1))
    done
}
chaos 0 3 >> "$file"

seed sort more-chaos
chaos 3 6 >> "$file"

# NOTHING's byte: modulo 3, count 0, count 1 or size 0; shifted right by
# 2, modulo 5, the size, 0 1 8 SIZE_MAX / 2 SIZE_MAX, or the count, 0 1 2
# 1000 SIZE_MAX; and 128 for a NULL base. Each of the 15, with an array.
seed sort nothing
for spec in 0 6 9 12 18 1 4 10 13 16 2 5 8 14 17; do b 2 $spec; done >> "$file"

seed sort nothing-null
for spec in 0 6 9 12 18 1 4 10 13 16 2 5 8 14 17; do
    b 2 $((128 + spec))
done >> "$file"
