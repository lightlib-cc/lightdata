#!/bin/sh
# lightdata — the check of <lightdata/version.h>, which ninja test runs
#
# tests/test_version.c checks that the header's macros agree with each
# other, as the compiler sees them. This checks the files, and the links:
#
#   1. The version, as configure reads it: LD_VERSION_MAJOR, _MINOR and
#      _PATCH, each defined once, as a number, with _MINOR and _PATCH
#      under 100.
#   2. Each LD_HAS_<NAME> is defined once, in version.h alone, as a
#      release's number, and names a header, include/lightdata/<name>.h,
#      that exists; and each header there but version.h has its
#      LD_HAS_<NAME>, and gives the version when it is included alone, as
#      it includes <lightdata/version.h>.
#   3. The ABI tag. A program that calls ld_sort is linked with the
#      build's compiler, flags, libraries and linker script, three ways:
#      with this tree's headers and liblightdata.a, which must link; with
#      a version.h of minor version 999, against this liblightdata.a,
#      which must fail, naming ld_abi_MAJOR_999; and with this tree's
#      headers, against a liblightdata.a whose objects, each source of
#      src/, were compiled with that version.h, which must fail, naming
#      this tree's tag. So a header and a library of two minor versions do
#      not link, with the --gc-sections that would drop the references if
#      the linker script did not keep them. And the program compiled with
#      -fPIC, as a shared object's code is, has no reference to the tag.
#
# The files go to a directory named as OUT with .d for .ok, and OUT is
# written once every check has passed.
#
# Usage, from the tree's root, as build.ninja runs it:
#   sh tests/version.sh OUT CC CFLAGS LDFLAGS LIBLIGHTDATA LIBLIGHTC AR

set -euf

if [ $# -ne 7 ]; then
    echo "Usage: sh tests/version.sh OUT CC CFLAGS LDFLAGS LIBLIGHTDATA LIBLIGHTC AR"
    exit 2
fi
out=$1 cc=$2 cflags=$3 ldflags=$4 liblightdata=$5 liblightc=$6 ar=$7

fail() {
    echo "FAIL: $*"
    exit 1
}

version_h=include/lightdata/version.h

case $out in
    *.ok) work=${out%.ok}.d ;;
    *)    fail "$out does not end in .ok" ;;
esac
rm -rf "$work"
mkdir -p "$work/include/lightdata"

# --- 1. The version ---

version_of() {
    awk '$1 == "#define" && $2 ~ /^LD_VERSION_(MAJOR|MINOR|PATCH)$/ { n[$2]++; v[$2] = $3 }
         END { for (k in n) if (n[k] > 1) exit
               if (v["LD_VERSION_MAJOR"] !~ /^(0|[1-9][0-9]*)$/) exit
               if (v["LD_VERSION_MINOR"] !~ /^(0|[1-9][0-9]?)$/) exit
               if (v["LD_VERSION_PATCH"] !~ /^(0|[1-9][0-9]?)$/) exit
               print v["LD_VERSION_MAJOR"] "." v["LD_VERSION_MINOR"] "." v["LD_VERSION_PATCH"] }' "$1"
}

[ -f "$version_h" ] || fail "there is no $version_h"
version=$(version_of "$version_h")
[ -n "$version" ] ||
    fail "$version_h does not define LD_VERSION_MAJOR, _MINOR and _PATCH once each, as numbers, with _MINOR and _PATCH under 100"
