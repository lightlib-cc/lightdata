# Reporting a defect

Report a defect that could affect security privately, through GitHub: on this repository's **Security** tab, choose **Report a vulnerability**. Please do not open a public issue or pull request for it.

Say which release or commit you found it in, which container or function it is in, what the defect lets input or a program do, and how to see it: a program, an input of a fuzz target, or the steps that show it, if you have them.

## In scope

lightdata's own code: `src/`, `include/` and the build. A defect is in scope when lightdata does not keep a contract its headers state, or one of the rules of its design, and in particular when:

- keys, elements or other input a program passes to a container can make lightdata read or write memory it should not, or corrupt a structure without its checker or the next call stopping the program;
- input can make an operation cost more than the worst case its header's "Hostile input" states, or a hash map's cost depend on the keys chosen by one who does not know the map's key;
- a misuse that lightdata documents as stopping the program, in README.md's "Misuse" or a header's misuse table, goes on instead, or one documented as an error is not refused;
- a function does what its header's "Promises" says it does not: allocates, makes a system call, or is unsafe where the table says a signal handler, the child of a raw clone or another thread may call it;
- the build drops a hardening flag it says it applies to lightdata's objects.

Out of scope here:

- defects in lightc, which lightdata is built on, its heap and allocators among them: report them to lightc. Tell us too if lightdata should stop using what they touch;
- what a header documents as undefined, such as a NULL where a pointer is required, a call from a thread the function does not allow, or a structure used before it is made;
- programs built on lightdata, which their authors look after.

## Which releases get fixes

Until 1.0.0, only the latest release gets fixes, as a new patch release. A fix that must change a struct's layout or remove a function waits for a minor release, as a patch release changes neither.

## After a report

A defect stays out of the repository's committed files, commit messages, issues and pull requests until it is fixed. The commit that fixes it carries its regress program, and a patch release follows; the regress program and the release's changelog say what was wrong, not how to make use of it.
