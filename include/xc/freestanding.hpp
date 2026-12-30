#pragma once

// The distribution's libc++ headers target a hosted system. Select their
// threadless configuration before any library header chooses a host thread
// API. xCore supplies its own scheduler, TLS, allocator and synchronization.
#if !__STDC_HOSTED__ && __has_include(<__config_site>)
#include <__config_site>
#ifdef _LIBCPP_HAS_THREADS
#undef _LIBCPP_HAS_THREADS
#define _LIBCPP_HAS_THREADS 0
#endif
#endif
