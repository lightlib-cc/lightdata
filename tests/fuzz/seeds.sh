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
# for none). A key is a byte, odd for "k" and a byte's
# number, even for (byte >> 1) % 17 bytes of the input. The first map is
# of the caller's key 00 01 .. 0f.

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
