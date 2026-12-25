# Changelog

## 0.1.0

lightdata's first release: the growable array, the hash map, the intrusive list, the ring buffer and the sort that lightc 0.2.x carries as `lc_` copies, under the prefix `ld_` in a library of their own, with the defects found in them closed, each hash map keyed with SipHash-1-3, each container able to allocate through an allocator the program chooses, and each structure checked by a checker of its own and fuzzed against a model. Its version is 0.1.0, and its ABI tag `ld_abi_0_1`. It builds on lightc 0.2.3 or newer, the first with `<lightc/allocator.h>`, and its submodule pins lightc v0.2.3. lightc 0.3.0 removes lightc's copies, so a program moves here before it moves to that release. While lightdata is 0.x, a minor release may change the API and the ABI: README.md's "Versions" says what a release may change, and this section's Upgrading part says what changed since lightc's copies. The trees before this release said 0.0.1, a version that was never released.

### Upgrading from lightc's copies, or from a tree before 0.1.0: rename to ld_, rebuild every object, make rings with init, read maps with find, check what remove returns, set up list nodes, and allow getrandom

- Rename: lightc 0.2.x's `lc_array_*`, `lc_hashmap_*`, `lc_list_*` and `lc_ringbuf_*`, which its `include/lightdata/` declares, and `lc_sort`, of `<lightc/sort.h>`, are `ld_array_*`, `ld_hashmap_*`, `ld_list_*`, `ld_ringbuf_*` and `ld_sort` here, of `<lightdata/sort.h>`, with their types and macros likewise. Link `liblightdata.a` before `liblightc.a`, and put lightdata's `include/` before lightc's, as lightc 0.2.x has headers of the same names, with the old names in them.

- Rebuild every object that includes a header of lightdata's. `ld_array` is 48 bytes, `ld_hashmap` 96, `ld_hashmap_entry` 32 and `ld_ringbuf` 64, on x86_64 and aarch64, where they were 32, 24, 24 and 48. An object compiled with the headers of a tree that has `<lightdata/version.h>` fails to link with this library, with an undefined reference to `ld_abi_0_0`. One compiled with an older tree's headers has no reference to a tag, and links with the wrong layouts: rebuild it too.

- `ld_ringbuf_create` is removed. `ld_ringbuf r = ld_ringbuf_create(size, n);` becomes `ld_ringbuf r;` and a check of `ld_ringbuf_init(&r, size, n)`, which is `[[nodiscard]]` and says `LC_ERR_NOMEM` when the buffer cannot be had or sized, and `LC_ERR_INVAL` for an element size of 0.

- `ld_hashmap_get` is removed. `void *v = ld_hashmap_get(&map, key);` becomes `void *v; if (ld_hashmap_find(&map, key, &v)) ...`: `ld_hashmap_find` says whether the map holds the key, and gives its value, NULL or not, apart from that. `ld_hashmap_contains` asks only whether it holds the key.

- `ld_hashmap_remove(map, key, &value)` returns a `bool`, whether the map held the key, and gives the value it held through `value`, which may be NULL. It returned the value, and NULL for a key the map did not hold too.

- `ld_hashmap_iterate` takes `ld_hashmap *`, not `const ld_hashmap *`; its function's type is unchanged. The function may remove the key it was given and give a key the map holds a new value; any other change to the map inside a pass stops the program.

- `ld_array_remove` returns an `lc_result`, `[[nodiscard]]`, which says `LC_ERR_INVAL` for an index at or past the count. It returned nothing, and did nothing out of range.

- Set up each list node before its first push, with `ld_list_node_init` or by zeroing it: a push now stops the program on a node whose links are not both NULL. Do not copy or move an `ld_list` once `ld_list_init` has made it.

- A container that should take its memory from pages, an arena or a buffer of the program's is made with `ld_array_create_with`, `ld_hashmap_create_with`, `ld_hashmap_create_keyed_with` or `ld_ringbuf_init_with`, and an `lc_allocator` of `<lightc/allocator.h>`. The plain constructors take lightc's heap, as before.

- A program that installs a seccomp filter after it makes maps of `ld_hashmap_create` lets them call `getrandom`: a map takes its key at its first set that allocates a table, and may take a new one at a later set of a new key or at a shrink. A program that cannot allow it makes its maps with `ld_hashmap_create_keyed`, and a key of each map's own.

- Do not rely on the order of a pass over a hash map: it depends on the map's key, so for maps of `ld_hashmap_create` it differs from run to run.

