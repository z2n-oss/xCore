#include "../thread/once.hpp"
#include <mutex>

// libc++'s portable __call_once serializes registration through a process-wide
// mutex. xCore waits on the flag itself and shares rollback with pthread_once.
namespace std::inline _LIBCPP_ABI_NAMESPACE {
void __call_once(volatile once_flag::_State_type &state, void *arg, void (*run)(void *)) {
    static_assert(once_flag::_Unset == 0 && once_flag::_Pending == 1 &&
                  once_flag::_Complete == ~0ul);
    if (xc::libc::Once attempt{state}) {
        run(arg);
        attempt.commit();
    }
}
} // namespace std::inline _LIBCPP_ABI_NAMESPACE
