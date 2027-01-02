#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <link.h>
#include <new>
#include <pthread.h>
#include <stdexcept>
#include <typeinfo>

#if !__STDC_HOSTED__ || !__has_feature(cxx_exceptions) || !__has_feature(cxx_rtti)
#error This test needs hosted C++ with exceptions and RTTI
#endif

namespace {
struct Base {
    virtual ~Base() = default;
};

struct Other {
    virtual ~Other() = default;
};

struct Failure : Base, Other {
    int value;

    explicit Failure(int n) : value(n) {}
};

struct Scope {
    int &value;

    ~Scope() { value = value * 10 + std::uncaught_exceptions(); }
};

[[gnu::noinline]] void raise(int n, int &state) {
    Scope inner{state};
    throw Failure(n);
}

[[gnu::noinline]] Other *cast(Base *object) {
    return dynamic_cast<Other *>(object);
}

bool unwind(int n) {
    int state = 0;
    std::exception_ptr saved;
    try {
        Scope outer{state};
        raise(n, state);
    } catch (Base &base) {
        if (state != 11 || typeid(base) != typeid(Failure) || !cast(&base))
            return false;
        saved = std::current_exception();
    }
    if (!saved)
        return false;
    try {
        std::rethrow_exception(saved);
    } catch (const Failure &error) {
        return error.value == n && !std::uncaught_exceptions();
    }
    return false;
}

int attempts;

int initialize() {
    if (++attempts == 1)
        throw std::runtime_error("retry");
    return attempts;
}

int local() {
    static int value = initialize();
    return value;
}

bool retry() {
    try {
        (void)local();
        return false;
    } catch (const std::runtime_error &e) {
        if (e.what()[0] != 'r')
            return false;
    }
    return local() == 2 && local() == 2 && attempts == 2;
}

unsigned calls;

void recover() {
    ++calls;
    std::set_new_handler(nullptr);
}

struct Handler {
    std::new_handler original{std::set_new_handler(recover)};

    ~Handler() { std::set_new_handler(original); }
};

bool allocation() {
    volatile size_t huge = SIZE_MAX;
    void *result = &calls;
    if (posix_memalign(&result, 3, 40) != EINVAL || result != &calls ||
        posix_memalign(&result, 64, huge) != ENOMEM || result != &calls)
        return false;
    if (posix_memalign(&result, 64, 5))
        return false;
    const bool valid = uintptr_t(result) % 64 == 0;
    free(result);
    auto *aligned = ::operator new(9, std::align_val_t{256}, std::nothrow);
    const bool ok = aligned && uintptr_t(aligned) % 256 == 0;
    ::operator delete(aligned, std::align_val_t{256});
    if (!valid || !ok)
        return false;
    Handler handler;
    try {
        auto *unexpected = ::operator new(huge);
        ::operator delete(unexpected);
        return false;
    } catch (const std::bad_alloc &) {
        if (calls != 1 || std::get_new_handler())
            return false;
    }
    std::set_new_handler(recover);
    auto *failed = ::operator new[](huge, std::nothrow);
    const bool exhausted = !failed;
    ::operator delete[](failed);
    return exhausted && calls == 2;
}

int headers(dl_phdr_info *info, size_t size, void *) {
    if (size != sizeof(*info) || !info->dlpi_phdr)
        return -1;
    for (size_t i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_GNU_EH_FRAME)
            return 7;
    return 0;
}

void *worker(void *argument) {
    return unwind(77) ? argument : nullptr;
}
} // namespace

int main() {
    if (dl_iterate_phdr(headers, nullptr) != 7)
        return 1;
    if (!unwind(42) || !retry())
        return 2;
    if (!allocation())
        return 3;
    pthread_t id;
    void *result{};
    if (pthread_create(&id, nullptr, worker, &id) || !unwind(17) || pthread_join(id, &result) ||
        result != &id)
        return 4;
    return 57;
}
