#pragma once
#include <vise.h>
#include <atomic>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace vise::startup {

// Construct on the host's title owner thread at session creation. The host
// supplies the synchronous state-2 event before job construction, and holds
// a strong module reference until this call returns. Never queue or retry.
class Dispatcher final {
#ifdef _WIN32
    const DWORD owner_ = GetCurrentThreadId();
#else
    const unsigned long owner_ = 0;
#endif
    std::atomic<bool> consumed_{false};

public:
    enum class Result { wrong_thread, duplicate, unavailable, declined, notified };

#ifdef _WIN32
    [[nodiscard]] Result before_changeset_jobs(HMODULE retained_core) noexcept {
        if (GetCurrentThreadId() != owner_) return Result::wrong_thread;
        if (consumed_.exchange(true)) return Result::duplicate;
        if (!retained_core) return Result::unavailable;
        using Notify = int (VISE_CALL*)();
        const auto notify = reinterpret_cast<Notify>(
            GetProcAddress(retained_core, "vise_core_notify_phase2_v1"));
        if (!notify) return Result::unavailable;
        return notify() == 1 ? Result::notified : Result::declined;
    }
#else
    [[nodiscard]] Result before_changeset_jobs(void* retained_core) noexcept {
        (void)retained_core;
        (void)owner_;
        consumed_.store(true, std::memory_order_relaxed);
        return Result::unavailable;
    }
#endif
};
}
