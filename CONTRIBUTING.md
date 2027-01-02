# Working on lightdata

lightdata is the container library for programs built on lightc, a freestanding C runtime for Linux on x86_64 and aarch64. This file is for people and agents who change lightdata. `README.md` says what it gives and how a program uses it; this is how to work on it.

## Freestanding

A program on lightc has no C library: lightc starts it, and its system calls are lightc's own. So the library, its suites, its regress programs, the example and the benchmark include no libc header and call no libc function. They use lightc's headers and the compiler's own freestanding ones, such as `<stdint.h>`, `<stddef.h>` and `<stdatomic.h>`. `configure` compiles each with `-ffreestanding`, with `-fstack-protector-strong`, whose canary lightc seeds, and with the hardening flags below, and with `-fPIE`, and links each program statically with `-nostdlib`, lightc's linker script, `liblightdata.a` and then `liblightc.a`: as a static PIE (`-static-pie`, entering at `_start_pie`, with the script's `-pie` twin) in every mode but tiny, whose programs are static executables, as lightc's own are.

The one exception is the hosted lane, `./configure hosted`, which builds nothing but the fuzz targets of `tests/fuzz/`, with clang against glibc, under ASan, UBSan and libFuzzer, and with `LD_PARANOID`, so that each change a target makes checks the structure; and the threaded tests of `tests/tsan/`, under ThreadSanitizer. It compiles the sources of lightdata that its `hosted_source` lines in `configure` name, unchanged, with the sources of lightc's that they call, `src/allocator.c`, `src/memory.c`, `src/string.c` and `src/random.c`, and lightc's `tests/fuzz/shim.c`, which makes lightc's heap glibc's malloc and its system calls syscall(2), and lightdata's `tests/fuzz/heap_shim.c`, which gives the two functions of lightc's heap that the shim does not, `lc_allocator_heap` and `lc_heap_check_block`, once for each sanitizer. There a fuzz target may use glibc, for its oracle, as `tests/fuzz/model_hashmap.c` uses malloc and snprintf, and a threaded test glibc's threads, as lightc's are not in the lane; a source of the library still may not.

## Hardening flags

Every object of lightdata's own, in every mode and in the hosted lane, is compiled with two flags more, and lightc's objects with neither: lightc's build compiles its library with its own flags, and the hosted lane compiles lightc's sources without them.

- **`-fstack-clash-protection`**, and with GCC on aarch64 `--param=stack-clash-protection-guard-size=12` too. A function whose frame is larger than a page touches it a page at a time as it makes it, so that it faults on the guard below a stack rather than stepping over it into the mapping below. GCC on aarch64 probes only every 64 KiB without the `--param`, and a coroutine's stack has a guard of one page; clang probes every page on both arches, and is not given the `--param`, which it would warn is unused. No function of lightdata had a frame larger than a page when the flag was added: it is there for one that comes later.
- **`-ftrivial-auto-var-init=zero`**. A local that its declaration leaves uninitialized is zeroed where it is declared, so the bytes of it that a path reads, copies or passes on before writing them are zeros, never what an earlier call left on the stack. It is a floor, not a value to rely on: both compilers still take such a read as undefined and warn of it as before, and GCC may fold a read of a scalar that one path leaves unwritten into the value another path writes. A local is still written before it is read. The hosted lane takes `-ftrivial-auto-var-init=pattern` in its place, which fills such a local with a repeated byte instead, so that a read of one, which neither ASan nor UBSan reports, shows to the models and assertions under the fuzzing as a wrong value.

`configure` tries each flag with the compiler under `-Werror` and stops, naming the flag, if the compiler does not take it, rather than build without it. GCC 12 and clang 16 are the first to take `-ftrivial-auto-var-init=zero`. `CFLAGS` comes after them, so it can turn one off for a build of one's own, as with `-fno-stack-clash-protection`; CI never does.

## What belongs in lightc

A system call, a thread primitive or anything else a runtime should give goes into lightc, as a change of lightc's, made and released there, and lightdata uses it once a lightc release has it.

The submodule, `lightc/`, pins a lightc release, v0.2.3, and moves only to another release's tag. `configure` stops on a lightc older than 0.2.3, or one whose `<lightc/version.h>` lacks `LC_HAS_ALLOCATOR`.

## Names, errors and comments

- **Names.** Every public function, type and function-like macro starts with `ld_`, and every constant with `LD_`. A header's guard is `LIGHTDATA_<NAME>_H`. An `lc_` name would clash with lightc 0.2.x, which still has its own copies of these containers and of the sort under `lc_` names: declared in headers of the same names, in its `include/lightdata/`, and defined in `liblightc.a`. For the same reason `configure` puts lightdata's `include/` before lightc's, and a program built on both must do the same. lightc 0.3.0 removes the copies.
- **Errors.** A function that can fail returns lightc's `lc_result`, or `lc_result_ptr` when it gives a pointer. Its `.error` is 0 on success, and otherwise a positive errno or one of lightc's codes from 4096 up, such as `LC_ERR_FULL`. Each result that must be checked is `[[nodiscard]]`.
- **Misuse.** Each function answers each kind of misuse as README's "Misuse" says, and its header's top comment lists the answers. An error for what input can bring about. A trap for what only a bug or a corruption can, through `ld_trap` of `src/internal.h`, which calls `lc_panic` and names the call, or `ld_trap_no_syscall`, which is `__builtin_trap()`, in a function that promises to make no system call; never `lc_panic` or `__builtin_trap` directly. A pointer parameter that must not be NULL is declared `[[gnu::nonnull(...)]]`, and its comment says that a NULL there is undefined; one that the function checks for NULL is not, as `nonnull` lets the compiler drop the check.
- **Comments.** Each public function and function-like macro has a comment right above its declaration, whose first sentence says what it does.
- **Checkers.** Each structure has a checker, `ld_<name>_check`, which takes a const pointer, walks the structure in time in proportion to its size, allocates nothing, changes nothing and traps through `ld_trap`, naming itself and the invariant that broke, with a reason of its own for each. Its header comment lists every invariant it checks and what it cannot see. A field or a rule added to a structure gets its line in the checker, and a death test in `tests/test_check.c` that breaks it in a sound structure and sees the checker name it. A function that may change a structure starts with its `<NAME>_PARANOID(...)` line, as `src/containers.c` says under "The checkers, and LD_PARANOID", so that a build with `LD_PARANOID` checks the structure on each return; one that promises no system call uses the `_NO_SYSCALL` form, which traps through `ld_trap_no_syscall`. Without `LD_PARANOID` the line is nothing, and a change that makes the release build of an existing function differ there is a defect.

## The version and the feature macros

The version is written in one place, `include/lightdata/version.h`, as `LD_VERSION_MAJOR`, `_MINOR` and `_PATCH`. `LD_VERSION_STRING`, `ld_version()` and the ABI tag are made from them, and `configure` reads them from there. A tree between two releases says the last one, and the release commit sets the next. A release that changes the layout of a struct, or the form of a function, raises the minor version, and with it the ABI tag, `ld_abi_MAJOR_MINOR`, which `src/version.c` defines: a program built with the headers of one minor version then does not link with the library of another. A patch release keeps the ABI.

README's "Versions" gives the rule a program relies on, and a change keeps it. While lightdata is 0.x, a change that removes or renames a function, changes the form of one, or changes the layout of a struct goes only into a minor release. A patch release fixes defects and may add a function or a macro, and changes none of those. A change says in `CHANGELOG.md`, in the section of the release it goes into, what it adds, changes or fixes, and, under that section's "Upgrading", what a program must change for it. lightdata has no snapshot of its API yet, so that section is the one record of a change of the API, and a review checks it against the headers' diff.

Each public header includes `<lightdata/version.h>`, and has a feature macro there, `LD_HAS_<NAME>`, named as the header is. A new structure's header adds its macro, with the number of the release that brings it, as `version.h` says, and `tests/test_version.c` checks that value once the release is out, as the macro keeps it from then on. `ninja test` runs `tests/version.sh`, which fails when a header lacks its macro or its include of `version.h`, or a macro names no header, and which links a program with a header and a library of two minor versions to see that they do not link; `tests/test_version.c` checks that the macros agree with each other.

## Fixing a defect

A defect that could affect security is reported as `SECURITY.md` says, and stays out of every committed file, commit message, issue and pull request until it is fixed: the commit that fixes it is the first to describe it, and carries its regress program.

A fixed defect gets a regress program, `tests/regress/<id>.c`, named by the defect's id, which has only letters, digits and dashes; an id that came from lightc keeps the id it had there. The program is written as a suite is, with lightc's `tests/test.h`, and has no wait without a bound. Its tests assert the defect's symptom, so it fails while the defect is there and passes once it is fixed. The comment at its top says what the code must do, the contract that the defect broke, then what went wrong and what the fix changed: it describes the defect in terms of that contract, not of how to make use of it.

List the id in `tests/regress/manifest` as `gating`, and run `./configure` again, which reads that file and writes the program's build edges: `ninja test` then runs it with the suites, and `ninja regress` alone. Show that it fails without the fix: in a checkout of the commit before the fix, add the program and its line of the manifest, then run `./configure`, `ninja` and `ninja regress`. A program that needs compile or link flags of its own, such as `-fstack-protector-all` or `-Wl,--wrap=NAME`, has them in `tests/regress/<id>.cflags` or `tests/regress/<id>.ldflags`. The manifest says the rest.

## Adding a fuzz target

A target is `tests/fuzz/NAME.c`, NAME being a word, an underscore and what it tests, as `model_hashmap`, which checks the hash map against a model of its own.

1. Write `tests/fuzz/NAME.c`: `LLVMFuzzerTestOneInput`, which reads its input with lightc's `tests/fuzz/fuzz.h`, runs lightdata, compares it with its oracle and calls `fuzz_fail` on a difference. A comment at its top says what it compares and lists each difference it allows, deliberate or a known defect by its id, each marked in the code with its name. It includes the headers it tests, and never `<lightc/syscall.h>`, whose names clash with glibc's.
2. Make its corpus, `tests/fuzz/corpus/WHAT/`, WHAT being NAME after its first underscore, as `hashmap`: a block of seeds in `tests/fuzz/seeds.sh`, or a few files of the format. Then fuzz it and merge, as below, and commit what the merge leaves.
3. Add `hosted_target NAME` beside the `hosted_target` lines of `configure`, with the link flags of any library it compares with, such as `-lz` after the name of a target that compares with zlib; a `hosted_source` line for each source of lightdata's it needs that the lane does not compile yet; and a `hosted_lightc_source` line for each source of lightc's that those call.
4. When its oracle is a library that CI's runner lacks, install its package in the step of `.github/workflows/ci.yml` that installs the hosted cells' toolchain, and in the one of `.github/workflows/fuzz.yml`.

Each structure has a model target, `model_WHAT`: `model_hashmap`, `model_bytemap`, `model_array`, `model_list`, `model_ringbuf`, `model_bytes` and `model_sort`. It holds a model of the structure, or an oracle, that shares no code with lightdata, and reads its input as a list of operations, each a byte that picks a case of one switch, then its arguments. Each case makes one call as the header allows it, or a few in a row, makes the same change to the model, and compares every answer, error and pointer the call gives. After every operation the target calls the structure's checker, `ld_WHAT_check`, and compares the whole structure with the model; the sort, which has no checker, is checked for the same elements, in order, within its bound. A new operation is one more case, and one more block of seeds. A misuse that the header answers with a trap is not driven, as the target cannot survive it: the comment at the target's top names each one left out. `tests/fuzz/heap.h` wraps lightc's heap, through `-Wl,--wrap` on the target's `hosted_target` line, so that a model counts the heap calls each function's Promises allow and has an allocation refused when it says, for the `LC_ERR_NOMEM` paths. Outside the lane, `tests/test_allocator.c` runs each container over the test allocator, `tests/test_allocator.h`, which wraps lightc's heap the same way, records each live block with its size, and refuses the nth allocation: each container is run once for each allocation it makes, with that one refused, and must say `LC_ERR_NOMEM`, or succeed where its header says a refusal is no error, keep what it held and leak nothing. A container that allocates in a new place adds its calls there. A container that allocates takes the limits of `<lightdata/limits.h>` in its `_with` make function, and each growing call looks at them before it allocates: its model drives them, with a LIMITS operation and limits at its make, and `tests/test_allocator.c` checks that a limit refuses with no allocation and the container as it was, and that the bytes the container holds, block by block, are those `max_bytes` counts.

```sh
./configure hosted && ninja
sh ci/fuzz.sh fuzz NAME 600 build/fuzz-run/NAME        # fuzz it for ten minutes
sh ci/fuzz.sh merge NAME build/fuzz-run/NAME/merged    # fold what it found into its corpus
ninja hosted-fuzz                                      # every target over its corpus, as CI does
```

`ci/fuzz.sh` says what each command does, and `configure`, under "The hosted lane", how the lane is built.

## Adding a threaded test

A structure that threads may share, such as the ring buffer, has a threaded test, `tests/tsan/NAME.c`, which the hosted lane builds with clang's `-fsanitize=thread` against glibc, and `ninja hosted-tsan` runs under ThreadSanitizer, as CI does on both arches. ThreadSanitizer reports a data race: two accesses to the same bytes from two threads, at least one a write and not both atomic, neither of which happens before the other, by the C11 model rather than the machine's. It cannot see an order too weak between atomics alone, with no plain access to race; a test's comment says what that leaves unseen there.

1. Write `tests/tsan/NAME.c` with glibc's threads and stdio: threads that call the structure only as its header allows, as `tests/tsan/ringbuf.c` does for each rule of `ringbuf.h`'s "Threads", and checks of what each gets. A failure prints `FAIL: NAME: ...` and ends the process with status 1, the last line of a pass is `PASS: NAME`, and every wait is bounded, as by `alarm()`. It defines `lc_panic_at` when it links a structure that may panic, as the lane links no lightc library.
2. Add `hosted_tsan NAME` beside the `hosted_tsan` lines of `configure`, and a `hosted_source` line for each source of lightdata's it needs that the lane does not compile yet.
3. Show that it finds a race: in a copy of the source outside the tree, weaken one of the structure's releases or acquires to relaxed, build the test against it, and see ThreadSanitizer report the race. Keep the mutant out of the tree.

`ci/tsan.sh` first runs `tests/tsan/canary.c`, which races on purpose, and fails the lane, without running the tests, unless ThreadSanitizer reports that race: so a ThreadSanitizer that cannot start, as on an aarch64 kernel whose address space it does not know, fails rather than passes. The lane builds lightdata's sources for it without `LD_PARANOID`, whose checks add loads with acquire after each call that may change a structure and could hide the race that a missing acquire makes.

## The programs' helpers come from lightc

The programs here use helpers of the lightc tree that `configure` finds, as `LIGHTC=`, the submodule or a sibling `../lightc/`: the suites and regress programs its `tests/test.h` and its runner, `tests/run.sh`; the example its `examples/checks.h`; the benchmark its `bench/bench.h`; and the fuzz targets its `tests/fuzz/fuzz.h` and `tests/fuzz/shim.c`. `configure` adds their directories to the include path of the programs that use them, and `compile_flags.txt` gives them to an editor. They are lightc's, so a change to one is a change of lightc's.

`tests/test.h` runs each test in a child process of its own, under a limit of 10 s, so no test sees what another changed: its comment says how to give a test another limit and how to write a test that expects its process to die. A test of a misuse that lightdata stops with `ld_trap` uses `misuse_expect_panic` of `tests/regress/misuse.h`, lightdata's own, which runs the misuse in a child, with a bounded wait, and checks that it died of SIGABRT and that the panic named the call; one that it stops with `ld_trap_no_syscall` uses `misuse_expect_trap`, which checks that the child died of the arch's trap signal and wrote nothing.

## Why the freestanding modes build with GCC only

The four freestanding modes, debug, release, tiny and ubsan, build with GCC: `CC` defaults to gcc, and CI builds them with gcc-14. Every suite and regress program includes lightc's `tests/test.h`, whose `TEST_ASSERT_EQ`, `TEST_ASSERT_NEQ` and their `TEST_REQUIRE_` twins declare their operands with `__auto_type`. clang's `-Wpedantic`, one of the warnings every mode builds with, reports that as a GNU extension, and the `CFLAGS=-Werror` that CI builds with makes it an error.

clang builds the hosted lane, whose fuzz targets do not use `tests/test.h`, and is one of the compilers that `ci/headers.sh` compiles each public header with.

## Building and testing

```sh
git submodule update --init
./configure debug          # or release (the default), tiny, ubsan; ./configure clean removes build/
ninja                      # build/liblightdata.a, the suites, the regress programs, the example and the benchmark
ninja test                 # the suites, the regress programs of fixed defects and the example
ninja regress              # the regress programs of fixed defects alone
ninja bench                # the benchmark
./configure hosted && ninja hosted-test   # the fuzz targets over their corpora, and the threaded tests under TSan
sh ci/headers.sh gcc clang # each public header alone, as C23 and as C17
CFLAGS="-Werror -DLD_PARANOID" ./configure ubsan && ninja test   # the paranoid build, as CI's paranoid cell
```

When lightc is the submodule, `configure` configures it in the same mode, with the same compiler and none of `CFLAGS` or `LDFLAGS`, and `ninja` builds its library as a step of lightdata's build. CI runs `ninja test` in the four modes on both arches and the hosted lane's two parts, `ninja hosted-fuzz` and `ninja hosted-tsan`, on both, each built with `CFLAGS=-Werror`, and `ci/headers.sh`, which compiles with `-Werror` itself, with each compiler it has. Build with `CFLAGS=-Werror` to see what CI will.

### The paranoid build

`LD_PARANOID` asks the library to check each structure as each call that may change it returns: a build gets it from `CFLAGS`, in any freestanding mode, and `configure` prints `with LD_PARANOID` when it sees it there. The hosted lane builds the library and its fuzz targets with it always. CI's `paranoid` cell builds the ubsan mode with `CFLAGS="-Werror -DLD_PARANOID"` on x86_64 and runs `ninja test` and `ninja regress` in it. A check walks the whole structure, so a test or a regress program that makes many changes to a large structure is slow there; such a program may make fewer under `#ifdef LD_PARANOID`, at the same load and with the same assertion, and its comment must say so, as the probe tests of `tests/test_containers.c` and `DS-hashmap-copy-quadratic` do. A test that sees the paranoid check itself, as the wiring tests of `tests/test_check.c` do, says what each build does.

### The nightly fuzzing

Each night `.github/workflows/fuzz.yml` fuzzes every target of the hosted lane for an hour on x86_64, one job a target, taking the targets from the `hosted_target` lines of the commit it fuzzes. A job fails when an input, of the committed corpus or one the fuzzing made, crashes, trips ASan or UBSan, or makes the target report a difference from its oracle, and also when the fuzzing leaves any input in its `crashes/`, as one that ran 10 s or more. A job that passed leaves the corpus with what the night found, minimized, as the artifact `fuzz-NAME`, for 30 days. The workflow commits nothing: to keep a night's inputs, fold that corpus into the committed one, and commit what the merge leaves. When other targets share the corpus, as `weak_hashmap` shares `model_hashmap`'s, the merge keeps what each of them reaches. A failure's input joins a corpus only once its defect is fixed.

```sh
./configure hosted && ninja
gh run download RUN -n fuzz-NAME -D DIR   # RUN: the run's id, from gh run list -w fuzz.yml
sh ci/fuzz.sh merge NAME DIR
ninja hosted-fuzz
```

A failure stays private until its fix is released: a failing target is a possible security defect, and the repository is public, with its runs' logs, annotations and artifacts. So a failing job says only that its target failed. Its log shows nothing of what `ci/fuzz.sh`, libFuzzer or the sanitizers printed, and its one annotation names the target and says where the details are. The details, each input that failed, `fuzz.log`, `merge.log`, the run over the corpus, what `ci/fuzz.sh` printed and the night's corpus, go only into the artifact `fuzz-NAME.tar.gpg`, for 30 days: one tar, encrypted on the runner to the OpenPGP public key in the repository variable `FUZZ_KEY`, which only the holder of its secret key can read. Without that variable, or with a key gpg cannot encrypt to, a failing job uploads nothing of its failure, and its annotation says why: the details are lost, not exposed. A failure over the committed corpus comes back when the workflow is run again by hand once the key is set; one the fuzzing found may not. So each job that passes warns while the key is missing or unusable.

To set the key, make a key pair for it, as below, or use an encryption key you have. The runner's gpg is Ubuntu 24.04's, 2.4, so the key must be one gpg 2.4 can use: an ed25519 key with a cv25519 subkey, as below, or RSA, but not a post-quantum key of gpg 2.5. Put the public key, ASCII-armored, in `FUZZ_KEY` (Settings, Secrets and variables, Actions, Variables, New repository variable). A public key is no secret, so a variable holds it. Never put the secret key there: a job that finds a private key block refuses it, and that key is then to be replaced.

```sh
gpg --quick-gen-key 'lightdata nightly fuzzing' ed25519 cert never   # asks for a passphrase, and prints the key's fingerprint, FPR
gpg --quick-add-key FPR cv25519 encr never                             # the subkey the runner encrypts to
gpg --armor --export FPR                                               # the value of FUZZ_KEY
```

To read a failure, download its artifact, decrypt it and unpack it in a directory outside the tree, then run an input that failed again in a hosted build of the commit fuzzed, which the run's notice "Commit fuzzed" names:

```sh
gh run download RUN -n fuzz-NAME.tar.gpg -D DIR
gpg --decrypt DIR/fuzz-NAME.tar.gpg | tar -x -C DIR
build/fuzz/NAME DIR/fuzz-run/NAME/crashes/FILE
```

The file names no recipient, and the log no fingerprint, so that nothing public says whose key it is: gpg tries each of your secret keys until one opens it.

The tar holds `fuzz-run/NAME/crashes/`, the inputs that failed, `fuzz-run/NAME/fuzz.log` and `merge.log`, the logs, `fuzz/NAME.check.log`, the run over the corpus, `fuzz-run/NAME.check.out` and `fuzz-run/NAME.fuzz.out`, what `ci/fuzz.sh` printed, and `fuzz-run/NAME/merged/`, the night's corpus. Keep them, and anything that describes the defect, out of the repository and every public place until its fix is released; then the fix's regress program describes it as [Fixing a defect](#fixing-a-defect) says.

GitHub runs a schedule only from the default branch, so the copy of the workflow on `main` runs each night, and its first job picks the commit: the newest branch named for a version and `-pre`, as `v0.0.1-pre`, that has `tests/fuzz/`. To fuzz another branch, a tag or a commit each night, set the repository variable `FUZZ_REF` to it (Settings, Secrets and variables, Actions, Variables), and delete it to go back. To fuzz one once, run the workflow by hand with its `ref` input, and its `seconds` and `targets` inputs for how long and which. A push to `main` or a `-pre` branch that changes `tests/fuzz/`, `ci/fuzz.sh` or the workflow fuzzes the pushed commit for ten minutes a target. The comment at the top of the workflow says the rest.
