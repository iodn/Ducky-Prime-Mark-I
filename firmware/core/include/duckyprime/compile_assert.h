/*
 * DuckyPrime — C99 compile-time assertion helper for the 2012 AVR32 GCC
 * (4.4.7, no _Static_assert). A false condition produces a negative array
 * size at compile time and no object code.
 */
#ifndef DUCKYPRIME_COMPILE_ASSERT_H
#define DUCKYPRIME_COMPILE_ASSERT_H

#define DP_COMPILE_ASSERT(name, condition) \
    typedef char dp_compile_assert_##name[(condition) ? 1 : -1]

#endif /* DUCKYPRIME_COMPILE_ASSERT_H */
