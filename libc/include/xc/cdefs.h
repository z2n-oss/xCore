#pragma once

#ifdef __cplusplus
#define __XC_BEGIN_DECLS extern "C" {
#define __XC_END_DECLS }
#define __XC_NOEXCEPT noexcept
#define __XC_NORETURN [[noreturn]]
#else
#define __XC_BEGIN_DECLS
#define __XC_END_DECLS
#define __XC_NOEXCEPT
#define __XC_NORETURN _Noreturn
#endif
