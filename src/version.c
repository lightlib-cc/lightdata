/*
 * version.c — the ABI tag, ld_abi_MAJOR_MINOR, that every object compiled
 * with lightdata's headers refers to: see <lightdata/version.h>.
 *
 * It is an absolute symbol, with no storage, so linking it costs a program
 * nothing. A program refers to it from each of its objects that includes a
 * header of lightdata's, so the linker takes this object from
 * liblightdata.a whatever else the program uses, and nothing more with it:
 * it is in an object of its own, which calls nothing.
 */

#include <lightdata/version.h>

__asm__(".globl " ld_version_text(LD_ABI_TAG) "\n\t"
        ".set " ld_version_text(LD_ABI_TAG) ", 0");
