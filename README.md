# lightdata

Containers for programs built on lightc: a growable array, a hash map, a doubly linked list, a ring buffer and an in-place sort, under the prefix `ld_`.

Only `ld_sort` is ready for use. The array, the hash map, the list and the ring buffer will change before 0.1.0, in their interfaces as well as in their code.

| Header                  | What it gives                                                                                                                                                                             |
| ----------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `<lightdata/array.h>`   | `ld_array`: elements of one size in one growable buffer, which doubles as it grows: push, pop, insert, remove, reserve                                                                    |
| `<lightdata/hashmap.h>` | `ld_hashmap`: a hash map with string keys and `void *` values, open addressing with Robin Hood hashing in one flat array, each map keyed with SipHash-1-3                                 |
| `<lightdata/list.h>`    | `ld_list`: an intrusive doubly linked list, whose node is in the caller's struct, so no operation allocates                                                                               |
| `<lightdata/ringbuf.h>` | `ld_ringbuf`: a ring buffer of a fixed capacity, a power of 2, lock-free for one producer and one consumer                                                                                |
| `<lightdata/sort.h>`    | `ld_sort`: a heapsort in place, in the order of a comparison of the caller's, with at most 2 n log2 n + 2 n comparisons; it allocates nothing, uses no recursion and makes no system call |

A function that can fail returns lightc's `lc_result` or `lc_result_ptr`, whose `.error` is 0 on success, and each result that must be checked is `[[nodiscard]]`.

## Misuse

Each kind of misuse has one answer, the same in every build, but for what `LD_PARANOID` adds (see "The paranoid build" below). What input can bring about is an error. What only a bug or a corruption can bring about, where a container finds it, stops the program, so that it does not go on with a broken structure. Each header's top comment lists the answer of each of its functions.

| Misuse | Answer |
| --- | --- |
| No memory, no key from the kernel's random pool, a full ring, an index out of range, a size that does not fit in a `size_t`, an element size of 0 for an array or a ring buffer | An error: `.error` of an `lc_result`, such as `LC_ERR_NOMEM`, `LC_ERR_FULL` or `LC_ERR_INVAL`. A lookup or a pop says NULL or false. A hash map's rekey, when its probes pass a bound (`<lightdata/hashmap.h>`, "The probe bound"), is no error when it cannot have its table or its key: it is skipped, and the set succeeds |
| A change to a hash map during a pass over it that forbids it, or a generation that moved during one | A trap: `lc_panic`, which prints the call's name and ends the process by SIGABRT. A new value for a key the map holds is no misuse in a pass of `ld_hashmap_iterate` or `ld_hashmap_remove_if`: it moves no entry, allocates nothing and cannot fail. The pass of `ld_hashmap_clear` allows no change at all, a new value among them, as `value_free` would miss a value |
| A key a hash map does not hold | No error: `ld_hashmap_find` and `ld_hashmap_remove` say false, apart from a NULL value the map may hold; `ld_hashmap_get` says NULL for both |
| In the list, whose links are in the caller's memory: a link that does not point back, a node pushed while it is linked, a push on a list copied or moved, and a remove from a list the node is not in, where the list can tell | A trap: `lc_panic`, before the call writes anything |
| In `ld_sort`, which makes no system call: a count and size that describe no array, or a NULL base with elements to order | A trap: `__builtin_trap()`, which ends the process by SIGILL on x86_64 and SIGTRAP on aarch64, and prints nothing |
| In the ring buffer, whose push makes no system call: a push on a ring with no buffer, as destroy and an `ld_ringbuf_init` that failed leave one | A trap: `__builtin_trap()`, as in `ld_sort` |
| A structure that breaks one of its invariants, as a stray write into it or into the memory it points to can make: a count that is not the number of its elements, a link that does not point back, an entry out of its place | Its checker, `ld_array_check`, `ld_hashmap_check`, `ld_list_check` or `ld_ringbuf_check`, traps: `lc_panic`, naming the checker and the invariant. The other calls do not look for one, so it is undefined to them, but in a build with `LD_PARANOID`: there each call that may change a structure checks it as it returns, and traps as the checker does, or by `__builtin_trap()` in the ring's push, pop and clear, which make no system call |
| A NULL where a pointer is required | Undefined. Each such parameter is declared `nonnull`, so the compiler warns where it sees one, and a program built with `-fsanitize=undefined` traps on it at the call |
| A call from a thread the function does not allow | Undefined: a data race, which nothing detects |
| A container used before it is made | Undefined |
| A container used after destroy | The array and the hash map are empty, as when made, and may be used again. The ring buffer has no buffer, as after an `ld_ringbuf_init` that failed: it is empty and a push on it traps, until `ld_ringbuf_init` makes it again |

