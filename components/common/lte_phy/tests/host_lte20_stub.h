/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-ins the lte20 tests include with -include (heap_caps_aligned_alloc and its caps). */
#ifndef HOST_LTE20_STUB_H_
#define HOST_LTE20_STUB_H_
#include <stdlib.h>
#ifndef MALLOC_CAP_INTERNAL
#define MALLOC_CAP_INTERNAL 0
#define MALLOC_CAP_8BIT 0
#define MALLOC_CAP_SPIRAM 0
#endif
static inline void *host_aligned_alloc_h(size_t a, size_t n)
{
	void *p = NULL;

	(void)posix_memalign(&p, a, n);
	return p;
}
#define heap_caps_aligned_alloc(a, n, caps) host_aligned_alloc_h((a), (n))
#endif
