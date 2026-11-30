#pragma once

#if defined(_MSC_VER)
#define MSS_NOINLINE __declspec(noinline)
#else
#define MSS_NOINLINE __attribute__((noinline))
#endif