## Building

lightdata builds on lightc 0.2.1 or newer. `configure` finds it as `LIGHTC=/path`, then the submodule `lightc/`, which pins v0.2.1, then a sibling checkout `../lightc/`. It configures and builds only the submodule, in lightdata's mode; another tree must already have its `build/liblightc.a`.

```sh
git submodule update --init
./configure debug          # or release (the default), tiny, ubsan; ./configure clean removes build/
ninja                      # build/liblightdata.a, the suites, the regress programs, the example and the benchmark
ninja test                 # the suites, the regress programs of fixed defects and the example
ninja bench                # the benchmark
./configure hosted && ninja hosted-test   # the fuzz targets, with clang against glibc, over their corpora
sh ci/headers.sh gcc clang # each public header alone, as C23 and as C17
CFLAGS=-DLD_PARANOID ./configure ubsan && ninja test   # the paranoid build, below
```

`configure` compiles every object of lightdata's own, in every mode, with `-fstack-protector-strong`, `-fstack-clash-protection` and `-ftrivial-auto-var-init=zero`, and with GCC on aarch64 also with `--param=stack-clash-protection-guard-size=12`, so that a frame larger than a page is touched a page at a time even on a coroutine's stack, whose guard is one page, and the bytes of a local that a path reads before writing them are zeros, never what an earlier call left on the stack. It stops, naming the flag, when the compiler does not take one of them: `-ftrivial-auto-var-init=zero` needs GCC 12 or clang 16, or newer. The flags change lightdata's objects only: lightc's library keeps lightc's flags, and a program's own code those of its own build.

### The paranoid build

Each structure has a checker, `ld_array_check`, `ld_hashmap_check`, `ld_list_check` and `ld_ringbuf_check`, which walks it in time in proportion to its size, allocates nothing and changes nothing, and stops the program, naming the invariant that broke, when one does not hold. A program may call one whenever it may read the structure; each header says what its checker checks.

A build with `LD_PARANOID` defined, as `CFLAGS=-DLD_PARANOID ./configure MODE` makes in any of the four freestanding modes, also calls a structure's checker each time a call that may change the structure returns, its errors too, so the call that breaks a structure, or the first one after a stray write broke it, stops the program. It is for tests and fuzzing: a check walks the whole structure, so a hash map's set takes time in proportion to its table. `configure` says `with LD_PARANOID` when it sees it. The hosted lane always builds so, and CI runs the suites and the regress programs in such a build of the ubsan mode on x86_64. In the ring's push, pop and clear, which promise to make no system call, the check stops the program by `__builtin_trap()`, which names nothing, so that they make no system call in that build either.

Without `LD_PARANOID` the library's code is what it is without the checkers: a program pays for a check only where it calls a checker itself.

A program links `liblightdata.a` before `liblightc.a`, with lightc's flags, and puts lightdata's `include/` before lightc's: lightc 0.2.x still has headers of the same names, with the old names in them, which 0.3.0 removes.

The programs here use helpers of the lightc tree that `configure` finds: the suites and regress programs its `tests/test.h` and its runner, `tests/run.sh`; the example its `examples/checks.h`; the benchmark its `bench/bench.h`; and the fuzz targets its `tests/fuzz/fuzz.h` and `tests/fuzz/shim.c`. `tests/regress/manifest` says how a fixed defect gets its regress program, and `ci/fuzz.sh` how to fuzz a target and how to add one.

## License

MIT, as lightc's: see `LICENSE`.
