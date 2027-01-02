#include <fenv.h>
#include <shared/libc_common.h>
#include <src/__support/FPUtil/x86_64/FEnvImpl.h>

namespace fp = __llvm_libc::fputil;

extern "C" {
int fegetround() noexcept {
    return fp::get_round();
}

int fesetround(int direction) noexcept {
    return fp::set_round(direction);
}

int feclearexcept(int exceptions) noexcept {
    return fp::clear_except(exceptions & FE_ALL_EXCEPT);
}

int fetestexcept(int exceptions) noexcept {
    return fp::test_except(exceptions & FE_ALL_EXCEPT);
}

int feraiseexcept(int exceptions) noexcept {
    return fp::raise_except(exceptions & FE_ALL_EXCEPT);
}

int fegetexceptflag(fexcept_t *flags, int exceptions) noexcept {
    *flags = fexcept_t(fetestexcept(exceptions));
    return 0;
}

int fesetexceptflag(const fexcept_t *flags, int exceptions) noexcept {
    const int selected = exceptions & FE_ALL_EXCEPT;
    fp::clear_except(selected);
    // Merge only the selected flags. The LLVM x86 helper ORs status
    // into MXCSR without unmasking traps. Tests read both register files.
    return fp::raise_except(*flags & selected);
}

int fegetenv(fenv_t *env) noexcept {
    // FNSTENV also masks x87 exceptions, so restore the snapshot.
    if (fp::get_env(env))
        return -1;
    return fp::set_env(env);
}

int fesetenv(const fenv_t *env) noexcept {
    return fp::set_env(env);
}

int feholdexcept(fenv_t *env) noexcept {
    if (fp::get_env(env))
        return -1;
    fp::disable_except(FE_ALL_EXCEPT);
    return feclearexcept(FE_ALL_EXCEPT);
}

int feupdateenv(const fenv_t *env) noexcept {
    const int flags = fetestexcept(FE_ALL_EXCEPT);
    if (fesetenv(env))
        return -1;
    return feraiseexcept(flags);
}
}
