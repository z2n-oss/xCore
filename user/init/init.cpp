#include "ledger.hpp"
#include "loader/archive.hpp"
#include "protocol/startup.hpp"
#include <xc/events.hpp>
#include <xc/objects.hpp>
#include <xc/pci.hpp>

namespace {
using namespace services;
using namespace xc::abi;

// The root never reads a service manifest or the delegate's checkpoint.
// It holds the objects whose lifetimes exceed a manager incarnation.
class Root {
    const boot::Archive &archive_;
    u32 image_;
    UniqueHandle ports_[port_count], control_, io_, irq_, storage_, checkpoint_;
    UniqueHandle rtc_, clock_, disk_, volume_, sessions_;
    custody::Ledger ledger_;
    u64 manager_{};
    Mapping delivery_;
    bool observing_{};

    custody::Delivery &page() const { return *delivery_.data<custody::Delivery>(); }

    Result<u64> launch() {
        Launch spec{};
        spec.delegate = Rights::launch | Rights::launch_for | Rights::manage | Rights::reserve;
        spec.budget = Budget::reserve;
        spec.listen = ports_[index(Slot::manager)].get();
        spec.view = loader::payload();
        for (unsigned i = 0; i < port_count; ++i)
            spec.grants[i] = {ports_[i].get(), Rights::bind | Rights::send | Rights::transfer, 0};
        spec.grants[index(Slot::custody)] = {control_.get(), Rights::send, 0};
        spec.grants[index(Slot::io_ports)] = {io_.get(), Rights::transfer, 0};
        spec.grants[index(Slot::irq)] = {irq_.get(), Rights::transfer, 0};
        // Only object metadata is allocated here. The filesystem populates
        // its own pages. Failure must leave the recovery console accessible.
        if (!storage_) {
            // Leave at least half of current free memory outside the file budget.
            const auto budget = statistics().free_pages / 2;
            if (auto store = create_storage(budget))
                storage_ = std::move(*store);
        }
        if (!rtc_) {
            if (auto rtc = claim({Object::io_ports, 0x70, 2}))
                rtc_ = std::move(*rtc);
        }
        if (!clock_) {
            if (auto clock = create_memory(1))
                clock_ = std::move(*clock);
        }
        if (disk_) {
            spec.delegate = spec.delegate | Rights::launch_issuer;
            // A per-boot retention budget for immutable session snapshots.
            // Only touched pages consume physical storage.
            if (!sessions_) {
                constexpr usize bytes = 1024 * 1024;
                if (auto memory = create_memory(bytes / page_size))
                    sessions_ = std::move(*memory);
            }
            spec.grants[index(Slot::sessions)] = {sessions_.get(), Rights::memory_all, 0};
        }
        if (disk_ && !volume_) {
            // Charge live open records on demand. Disk file bytes never
            // consume this sparse memory budget.
            if (auto state = create_storage(statistics().free_pages / 2))
                volume_ = std::move(*state);
        }
        spec.grants[index(Slot::device)] = {disk_.get(), Rights::transfer, 0};
        spec.grants[index(Slot::volume_state)] = {volume_.get(), Rights::memory_all, 0};
        spec.grants[index(Slot::rtc_ports)] = {rtc_.get(), Rights::transfer, 0};
        spec.grants[index(Slot::civil_clock)] = {clock_.get(), Rights::memory_all, 0};
        spec.grants[index(Slot::storage)] = {storage_.get(), Rights::memory_all, 0};
        spec.grants[index(Slot::recovery)] = {checkpoint_.get(), Rights::read | Rights::write, 0};
        return loader::start(archive_, image_, "", spec);
    }