- Allow for the misuse that now stops the program, under Behaviour changes, where a call went on or did nothing.

- Build with GCC 12 or clang 16, or newer.

### Added

- `<lightdata/version.h>`, which every header includes: the version, `LD_VERSION_MAJOR`, `LD_VERSION_MINOR`, `LD_VERSION_PATCH`, `LD_VERSION_STRING` and `ld_version()`; a feature macro for each header, `LD_HAS_ARRAY`, `LD_HAS_HASHMAP`, `LD_HAS_LIST`, `LD_HAS_RINGBUF` and `LD_HAS_SORT`, each 10099, the number of this release, for `#ifdef` or `#if`; and the ABI tag `ld_abi_MAJOR_MINOR`, which `liblightdata.a` defines and each object compiled with the headers refers to, so that headers and a library of two minor versions fail to link, naming the tag.

- Allocators: `ld_array_create_with`, `ld_hashmap_create_with`, `ld_hashmap_create_keyed_with` and `ld_ringbuf_init_with` take an `lc_allocator` of lightc's, the heap, an arena, pages or a buffer, which the container keeps until it is made again. Every reallocate and free passes the block's size. A program that makes every container over pages, an arena or a buffer links no `heap.o`. Each header's "Memory" paragraph says what each allocator makes of its container.

- The hash map: `ld_hashmap_create_keyed(key)`, a map that hashes with the caller's 16-byte key and never calls getrandom, for tests that must place keys alike on every run and for programs that cannot make that call; `ld_hashmap_find`; `ld_hashmap_remove_if(map, predicate, context)`, which removes in one pass each entry its predicate chooses and returns how many; `ld_hashmap_clear(map, value_free)`, which gives each value, NULL ones too, to `value_free` when one is given, and then removes every entry, keeping the table and the key; a cursor, `ld_hashmap_cursor` with `ld_hashmap_next` and `ld_hashmap_stop`, for a loop over a map with no callback, under the rules of a pass; and `ld_hashmap_shrink`, which gives the table back down to the smallest that holds the entries.

- The array: `ld_array_append`, `ld_array_insert_range` and `ld_array_remove_range`, of n elements at once, `ld_array_swap_remove`, which moves the last element into the gap, and `ld_array_shrink`, which gives the spare capacity back. A range of the array's own elements may be appended or inserted, as one of its elements may be pushed.

- The list: `ld_list_node_init`, `ld_list_insert_before`, `ld_list_insert_after` and `ld_list_splice`, which moves every node of one list into another in O(1).

- The ring buffer: `ld_ringbuf_init` and `ld_ringbuf_init_with`; `ld_ringbuf_push_n` and `ld_ringbuf_pop_n`, which move as many of n elements as fit or as there are, and say how many; `ld_ringbuf_reserve` and `ld_ringbuf_commit`, for the producer to write elements in place, as a read from a socket does, and `ld_ringbuf_peek_span` and `ld_ringbuf_release`, for the consumer to read them in place, each on one run of the buffer.

- Checkers: `ld_array_check`, `ld_hashmap_check`, `ld_list_check` and `ld_ringbuf_check` walk a structure, allocate nothing, change nothing, and stop the program, naming the invariant, when one does not hold. A build with `LD_PARANOID` defined, as `CFLAGS=-DLD_PARANOID ./configure MODE` makes in any mode, checks each structure as each call that may change it returns; without it the library's code is what it is without the checkers.

- Each header's top comment says what each function does with each kind of misuse ("Misuse"), what hostile input can cost it, what is keyed and what is not constant-time ("Hostile input"), what memory it takes ("Memory"), which threads may call it ("Threads"), and, in a table ("Promises"), whether it calls its allocator, which system calls it may make, and whether a signal handler and the child of a raw clone may call it. README.md has a section on each of misuse and hostile input. Every public pointer parameter that must not be NULL is declared `[[gnu::nonnull]]`.

- `SECURITY.md`: how to report a defect privately, what is in scope, and which releases get fixes. And this file.

### Removed

- `ld_ringbuf_create`, for `ld_ringbuf_init`, which says when its ring could not be made.
- `ld_hashmap_get`, for `ld_hashmap_find` and `ld_hashmap_contains`, as its NULL answered both a key the map does not hold and one it holds with a NULL value.

### Behaviour changes

