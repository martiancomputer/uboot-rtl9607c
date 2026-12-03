/* SPDX-License-Identifier: GPL-2.0 */

#include "libgcc.h"

#if BITS_PER_LONG == 32

#include <linux/math64.h>

/* GCC's DI-mode division ABI passes a full-width divisor. On big-endian
 * o32 its high word occupies a2; treating it as word_type divided by that
 * high word, including zero for every divisor below 2^32.
 */
unsigned long long __udivdi3(unsigned long long u, unsigned long long b)
{
	return div64_u64(u, b);
}

#endif /* BITS_PER_LONG == 32 */