major=${version%%.*}
minor=${version#*.}
minor=${minor%%.*}
patch=${version##*.}
tag=ld_abi_${major}_${minor}
other=ld_abi_${major}_999

# --- 2. The feature macros and the headers ---

# Each LD_HAS_ macro of version.h, its name after LD_HAS_, and what is
# wrong with it, if anything.
features=$(awk '$1 == "#define" && $2 ~ /^LD_HAS_/ {
                    why = ""
                    if ($2 in seen) why = "defined twice"
                    else if ($3 !~ /^[1-9][0-9]*$/ || $3 % 100 == 0 || $3 < 100) why = "not a release number"
                    seen[$2] = 1
                    print substr($2, 8), why }' "$version_h")
[ -n "$features" ] || fail "$version_h defines no LD_HAS_ macro"
bad=$(printf '%s\n' "$features" | awk 'NF > 1 { print "LD_HAS_" $0 }')
[ -z "$bad" ] || fail "$version_h: $bad"
for name in $(printf '%s\n' "$features" | awk '{ print tolower($1) }'); do
    [ "$name" != version ] && [ -f "include/lightdata/$name.h" ] ||
        fail "$version_h defines LD_HAS_$(echo "$name" | tr a-z A-Z), and there is no include/lightdata/$name.h"
done

# Each header but version.h, included alone, as a program may: the
# macros the compiler then sees.
count=0
for header in $(find include/lightdata -name '*.h' | LC_ALL=C sort); do
    [ "$header" = "$version_h" ] && continue
    name=$(basename "$header" .h)
    macro=LD_HAS_$(echo "$name" | tr a-z A-Z)
    printf '%s\n' "$features" | awk -v n="${macro#LD_HAS_}" '$1 == n { f = 1 } END { exit !f }' ||
        fail "$header has no $macro in $version_h"
    if grep -Eq '^[[:space:]]*#[[:space:]]*define[[:space:]]+LD_(HAS|VERSION)_' "$header"; then
        fail "$header defines an LD_HAS_ or LD_VERSION_ macro, which only $version_h may"
    fi
    # $cc and $cflags are split into words, as build.ninja's rules split
    # them.
    printf '#include <%s>\n' "${header#include/}" > "$work/alone.c"
    $cc $cflags -dM -E "$work/alone.c" > "$work/alone.macros" ||
        fail "$header does not compile alone"
    grep -q "^#define $macro " "$work/alone.macros" ||
        fail "$header, included alone, does not define $macro: it must include <lightdata/version.h>"
    count=$((count + 1))
done
[ "$count" -gt 0 ] || fail "include/lightdata has no header but version.h"

# --- 3. The ABI tag ---

# The version.h of minor version 999. Its directory comes first in each
# compile that takes it, so that <lightdata/version.h>, which each header
# includes, is this one.
sed 's/^#define LD_VERSION_MINOR .*/#define LD_VERSION_MINOR 999/' \
    "$version_h" > "$work/include/lightdata/version.h"
# ld_version()'s minor is under 100, as 1. checks, but the tag's is not
# bounded: 999 gives another tag, which is what this needs.
grep -q '^#define LD_VERSION_MINOR 999$' "$work/include/lightdata/version.h" ||
    fail "could not write a version.h of minor version 999"

cat > "$work/program.c" << 'EOF'
/* A program on lightdata, linked and never run. */
#include <lightdata/sort.h>

static int32_t compare(const void *a, const void *b, void *context) {
    (void)a;
    (void)b;
    (void)context;
    return 0;
}

int main(int argc, char **argv, char **envp) {
    (void)argc;
    (void)argv;
    (void)envp;
    ld_sort(NULL, 0, 1, compare, NULL);   /* nothing to order */
    return 0;
}
EOF

# This tree's headers and library.
$cc $cflags -c "$work/program.c" -o "$work/program.o"
if ! $cc "$work/program.o" "$liblightdata" "$liblightc" $ldflags -o "$work/program" \
        > "$work/same.log" 2>&1; then
    cat "$work/same.log"
    fail "a program built with this tree's headers did not link with its liblightdata.a ($tag)"
fi

# A header of minor version 999, against this library.
$cc -I"$work/include" $cflags -c "$work/program.c" -o "$work/program-other.o"
if $cc "$work/program-other.o" "$liblightdata" "$liblightc" $ldflags -o "$work/program-other" \
        > "$work/other-header.log" 2>&1; then
    fail "a program built with a version.h of minor version 999 linked with liblightdata.a ($tag)"
fi
if ! grep -Eq "undefined (reference to .|symbol: )$other('|\$)" "$work/other-header.log"; then
    cat "$work/other-header.log"
    fail "the link of a program built with a version.h of minor version 999 failed without naming $other"
fi

# This tree's headers, against a library of minor version 999.
objects=""
for source in $(find src -maxdepth 1 -name '*.c' | LC_ALL=C sort); do
    object="$work/lib-$(basename "$source" .c).o"
    $cc -I"$work/include" $cflags -c "$source" -o "$object"
    objects="$objects $object"
done
# $objects is split into words: the paths have no space.
$ar rcs "$work/liblightdata.a" $objects
if $cc "$work/program.o" "$work/liblightdata.a" "$liblightc" $ldflags -o "$work/program-other-lib" \
        > "$work/other-lib.log" 2>&1; then
    fail "a program built with this tree's headers ($tag) linked with a liblightdata.a of minor version 999"
fi
if ! grep -Eq "undefined (reference to .|symbol: )$tag('|\$)" "$work/other-lib.log"; then
    cat "$work/other-lib.log"
    fail "the link of a program with a liblightdata.a of minor version 999 failed without naming $tag"
fi

# -fPIC, after the build's flags so that it is the one that counts: the
# assembly has no word that refers to a tag of lightdata's, where the
# build's own has one. (A build with -g3 also writes the macros' text in
# the assembly, the tag's among them, which is no reference.)
$cc $cflags -S "$work/program.c" -o "$work/program.s"
$cc $cflags -fPIC -S "$work/program.c" -o "$work/program-pic.s"
grep -Eq "^[[:space:]]*\\.quad[[:space:]]+$tag\$" "$work/program.s" ||
    fail "a program built with this tree's headers has no reference to $tag in its assembly"
if grep -Eq '^[[:space:]]*\.quad[[:space:]]+ld_abi_' "$work/program-pic.s"; then
    fail "a program built with -fPIC refers to an ABI tag of lightdata's"
fi

echo "ok: lightdata $version: $count headers, each with its LD_HAS_ and the version; $tag: the program links with this tree's headers and library, not with a header or a library of minor version 999, and has no reference under -fPIC"
touch "$out"