- **Each hash map is keyed.** A map hashes its keys with SipHash-1-3 under a 16-byte key of its own, from the kernel's random pool, which a map of `ld_hashmap_create` takes, with `lc_random_bytes`, at its first set that allocates a table, or the caller's, through `ld_hashmap_create_keyed`. That set can fail with getrandom's error, such as `LC_ERR_PERM` or `LC_ERR_NOSYS` under a seccomp filter, and the map is then unchanged. The hash is 64 bits, and the order of a pass depends on the key.

- **A map takes a new key when its keys pile up.** A map of `ld_hashmap_create` whose set of a new key, or shrink, leaves an entry further past its home slot than 2 log2(capacity) + 64 slots, or a run of more than 1,152 entries each past its home slot, takes a new key from the kernel's random pool and places every key again in a new table, at most once a table, from one growth to the next. Keys placed at random reach either bound with odds below 2^-50 a set; it is there in case the key leaks. Such a set may call getrandom at any time and take time in proportion to the table. A rekey that cannot have its table or its key is skipped, and the set succeeds. A map of `ld_hashmap_create_keyed` never replaces the caller's key.

- `ld_hashmap_destroy` wipes the map's key, with stores the compiler keeps, and leaves the map as `ld_hashmap_create_with` makes it, with the same allocator: its next set takes a new key from the kernel, even when `ld_hashmap_create_keyed` made it.

- A set of a key the map holds replaces its value in place: it copies, allocates and grows nothing, cannot fail, and does not move the map's generation. A set of a new key that fails leaves the map as it was, with no copy of the key kept. An entry keeps its key's length, so a probe compares the hash, then the length, then the bytes.

- A pass of `ld_hashmap_iterate` gives each entry the map holds when it begins exactly once, also when its function removes the key it was given, and goes in slot order from after the table's first empty slot. Inside a pass of `ld_hashmap_iterate`, of `ld_hashmap_remove_if` or of a cursor, a new value for a key the map holds is allowed; any other change to the map, a shrink and a destroy among them, stops the program with `lc_panic`, naming the call, before it changes anything. The pass of `ld_hashmap_clear` allows no change at all.

- **Misuse that stops the program.** These were undefined, or went on with a broken structure, and now stop it, in every build:
  - in the list, with `lc_panic` before anything is written: a link that does not point back to its node, in a remove, a pop, a push's neighbour, an insert or a splice; a push or an insert of a node that is still linked or was never set up; a push on a list that was copied or moved; a remove from a list the node is not in, and an insert beside such a node, where the list can tell in O(1); a remove of the list's own head; a splice of a list into itself;
  - in the hash map, with `lc_panic`: a change during a pass that forbids it, as above; a cursor given to another map, never zeroed, or left going on when the function of a pass that began it returns;
  - in the ring buffer, with `__builtin_trap()`, as these calls make no system call: a push, `push_n`, `reserve` or `commit` on a ring with no buffer, where `ld_ringbuf_push` said `LC_ERR_FULL`; a `commit` or a `release` of more than its span;
  - in `ld_sort`, with `__builtin_trap()`: a count and size whose product does not fit in a `size_t`, where it returned without sorting, and a NULL base with elements to order.

  `lc_panic` prints the call's name and ends the process by SIGABRT; `__builtin_trap()` prints nothing and ends it by SIGILL on x86_64 and SIGTRAP on aarch64. A remove of a list node whose links are both NULL still does nothing.

- The array: push, insert and reserve refuse an array of element size 0 with `LC_ERR_INVAL`, where its second growth lost its buffer; `ld_array_create` still cannot fail, and such an array stays empty. `ld_array_pop`'s `out` is declared nonnull, so a NULL there is undefined, also on an empty array.

- The ring buffer: `ld_ringbuf_destroy` sets every field to 0, and a ring that is all zero, as in static storage, is one with no buffer: on it pop says false, peek NULL, count 0, `is_empty` and `is_full` true, and clear and destroy do nothing. `ld_ringbuf_is_empty` reads head before tail, as `ld_ringbuf_count` does. `ringbuf.h` says what count, `is_empty` and `is_full` mean to the producer, the consumer and a third thread, and that `ld_ringbuf_clear` needs both sides quiet.

- A buffer or a table whose size in bytes does not fit in a `size_t` is `LC_ERR_NOMEM` in every container, as no memory holds it; `LC_ERR_INVAL` is for an element size of 0, an index or a range out of range, and n elements whose size wraps.

- Each free and reallocate through the heap passes the block's size, which lightc's heap checks against its header, and on a difference stops the program, in every build.

