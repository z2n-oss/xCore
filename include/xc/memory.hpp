#pragma once
#include <xc/base.hpp>

#if __STDC_HOSTED__
#include <string.h>
#else
extern "C" void *memset(void *, int, size_t) noexcept;
extern "C" void *memcpy(void *, const void *, size_t) noexcept;
extern "C" void *memmove(void *, const void *, size_t) noexcept;
extern "C" int memcmp(const void *, const void *, size_t) noexcept;
#endif
