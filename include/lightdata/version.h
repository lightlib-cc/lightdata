#ifndef LIGHTDATA_VERSION_H
#define LIGHTDATA_VERSION_H

#include <stdint.h>

/*
 * The version of lightdata, and the one place it is written: configure
 * reads it from here, and the rest of this header is made from it. Every
 * other header of lightdata's includes this one, so each gives the
 * version, the ABI tag and the feature macros.
 *
 * As lightc's, a tree between two releases says the last one, until the
 * next one's release commit. 0.1.0 is the first release; the trees before
 * it said 0.0.1, a version that was never released.
 */
#define LD_VERSION_MAJOR 0
#define LD_VERSION_MINOR 1
#define LD_VERSION_PATCH 0

/* Give the text of what x expands to, as a string literal:
 * ld_version_text(LD_VERSION_MINOR) is "1". */
#define ld_version_text_(x) #x
#define ld_version_text(x)  ld_version_text_(x)

/* The version as a string literal, "MAJOR.MINOR.PATCH", such as "0.1.0",
 * made of the three macros above. */
#define LD_VERSION_STRING                                                   \
    ld_version_text(LD_VERSION_MAJOR) "." ld_version_text(LD_VERSION_MINOR) \
    "." ld_version_text(LD_VERSION_PATCH)

/* Return the version as one integer: major * 10000 + minor * 100 + patch,
 * so 100 for 0.1.0. It allocates nothing and makes no system call, and any
 * thread, a signal handler and the child of a raw clone may call it. */
[[gnu::const]]
static inline int32_t ld_version(void) {
    return LD_VERSION_MAJOR * 10000 + LD_VERSION_MINOR * 100 + LD_VERSION_PATCH;
}

/*
 * The ABI tag, ld_abi_MAJOR_MINOR, such as ld_abi_0_1: liblightdata.a
 * defines it, in src/version.c, and each object compiled with these
 * headers refers to it. A program built with the headers of one minor
 * version and linked with the library of another then fails to link, with
 * "undefined reference to `ld_abi_...'", instead of running with structs
 * laid out two ways: a program sees the layout of every struct here, and
 * a minor version may change it. Patch versions share a tag: they keep the
 * ABI, so a release that changes a layout is a minor one.
 *
 * The tag tells two minor versions apart, and nothing finer: two trees of
 * one minor version have one tag, whatever changed between them, so a
 * program and the library it links are built from one tree.
 *
 * The reference is a word in .lightc_abi, the section of lightc's own tag,
 * so that lightc's linker scripts, which KEEP that section through
 * --gc-sections, keep this one too; a section of lightdata's own, which
 * nothing refers to, would be dropped, and its reference never checked.
 * The section is not loaded, so it costs the program no memory, and the
 * library defines the tag as an absolute symbol, which takes no space. A
 * shared object compiled with -fPIC has no reference, as it has none to
 * lightc's tag. A PIE program has one.
 */

/* Give the name of the ABI tag of a major and a minor version:
 * ld_abi_name(0, 1) is ld_abi_0_1. */
#define ld_abi_name_(major, minor) ld_abi_##major##_##minor
#define ld_abi_name(major, minor)  ld_abi_name_(major, minor)

/* The tag of these headers, ld_abi_0_1 for 0.1.0. */
#define LD_ABI_TAG ld_abi_name(LD_VERSION_MAJOR, LD_VERSION_MINOR)

/* The reference, in each object but one compiled with -fPIC and no
 * -fPIE. */
#if !defined(__PIC__) || defined(__PIE__)
__asm__(".pushsection .lightc_abi,\"\",%progbits\n\t"
        ".quad " ld_version_text(LD_ABI_TAG) "\n\t"
        ".popsection");
#endif

/*
 * Feature macros. LD_HAS_<NAME> is defined when these headers have
 * <lightdata/<name>.h>, and the structure or the function it gives:
 * LD_HAS_RINGBUF when they have <lightdata/ringbuf.h> and its ld_ringbuf.
 * So a program tests for what it uses rather than for a version:
 *
 *     #include <lightdata/version.h>
 *     #ifdef LD_HAS_RINGBUF
 *     #include <lightdata/ringbuf.h>
 *     #else
 *     ... a ring of its own ...
 *     #endif
 *
 * A macro says that the header and what it gives are there, not the form
 * of each of its functions: while lightdata is 0.x, a minor version may
 * change that. Every header but this one has its macro, named as the
 * header is.
 *
 * The value of each is the number of the release that brought it: its
 * version as ld_version() gives it, times 100, plus its release candidate,
 * or 99 for the release itself: 0.1.0 is 10099, and 0.2.0 would be 20099.
 * A tree between two releases has the macros of the next, with its number.
 * The five below came before any release, so 0.1.0, the first, is the one
 * that brought them. Once its release is out, a macro keeps its value and
 * what it covers. A later minor version that removes what it covers
 * removes the macro too, so #ifdef LD_HAS_RINGBUF always means that
 * lightdata has all the macro covers. #if LD_HAS_RINGBUF works too, but
 * -Wundef warns of it where the macro is not defined, as in a lightdata
 * older than its release.
 */

/* 0.1.0 */
/* <lightdata/array.h>: ld_array */
#define LD_HAS_ARRAY    10099
/* <lightdata/hashmap.h>: ld_hashmap */
#define LD_HAS_HASHMAP  10099
/* <lightdata/list.h>: ld_list and ld_list_node */
#define LD_HAS_LIST     10099
/* <lightdata/ringbuf.h>: ld_ringbuf */
#define LD_HAS_RINGBUF  10099
/* <lightdata/sort.h>: ld_sort */
#define LD_HAS_SORT     10099

/* 0.2.0 */
/* <lightdata/limits.h>: ld_limits, and the limits the array, the hash map
 * and the ring buffer take */
#define LD_HAS_LIMITS   20099
/* <lightdata/bytes.h>: ld_bytes */
#define LD_HAS_BYTES    20099
/* <lightdata/bytemap.h>: ld_bytemap, the map ld_hashmap is */
#define LD_HAS_BYTEMAP  20099

#endif /* LIGHTDATA_VERSION_H */