- A NULL passed to a parameter declared nonnull is undefined in every case, the few calls that happened to do nothing with one among them.

- Measured in release on x86_64 as each change landed: SipHash-1-3 made a find and a set of a short key about 11 ns slower than the unkeyed hash; a set of a key the map holds then became about twice as fast, 72 to 39 ns, once it stopped copying the key and growing first; and a set and a remove together cost about 8 ns more, 60 to 68 ns, for the frees that pass and check their size. The rest of `ninja bench` moved within noise.

### Fixed

| Id | Severity | What was wrong |
| --- | --- | --- |
| DS-hashmap-unkeyed | denial of service | The hash map hashed every key with FNV-1a and no key, so whoever chose the keys could make them collide, and each insert then cost in proportion to the map. Each map now hashes with SipHash-1-3 under a key of its own, and inserts cost near their expected value whatever the keys, while the key is secret. |
| DS-hashmap-copy-quadratic | denial of service | Every map hashed alike, so copying one map into another by iterating it filled the second's table from one end: near a load of 0.6, hundreds of probes an insert, against about three in random order, with no attacker. With a key per map, a copy costs what random order does. |
| DS-hashmap-shift-unbounded | hardening | A set of a new key or a removal could move up to every entry of the table, again and again, while no entry lay past the probe bound, so the map took no new key. A map now bounds the runs of entries past their home slots too, and a set that leaves a longer one calls for the table's new key. |
| DS-hashmap-iter-remove | low | Removing the current key inside `ld_hashmap_iterate` skipped the entry the removal moved into the current slot, and could give twice one it moved back across the end of the table. |
| DS-hashmap-iter-mutate | low | Any other change to a map inside a pass over it, an insert that grew the table or the removal of another key among them, went undetected, and the pass went on over a table that had changed under it. |
| DS-hashmap-grow-on-overwrite | low | A set of a key the map held grew the table first when it was at its threshold, and copied the key, so an overwrite could rehash the map or fail for lack of memory. |
| DS-hashmap-null-ambiguous | API | `ld_hashmap_get` and `ld_hashmap_remove` gave NULL both for a missing key and for a stored NULL value. |
| DS-hashmap-index-32 | hardening | The map's slot indexes and cached hash were 32 bits, and its growth's size products were unchecked. Indexes are now `size_t`, the hash 64 bits, and a growth whose size does not fit fails with `LC_ERR_NOMEM`. |
| DS-hashmap-no-shrink | hardening | A map's table never got smaller, so one burst of keys cost its memory, and the length of every later pass, until the map was destroyed. `ld_hashmap_shrink` gives it back. |
| DS-ringbuf-observer | low | `ld_ringbuf_is_empty`, called from a thread other than the producer and the consumer, could say that a ring was empty when it never was: its two loads were in no order, and GCC read tail before head. |
| DS-ringbuf-create-silent | API | `ld_ringbuf_create` could fail without saying so: a ring whose buffer could not be had or sized came back with no buffer and no error, and its pushes said `LC_ERR_FULL`. |
| DS-list-unsafe-unlink | hardening | A remove, a pop and a push wrote through the links of a node or its neighbour without checking that they pointed back, so a list whose links had been overwritten went on broken; a remove of a node of another list took it out of that list and lowered the count of the one given, which wrapped when it was empty. |
| DS-list-node-uninit | API | There was no way to set up a node, and a push took any node: one pushed twice, or into a second list while still in a first, was linked again, and its first list kept links to it that no longer pointed back. |
| DS-list-copy | docs | Nothing said that a list must not be copied or moved once made: its head links to itself, so a push on a copy linked its node between the copy's head and the original's, and a pass over the copy took the original's head for a node. `list.h` now says so, and such a push traps. |
| DS-array-remove-silent | hardening | `ld_array_remove` out of range did nothing, and said nothing. |
| DS-array-zero-size | low | An array of element size 0 lost its buffer at its second growth, and its push then said it succeeded, with a NULL pointer for its element. |
| DS-array-alias-spare | low | `ld_array_insert` of an element in the array's buffer past its count, such as one just popped, inserted a copy of another element, as the shift of the tail overwrote it first. Push, insert and pop now copy the right bytes from or to anywhere in the array's buffer. |
| DS-array-get-doc | docs | `array.h` said that `ld_array_get` has no bounds check; it returns NULL for an index out of range, and now says so. |

### Security

