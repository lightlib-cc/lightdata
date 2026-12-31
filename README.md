# lightdata

Containers for programs built on lightc: a growable array, a hash map, a doubly linked list, a ring buffer, a byte buffer and an in-place sort, under the prefix `ld_`.

0.1.0 is the first release, and each of the five is ready for use. Each header says what its functions do with each kind of misuse, what hostile input can cost them and what they promise, and the suites, a regress program for each defect fixed, a checker for each structure, a model of each that the fuzzing drives every night, and CI on x86_64 and aarch64 hold them to it. While lightdata is 0.x, a minor release may still change the API and the ABI, as "Versions" below says. `CHANGELOG.md` says what each release changed, and `SECURITY.md` how to report a defect privately.

| Header                  | What it gives                                                                                                                                                                             |
| ----------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `<lightdata/array.h>`   | `ld_array`: elements of one size in one growable buffer, which doubles as it grows: push, pop, insert, remove, reserve, n at once, and shrink                                            |
| `<lightdata/bytes.h>`   | `ld_bytes`: a growable run of bytes for input, output and text: append, or reserve room for a read and commit what it filled; consume from the front in O(1); a NUL kept after the bytes |
| `<lightdata/hashmap.h>` | `ld_hashmap`: a hash map with string keys and `void *` values, open addressing with Robin Hood hashing in one flat array, each map keyed with SipHash-1-3; a cursor, and shrink         |
| `<lightdata/list.h>`    | `ld_list`: an intrusive doubly linked list, whose node is in the caller's struct, so no operation allocates; insert beside a node, and splice                                            |
| `<lightdata/ringbuf.h>` | `ld_ringbuf`: a ring buffer of a fixed capacity, a power of 2, lock-free for one producer and one consumer, n at once or in place, on a span of the buffer                               |
| `<lightdata/sort.h>`    | `ld_sort`: a heapsort in place, in the order of a comparison of the caller's, with at most 2 n log2 n + 2 n comparisons; it allocates nothing, uses no recursion and makes no system call |

A function that can fail returns lightc's `lc_result` or `lc_result_ptr`, whose `.error` is 0 on success, and each result that must be checked is `[[nodiscard]]`.

`<lightdata/limits.h>` gives `ld_limits`, the limits on the count and on the bytes that the array, the hash map, the ring buffer and the byte buffer take (see "Hostile input" below).

`<lightdata/version.h>`, which every header includes, gives the version, `LD_VERSION_MAJOR`, `_MINOR`, `_PATCH`, `LD_VERSION_STRING` and `ld_version()`, and a feature macro for each header, such as `LD_HAS_SORT`, which a program may test with `#ifdef` or `#if`. Each object compiled with it refers to the ABI tag `ld_abi_MAJOR_MINOR`, which `liblightdata.a` defines, so a program built with the headers of one minor version does not link with the library of another.

## Versions

The version is MAJOR.MINOR.PATCH. While lightdata is 0.x:

- A minor release, such as 0.2.0, may change the API and the ABI: it may rename or remove a function, change the form of one, or change the layout of a struct, as each struct's fields are visible, though private. Its ABI tag changes with it, so a program built with the headers of an earlier minor version does not link with its library, and is built again. Its section of `CHANGELOG.md` says, under "Upgrading", each change a program must act on, and what to write in its place.
- A patch release, such as 0.1.1, fixes defects and may add a function or a macro. It changes no layout and the form of no function, and removes nothing, so it keeps the ABI tag, and a program built with the headers of an earlier patch release of the same minor version links with its library and works.
- A feature macro, once its release is out, keeps its value and what it covers. It goes only with what it covers, in a minor release.

lightdata has no snapshot of its API yet, as lightc has in its `api/`. Until it does, the "Upgrading" part of each release's section of `CHANGELOG.md` is where a change of the API is written: for 0.1.0, every change since lightc's copies of these containers.

## Misuse

Each kind of misuse has one answer, the same in every build, but for what `LD_PARANOID` adds (see "The paranoid build" below). What input can bring about is an error. What only a bug or a corruption can bring about, where a container finds it, stops the program, so that it does not go on with a broken structure. Each header's top comment lists the answer of each of its functions.

