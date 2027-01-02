#pragma once

// Select xCore facilities before any libc++ header reads the distribution
// defaults. These switches describe the current native user library.
#include <__config_site>
#undef _LIBCPP_HAS_THREADS
#define _LIBCPP_HAS_THREADS 0
#undef _LIBCPP_HAS_FILESYSTEM
#define _LIBCPP_HAS_FILESYSTEM 0
#undef _LIBCPP_HAS_LOCALIZATION
#define _LIBCPP_HAS_LOCALIZATION 0
#undef _LIBCPP_HAS_WIDE_CHARACTERS
#define _LIBCPP_HAS_WIDE_CHARACTERS 0
#undef _LIBCPP_HAS_TIME_ZONE_DATABASE
#define _LIBCPP_HAS_TIME_ZONE_DATABASE 0