- The hash map's cost no longer depends on the keys chosen, while its key is secret (DS-hashmap-unkeyed), and its probe and shift bounds, with a new key past them, bound what one who learns the key can do to a map of `ld_hashmap_create`. Its comparisons of keys are not constant-time, so a map should not be keyed by secrets an attacker can time, as `hashmap.h` says.
- The list checks every link it writes through, so a corrupted node stops the program rather than giving a write to any address it holds (DS-list-unsafe-unlink).
- Each kind of misuse has one answer, the same in every build: an error for what input can bring about, and a stop of the program for what only a bug or a corruption can, so a container does not go on with a broken structure.
- Every object of lightdata's own is compiled with `-fstack-protector-strong`, `-fstack-clash-protection` and `-ftrivial-auto-var-init=zero`, and with GCC on aarch64 with `--param=stack-clash-protection-guard-size=12`; `configure` stops on a compiler that lacks one of them.
- `SECURITY.md` says how to report a defect privately. A defect stays out of the repository's committed files until it is fixed, and the nightly fuzzing keeps a failure's details encrypted to the maintainer's key until its fix is released.

### Build and CI

- lightdata builds against the submodule `lightc/` at lightc v0.2.3, or a lightc tree named by `LIGHTC=` or found at `../lightc/`, in lightc's modes: debug, release (the default), tiny and ubsan. `configure` stops on a lightc older than 0.2.3, or one without `LC_HAS_ALLOCATOR`, and configures the submodule in lightdata's mode.
- The suites, the regress programs, the example and the benchmark are static PIEs, as lightc 0.2.2's programs are, but in tiny, which links static executables; `--pie` and `--no-pie` choose one kind in any mode. Every object of lightdata's is compiled with `-fPIE`, so `liblightdata.a` links into either kind.
- The hardening flags above, which lightc's objects do not take; the hosted lane takes `-ftrivial-auto-var-init=pattern` in place of `=zero`, so that the fuzzing sees a read of a local never written.
- `ninja test` runs 29 programs, 459 tests in all: 10 suites, the 18 regress programs and the example. It also runs `tests/version.sh`, which checks the version, the feature macros and that a header and a library of two minor versions do not link, and `tests/heap_free.sh`, which checks that a program over pages alone links no `heap.o`. `tests/test_allocator.c` runs each container over a test allocator that refuses its nth allocation, for every n: each says `LC_ERR_NOMEM`, keeps what it held and leaks nothing. The suites run again over pages.
- 18 regress programs, gating: DS-array-self-alias and DS-ringbuf-overflow, which came from lightc, and one for each defect under Fixed but DS-hashmap-index-32, which a suite test covers, as only a forged capacity reaches its size, and DS-array-get-doc, a comment; with `tests/regress/misuse.h`, a helper for death tests.
- The hosted lane, `./configure hosted`, builds with clang against glibc, under ASan, UBSan and libFuzzer, and with `LD_PARANOID`: `diff_siphash`, which checks SipHash-1-3 against an oracle written from the paper; `model_array`, `model_hashmap`, `model_list`, `model_ringbuf` and `model_sort`, which drive each structure against a model of their own, with its checker after every operation and its heap calls counted against its Promises; and `weak_hashmap`, the hash map under a hash that piles keys up, so that its bounds and new keys are reached. `ninja hosted-fuzz` runs each over its corpus, `ninja hosted-tsan` runs the ring buffer's threads under ThreadSanitizer, after a canary race it must report, and `ninja hosted-test` runs both.
- CI, on x86_64 and aarch64: `ninja test` in the four modes with gcc-14 and `-Werror`, a fifth job in ubsan with `LD_PARANOID` that also runs `ninja regress`, the hosted lane, and `ci/headers.sh`, which compiles each public header alone as C23 and C17 with each compiler.
- `.github/workflows/fuzz.yml` fuzzes each target of the hosted lane for an hour each night on x86_64, on the newest pre-release branch, and ten minutes a target on a push that changes them. A failing job says only that its target failed, and puts the details in an artifact encrypted to the public key in the repository variable `FUZZ_KEY`. `ci/fuzz.sh merge` folds a night's corpus into the committed one through every target that shares it.
- `CONTRIBUTING.md` says how to work on lightdata: what freestanding means here, the names, errors, comments, checkers and misuse answers each function keeps, how a fixed defect gets its regress program, how to add a fuzz target, a model case or a threaded test, the version, and the nightly fuzzing.