| Misuse | Answer |
| --- | --- |
| No memory, no key from the kernel's random pool, a full ring, a call past a container's limits, an index or a range out of range, a count of elements whose size wraps, a size that does not fit in a `size_t`, an element size of 0 for an array or a ring buffer, a limit of 0 | An error: `.error` of an `lc_result`. `LC_ERR_NOMEM` for no memory, and for a buffer or a table whose size in bytes does not fit in a `size_t`, in every container alike, as no memory holds it either, past a limit or not; `LC_ERR_FULL` for a full ring; `LC_ERR_NOSPC` for a push, an insert, a set, an append or a reserve past `max_count` or `max_bytes`, refused before anything is allocated, with the container as it was; `LC_ERR_INVAL` for an index or a range out of range, for n elements whose size in bytes wraps, or that lie partly in an array's buffer and partly out, or in a byte buffer's block but not all in its readable bytes, for a consume of more bytes than a byte buffer holds, for an element size of 0, and for a limit of 0, which is never "no limit"; `lc_random_bytes`'s error for no key. A lookup or a pop says NULL or false. A hash map's rekey, when its probes or its shifts pass a bound (`<lightdata/hashmap.h>`, "The probe bound, and the shift bound"), is no error when it cannot have its table or its key: it is skipped, and the set or the shrink succeeds |
| A change to a hash map during a pass over it that forbids it, a shrink among them, or a generation that moved during one; a cursor of `ld_hashmap_next` given to another map or never zeroed, or left going on when the function of a pass that began it returns | A trap: `lc_panic`, which prints the call's name and ends the process by SIGABRT. A new value for a key the map holds is no misuse in a pass of `ld_hashmap_iterate`, `ld_hashmap_remove_if` or a cursor: it moves no entry, allocates nothing and cannot fail. The pass of `ld_hashmap_clear` allows no change at all, a new value among them, as `value_free` would miss a value |
| A key a hash map does not hold | No error: `ld_hashmap_find` and `ld_hashmap_remove` say false, with NULL for the value, where a key the map holds with a NULL value gives true; `ld_hashmap_contains` says false |
| In the list, whose links are in the caller's memory: a link that does not point back, a node pushed or inserted while it is linked, a push on a list copied or moved, a remove from a list the node is not in, an insert or a splice beside a node not in the list, where the list can tell, and a splice of a list into itself | A trap: `lc_panic`, before the call writes anything |
| In `ld_sort`, which makes no system call: a count and size that describe no array, or a NULL base with elements to order | A trap: `__builtin_trap()`, which ends the process by SIGILL on x86_64 and SIGTRAP on aarch64, and prints nothing |
| In the byte buffer: a commit of more than the room the last reserve gave, or of more than 0 when no reserve goes on, as after a call that ended it; `ld_bytes_text` while a reserve goes on | A trap: `lc_panic`, before the buffer changes, as a commit past the room would make bytes readable that nothing wrote |
| In the ring buffer, whose push makes no system call: a push, `push_n`, `reserve` or `commit` on a ring with no buffer, as destroy and an `ld_ringbuf_init` that failed leave one; a `commit` or a `release` of more than its span | A trap: `__builtin_trap()`, as in `ld_sort` |
| A structure that breaks one of its invariants, as a stray write into it or into the memory it points to can make: a count that is not the number of its elements, a link that does not point back, an entry out of its place | Its checker, `ld_array_check`, `ld_hashmap_check`, `ld_list_check`, `ld_ringbuf_check` or `ld_bytes_check`, traps: `lc_panic`, naming the checker and the invariant. The other calls do not look for one, so it is undefined to them, but in a build with `LD_PARANOID`: there each call that may change a structure checks it as it returns, and traps as the checker does, or by `__builtin_trap()` in the ring's calls, but init and destroy, which make no system call |
| A NULL where a pointer is required | Undefined. Each such parameter is declared `nonnull`, so the compiler warns where it sees one, and a program built with `-fsanitize=undefined` traps on it at the call |
| A call from a thread the function does not allow | Undefined: a data race, which nothing detects |
| A container used before it is made | Undefined |
| A container used after destroy | The array, the hash map and the byte buffer are empty, as when made, and may be used again. The ring buffer has no buffer, as after an `ld_ringbuf_init` that failed: it is empty and a push on it traps, until `ld_ringbuf_init` makes it again |

## Hostile input

Each header's top comment has a part "Hostile input", which gives the worst case of each function, what is keyed, what has a limit and what is not constant-time, and a table, "Promises", which gives for each function whether it calls its allocator, which system calls it may make, whether a signal handler and the child of a raw clone may call it, and which threads may. In short:

