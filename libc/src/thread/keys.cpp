#include "runtime/crt.hpp"
#include <xc/heap.hpp>
#include <xc/ownership.hpp>
#include <pthread.h>
#include <errno.h>
#include <new>

// The key owner and each installed binding pin this record. Deletion
// suppresses future callbacks without walking other threads' TLS.
struct XcThreadKey {
    void (*destroy)(void *);
    xc::u64 references{1};
    bool deleted{};

    bool active() const { return !__atomic_load_n(&deleted, __ATOMIC_ACQUIRE); }

    void retain() { __atomic_fetch_add(&references, 1, __ATOMIC_RELAXED); }

    void release() {
        if (!__atomic_sub_fetch(&references, 1, __ATOMIC_ACQ_REL))
            xc::free_bytes(this);
    }
};

namespace {
using namespace xc;

struct Binding {
    Binding *next;
    XcThreadKey *key;
    void *value;
};

void erase(Binding *&entry) {
    auto *old = entry;
    entry = old->next;
    old->key->release();
    free_bytes(old);
}

struct Values {
    Binding *first{};
    bool registered{}, draining{};

    Binding *&locate(pthread_key_t key) {
        auto **slot = &first;
        while (*slot && (*slot)->key != key) {
            if (!draining && !(*slot)->key->active())
                erase(*slot);
            else
                slot = &(*slot)->next;
        }
        return *slot;
    }

    void drain() {
        // A destructor may set another value or delete any key. Keep
        // links stable until the last pass and clear before the call.
        draining = true;
        for (unsigned pass = 0; pass < PTHREAD_DESTRUCTOR_ITERATIONS; ++pass) {
            bool called = false;
            for (auto *node = first; node; node = node->next) {
                auto *key = node->key;
                if (node->value && key->destroy && key->active()) {
                    called = true;
                    auto *value = node->value;
                    node->value = nullptr;
                    key->destroy(value);
                }
            }
            if (!called)
                break;
        }
        while (first)
            erase(first);
        draining = registered = false;
    }
};

constinit thread_local Values local;
} // namespace

extern "C" {
int pthread_key_create(pthread_key_t *out, void (*destroy)(void *)) noexcept {
    auto *storage = allocate_bytes(sizeof(XcThreadKey), alignof(XcThreadKey));
    if (!storage)
        return ENOMEM;
    *out = ::new (storage) XcThreadKey{destroy};
    return 0;
}

int pthread_key_delete(pthread_key_t key) noexcept {
    if (!key || __atomic_exchange_n(&key->deleted, true, __ATOMIC_ACQ_REL))
        return EINVAL;
    if (!local.draining)
        if (auto *&node = local.locate(key))
            erase(node);
    key->release();
    return 0;
}

void *pthread_getspecific(pthread_key_t key) noexcept {
    for (auto *node = local.first; node; node = node->next)
        if (node->key == key)
            return key->active() ? node->value : nullptr;
    return nullptr;
}

int pthread_setspecific(pthread_key_t key, const void *value) noexcept {
    if (!key || !key->active())
        return EINVAL;
    auto *data = const_cast<void *>(value);
    if (auto *&node = local.locate(key)) {
        if (!value && !local.draining)
            erase(node);
        else
            node->value = data;
        return 0;
    }
    if (!value)
        return 0;
    UniqueResource<void *, free_bytes> storage{allocate_bytes(sizeof(Binding), alignof(Binding))};
    if (!storage)
        return ENOMEM;
    if (!local.registered) {
        if (!crt::after_thread_locals([](void *state) { static_cast<Values *>(state)->drain(); },
                                      &local))
            return ENOMEM;
        local.registered = true;
    }
    key->retain();
    local.first = ::new (storage.release()) Binding{local.first, key, data};
    return 0;
}
}
