#pragma once
#include <stddef.h>

#ifndef __cplusplus
typedef unsigned char char8_t;
typedef __UINT_LEAST16_TYPE__ char16_t;
typedef __UINT_LEAST32_TYPE__ char32_t;
#endif

typedef struct {
    unsigned int __state, __value;
} mbstate_t;