| Header | Keyed | Worst case | Limit | Not constant-time |
| --- | --- | --- | --- | --- |
| `<lightdata/array.h>` | Nothing | An insert or a remove moves the elements after its index: at index 0 the whole array, so n inserts at the front cost O(n^2); `ld_array_insert_range` and `ld_array_remove_range` move them once for n, and `ld_array_swap_remove` moves one | `max_count` elements and `max_bytes` bytes of buffer, which a growth stops at and a call past them says `LC_ERR_NOSPC` to; `ld_array_shrink` gives the spare capacity back | Nothing reads an element but to copy it; the time tells the count and the index |
| `<lightdata/bytes.h>` | Nothing | O(1) a byte over a run of appends and consumes: a consume moves nothing, and an append or a reserve the back has no room for moves the readable bytes to the front only when the room consumed there is at least as large, or grows to twice the capacity; at `max_bytes`, where it cannot grow, that move is O(count) a call, which a `max_count` of at most half of `max_bytes` keeps paid for | `max_count` readable bytes, a reserve's room among them, and `max_bytes` bytes of block, its NUL and the room consumed at its front among them: an append or a reserve past them says `LC_ERR_NOSPC`; `ld_bytes_shrink` gives the room back | Nothing reads a byte but to copy it; `ld_bytes_text` ends at the first NUL among the bytes, which a program checks for before it passes input on as a C string |
| `<lightdata/hashmap.h>` | SipHash-1-3 under a key of each map's own, from `getrandom` or the caller's; a map of `ld_hashmap_create` takes a new one, once a table, when an entry lies past a bound or a run of entries past their home slots grows past another | A small number of slots on average while the key is secret, whatever the keys; for one who knows it, a probe of up to 2 log2 c + 64 slots and a set or a remove that moves up to 1,152 entries, until the map takes a new key, and up to the whole table in a map of the caller's key; a pass, and a cursor's, walks the whole table | `max_count` entries, and `max_bytes` bytes of the table and of the keys' copies, which bound a key's length too: a set of a new key past them says `LC_ERR_NOSPC`; the table never shrinks on its own, and `ld_hashmap_shrink` gives it back after bulk removals | A lookup's time and a pass's order tell where keys lie: a map's keys should not be secrets that an attacker can time |
| `<lightdata/list.h>` | Nothing | O(1), and `ld_list_check` O(count) | None: it holds the program's own nodes | Nothing |
| `<lightdata/ringbuf.h>` | Nothing | O(1), and no call waits; `push_n` and `pop_n` copy the elements they move | Its capacity, fixed by `ld_ringbuf_init`: a push past it says `LC_ERR_FULL`, and `push_n` takes what fits; `max_count` below it, at which a push says `LC_ERR_NOSPC`, and `max_bytes`, which an init of a larger buffer is refused by | Nothing |
| `<lightdata/sort.h>` | Nothing, and needs nothing | At most 2 n log2 n + 2 n comparisons, whatever the order | None: it takes no memory | Which elements it compares and swaps tells their order |

A program sets the limits of a container when it makes it, in an `ld_limits` given to `ld_array_create_with`, `ld_hashmap_create_with`, `ld_hashmap_create_keyed_with`, `ld_ringbuf_init_with` or `ld_bytes_create_with`, and may change those of an array, a map or a byte buffer later with `ld_array_set_limits`, `ld_hashmap_set_limits` or `ld_bytes_set_limits`, which refuse limits below what it holds. `max_bytes` counts what the container holds of its allocator between calls: an array's buffer, a ring's buffer, a map's table and its keys' copies, and a byte buffer's block, its NUL and the room consumed at its front among it; not the allocator's own overhead, nor the moment a growth, a shrink or a rekey holds the old block and the new. A limit of 0 is an error, `LC_ERR_INVAL`, never "no limit", which is `LD_NO_LIMIT`, and `LD_LIMITS_NONE` is both; the plain make functions take `LD_LIMITS_NONE`. A removal, a consume, a commit, a clear, a shrink, a new value for a key a map holds and a rekey are never refused. The list takes no limit: it allocates nothing, and the program allocates its nodes, where a bound on them belongs.

A program that installs a seccomp filter: the sets of a map of `ld_hashmap_create` call `getrandom`, at the first that allocates its table and at any later rekey. The comment of `ld_hashmap_create` says what a filter that refuses it, or one that kills the process for it, makes of each; a map of `ld_hashmap_create_keyed` never calls it, until `ld_hashmap_destroy` makes it one of `ld_hashmap_create`.

Each container that allocates, the array, the hash map, the ring buffer and the byte buffer, does so through an allocator of lightc's (`<lightc/allocator.h>`), which it keeps from when it is made to its destroy: `ld_array_create_with`, `ld_hashmap_create_with`, `ld_hashmap_create_keyed_with`, `ld_ringbuf_init_with` and `ld_bytes_create_with` take one, with the container's limits, and `ld_array_create`, `ld_hashmap_create`, `ld_hashmap_create_keyed`, `ld_ringbuf_init` and `ld_bytes_create` take lightc's heap and no limits. Over lightc's pages, an arena or a buffer, a program links no `heap.o`; over an arena or a buffer, whose free gives nothing back, a container's memory comes back when the arena does. Each header's "Memory" paragraph says what each allocator makes of its container.

