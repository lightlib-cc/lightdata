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
```

A program links `liblightdata.a` before `liblightc.a`, with lightc's flags, and puts lightdata's `include/` before lightc's: lightc 0.2.x still has headers of the same names, with the old names in them, which 0.3.0 removes.

The programs here use helpers of the lightc tree that `configure` finds: the suites and regress programs its `tests/test.h` and its runner, `tests/run.sh`; the example its `examples/checks.h`; the benchmark its `bench/bench.h`; and the fuzz targets its `tests/fuzz/fuzz.h` and `tests/fuzz/shim.c`. `tests/regress/manifest` says how a fixed defect gets its regress program, and `ci/fuzz.sh` how to fuzz a target and how to add one.

## License

MIT, as lightc's: see `LICENSE`.