    void request_from(const Event &event) {
        UniqueHandle attachment(event.memory);
        const auto token = event.token();
        if (event.source != manager_ || !manager_) {
            (void)reply(token, Status::denied);
            return;
        }
        const auto &message = event.message;
        const auto op = custody::Op(message.op);
        if (op == custody::Op::power) {
            detail::invoke(Call::shutdown, environment().authority.value);
            (void)reply(token, Status::unsupported);
            return;
        }
        if (observing_ || !ledger_.acknowledge(message.args[0])) {
            (void)reply(token, Status::conflict);
            return;
        }
        switch (op) {
        case custody::Op::census:
            if (attachment && !checkpoint_) {
                auto window = Mapping::create({.length = page_size, .memory = attachment.get()});
                if (!window) {
                    (void)reply(token, window.error());
                    return;
                }
                delivery_ = std::move(*window);
                checkpoint_ = std::move(attachment);
            }
            if (!checkpoint_) {
                (void)reply(token, Status::missing);
                return;
            }
            (void)reply(token, Status::ok, ledger_.census(message.args[1], environment().pid));
            return;
        case custody::Op::drain: {
            if (!delivery_) {
                (void)reply(token, Status::missing);
                return;
            }
            ledger_.offer(page());
            Message answer{};
            answer.args[0] = ledger_.outstanding();
            observing_ = !ledger_.outstanding();
            (void)reply(token, Status::ok, answer);
            return;
        }
        default:
            (void)reply(token, Status::unsupported);
        }
    }

  public:
    Root(const boot::Archive &archive, u32 index) : archive_(archive), image_(index) {}

    bool acquire() {
        auto io = claim({Object::io_ports, 0x3f8, 8});
        auto line = claim({Object::interrupt, 4, 1});
        auto endpoint = create_port(true);
        if (!io || !line || !endpoint)
            return false;
        io_ = std::move(*io);
        irq_ = std::move(*line);
        control_ = std::move(*endpoint);
        // The modern block device can also be the firmware boot drive.
        if (auto drive = pci::claim(0x1af4, 0x1042))
            disk_ = std::move(*drive);
        for (unsigned i = 0; i < port_count; ++i) {
            if (!disk_ &&
                (i == index(Slot::block) || i == index(Slot::root) || i == index(Slot::identity)))
                continue;
            auto &port = ports_[i];
            auto result = create_port();
            if (!result)
                return false;
            port = std::move(*result);
        }
        return true;
    }

    int run() {
        EventLoop loop;
        Deadline retry = Deadline::at_ns(0);
        u64 previous{}, failures{};
        for (;;) {
            if (!manager_ && !retry.remaining_ns()) {
                const auto now = clock_ms();
                if (now - previous >= 1000)
                    failures = 0;
                previous = now;
                if (auto pid = launch())
                    manager_ = *pid;
                else
                    retry = Deadline::after(1000);
            }
            Event event{};
            auto rc = loop.wait_until(event, manager_ ? Deadline{} : retry);
            if (rc == Status::timeout)
                continue;
            if (rc != Status::ok)
                return 2;
            if (event.kind == Kind::request)
                request_from(event);
            else if (event.source == manager_) {
                if (event.kind == Kind::exited) {
                    observing_ = false;
                    manager_ = 0;
                    // Replace isolated failures immediately. A broken
                    // manager must not monopolize the root's event loop.
                    retry = Deadline::after(failures ? min(1000, 1ull << min(failures, 10)) : 0);
                    ++failures;
                }
            } else if ((event.kind == Kind::started || event.kind == Kind::forked ||
                        event.kind == Kind::exited) &&
                       !ledger_.record(event))
                return 3;
            if (!observing_)
                continue;
            if (event.kind == Kind::notification && page().cursor() == page().limit())
                (void)ledger_.acknowledge(page().cursor());
            if (!ledger_.outstanding() && ledger_.pending()) {
                ledger_.offer(page());
                detail::invoke(Call::notify, manager_, custody::advanced,
                               environment().authority.value);
            }
        }
    }
};
} // namespace

int app_main(const xc::abi::Startup &) {
    const auto &env = xc::environment();
    const auto archive = xc::boot::Archive::view(env.view, env.view_bytes);
    const auto image = archive.find("manager");
    if (image < 0)
        return 1;
    Root root(archive, image);
    return root.acquire() ? root.run() : 1;
}
