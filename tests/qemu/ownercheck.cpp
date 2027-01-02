// Test image only. Interrupt the owner on either side of the release store.
#include <xc/objects.hpp>
#include <xc/shared_mutex.hpp>
#include <new>

namespace {
using namespace xc;

struct Data {
    SharedMutex mutex;
    u64 word{};
    u32 ready{};
};

i32 leave(void *arg) {
    auto &mutex = static_cast<Data *>(arg)->mutex;
    auto guard = mutex.lock();
    if (!guard || mutex.lock() != std::unexpected(Status::busy) ||
        fork_process() != std::unexpected(Status::busy))
        return 1;
    exit_thread(0);
}

enum class Exit { held, cleared, replaced, denied };

bool lose(Exit step, Data &data, const Data &alias) {
    data.ready = 0;
    const auto pid = fork_process();
    if (!pid)
        return false;
    if (!*pid) {
        auto &slot = current_rings().submissions->release_address;
        const auto key = abi::exit_owner(thread_id()) | abi::owner_waiters;
        const auto address = step == Exit::denied ? &alias.word : &data.word;
        __atomic_store_n(&slot, detail::address(address), __ATOMIC_RELEASE);
        __atomic_store_n(&data.word, key, __ATOMIC_RELEASE);
        __atomic_store_n(&data.ready, 1, __ATOMIC_RELEASE);
        wake_word(data.ready);
        while (__atomic_load_n(&data.ready, __ATOMIC_ACQUIRE) == 1)
            if (wait_word(data.ready, 1, 2000) == Status::timeout)
                exit_process(2);
        if (step == Exit::cleared)
            __atomic_store_n(&data.word, 0, __ATOMIC_RELEASE);
        if (step == Exit::replaced)
            __atomic_store_n(&data.word, key ^ (u64{1} << 33), __ATOMIC_RELEASE);
        __builtin_trap();
    }
    while (!__atomic_load_n(&data.ready, __ATOMIC_ACQUIRE))
        if (wait_word(data.ready, 0, 2000) == Status::timeout)
            return false;
    auto expected = __atomic_load_n(&data.word, __ATOMIC_ACQUIRE);
    __atomic_store_n(&data.ready, 2, __ATOMIC_RELEASE);
    wake_word(data.ready);
    if (step != Exit::denied) {
        // Replacement changes only the generation. The low half remains
        // equal even if death occurs just before the wait is submitted.
        auto &key = *reinterpret_cast<u32 *>(&data.word);
        if (step != Exit::replaced) {
            const auto status = wait_word(key, u32(expected), 2000);
            if (status != Status::ok && status != Status::conflict)
                return false;
        }
        expected = step == Exit::replaced ? expected ^ (u64{1} << 33) : 0;
    }
    const auto child = wait_process(*pid);
    return child && child->vector == 6 && __atomic_load_n(&data.word, __ATOMIC_ACQUIRE) == expected;
}
} // namespace

int app_main(const xc::abi::Startup &) {
    auto memory = create_memory(1);
    if (!memory)
        return 1;
    auto shared = Mapping::map(memory->get(), true);
    auto alias = Mapping::map(memory->get());
    if (!shared || !alias)
        return 2;
    auto &data = *::new (shared->data()) Data{};
    Thread worker;
    if (worker.start(leave, &data) != Status::ok || worker.join() != 0 || !data.mutex.lock())
        return 3;
    for (auto step : {Exit::held, Exit::cleared, Exit::replaced, Exit::denied})
        if (!lose(step, data, *alias->data<Data>()))
            return 4 + int(step);
    return 46;
}
