#!/bin/sh
# heap_free.sh OUT PAGES_ONLY WITH_HEAP — check with nm that the program
# PAGES_ONLY, which makes every container over lightc's pages alone
# (tests/test_pages_only.c), links no heap.o: it defines none of the
# functions of lightc's heap.o below. And that WITH_HEAP, a program that
# makes containers with the heap, defines each, so that the check can see
# heap.o when it is there. On success it writes OUT, for ninja.
#
# NM is the nm to run, nm by default; GNU nm reads the ELF of either arch.
set -e
out=$1
pages_only=$2
with_heap=$3
NM=${NM:-nm}

# Functions that only lightc's heap.o defines: lc_allocator_heap, which
# links it, the four of <lightc/heap.h> that lightc's allocator reaches
# by weak references, and lc_heap_check_block, which it calls before each
# free and reallocate of the heap.
functions="lc_allocator_heap lc_heap_allocate lc_heap_allocate_zeroed lc_heap_reallocate lc_heap_free lc_heap_check_block"

# The functions of the list that $1 defines, one a line.
defined() {
    "$NM" "$1" | awk -v list="$functions" '
        BEGIN { n = split(list, f, " "); for (i = 1; i <= n; i++) want[f[i]] = 1 }
        NF == 3 && $2 ~ /^[TtWw]$/ && ($3 in want) { print $3 }'
}

found=$(defined "$pages_only")
if [ -n "$found" ]; then
    echo "FAIL: $pages_only links lightc's heap.o: it defines" $found
    exit 1
fi
missing=""
present=$(defined "$with_heap")
for f in $functions; do
    case " $(echo $present) " in
        *" $f "*) ;;
        *) missing="$missing $f" ;;
    esac
done
if [ -n "$missing" ]; then
    echo "FAIL: $with_heap, which makes containers with the heap, does not define$missing: the check cannot see heap.o"
    exit 1
fi
echo "PASS: $pages_only links no heap.o; $with_heap does"
: > "$out"
