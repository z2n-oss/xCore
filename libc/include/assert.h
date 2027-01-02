// Include again to pick up changes to NDEBUG.
#undef assert
#ifdef NDEBUG
#define assert(...) ((void)0)
#else
#include <xc/cdefs.h>
__XC_BEGIN_DECLS
__XC_NORETURN void __xc_assert_fail(const char *expression, const char *file, int line,
                                    const char *function) __XC_NOEXCEPT;
__XC_END_DECLS
#define assert(...)                                                                                \
    ((__VA_ARGS__) ? (void)0 : __xc_assert_fail(#__VA_ARGS__, __FILE__, __LINE__, __func__))
#endif