## Building

lightdata builds on lightc 0.2.3 or newer, the first with `<lightc/allocator.h>` (`LC_HAS_ALLOCATOR`). `configure` finds it as `LIGHTC=/path`, then the submodule `lightc/`, which pins v0.2.3, then a sibling checkout `../lightc/`. It configures and builds only the submodule, in lightdata's mode; another tree must already have its `build/liblightc.a`.

```sh
git submodule update --init
./configure debug          # or release (the default), tiny, ubsan; --pie or --no-pie; ./configure clean removes build/
ninja                      # build/liblightdata.a, the suites, the regress programs, the example and the benchmark
ninja test                 # the suites, the regress programs of fixed defects, the example, and the checks of version.h and of a program over pages alone
ninja bench                # the benchmark
./configure hosted && ninja hosted-test   # the fuzz targets, with clang against glibc, over their corpora, and the threaded tests under ThreadSanitizer
sh ci/headers.sh gcc clang # each public header alone, as C23 and as C17
CFLAGS=-DLD_PARANOID ./configure ubsan && ninja test   # the paranoid build, below
```

The suites, the regress programs, the example and the benchmark link as lightc 0.2.2 and later link their own: static PIEs, which the kernel loads at a random base, but in tiny, which links static executables. `--pie` or `--no-pie` links them as one kind in any freestanding mode, and the submodule is configured with it too. Every object of lightdata's is position-independent code (`-fPIE`), so `liblightdata.a` links into either kind of program.

`configure` compiles every object of lightdata's own, in every mode, with `-fstack-protector-strong`, `-fstack-clash-protection` and `-ftrivial-auto-var-init=zero` (`=pattern` in the hosted lane, so that the fuzzing sees a read of a local never written), and with GCC on aarch64 also with `--param=stack-clash-protection-guard-size=12`, so that a frame larger than a page is touched a page at a time even on a coroutine's stack, whose guard is one page, and the bytes of a local that a path reads before writing them are zeros, never what an earlier call left on the stack. It stops, naming the flag, when the compiler does not take one of them: `-ftrivial-auto-var-init=zero` needs GCC 12 or clang 16, or newer. The flags change lightdata's objects only: lightc's library keeps lightc's flags, and a program's own code those of its own build.

### The paranoid build

Each structure has a checker, `ld_array_check`, `ld_hashmap_check`, `ld_list_check`, `ld_ringbuf_check` and `ld_bytes_check`, which walks it in time in proportion to its size, or in constant time for the byte buffer, whose bytes are the program's, allocates nothing and changes nothing, and stops the program, naming the invariant that broke, when one does not hold. A program may call one whenever it may read the structure; each header says what its checker checks.

A build with `LD_PARANOID` defined, as `CFLAGS=-DLD_PARANOID ./configure MODE` makes in any of the four freestanding modes, also calls a structure's checker each time a call that may change the structure returns, its errors too, so the call that breaks a structure, or the first one after a stray write broke it, stops the program. It is for tests and fuzzing: a check walks the whole structure, so a hash map's set takes time in proportion to its table. `configure` says `with LD_PARANOID` when it sees it. The hosted lane always builds so, and CI runs the suites and the regress programs in such a build of the ubsan mode on x86_64. In the ring's push, pop, clear, push_n, pop_n, commit and release, which promise to make no system call, the check stops the program by `__builtin_trap()`, which names nothing, so that they make no system call in that build either.

Without `LD_PARANOID` the library's code is what it is without the checkers: a program pays for a check only where it calls a checker itself.

A program links `liblightdata.a` before `liblightc.a`, with lightc's flags, and puts lightdata's `include/` before lightc's: lightc 0.2.x still has headers of the same names, with the old names in them, which 0.3.0 removes.

The programs here use helpers of the lightc tree that `configure` finds: the suites and regress programs its `tests/test.h` and its runner, `tests/run.sh`; the example its `examples/checks.h`; the benchmark its `bench/bench.h`; and the fuzz targets its `tests/fuzz/fuzz.h` and `tests/fuzz/shim.c`. `tests/regress/manifest` says how a fixed defect gets its regress program, and `ci/fuzz.sh` how to fuzz a target and how to add one.

## License

MIT, as lightc's: see `LICENSE`.
