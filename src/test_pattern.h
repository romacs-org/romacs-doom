/* test_pattern.h: a WAD-free frame source for smoke tests. */
#ifndef ROMACS_DOOM_TEST_PATTERN_H
#define ROMACS_DOOM_TEST_PATTERN_H

#include <stdint.h>

/* Paint the pattern until the session ends.  Never returns. */
void test_pattern_run(uint32_t width, uint32_t height);

#endif
