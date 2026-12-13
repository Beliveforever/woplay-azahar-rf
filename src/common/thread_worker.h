// Copyright 2020 yuzu Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <queue>

#include "common/polyfill_thread.h"
#include "common/thread.h"
#include "common/unique_function.h"

namespace Common {

template <class StateType = void>
class StatefulThreadWorker {
    static constexpr bool with_state = !std::is_same_v<StateType, void>;

    struct DummyCallable {
        int operator()(std::size_t) const noexcept {
            return 0;
        }
    };

    using Task =
        std::conditional_t<with_state, UniqueFunction<void, StateType*>, UniqueFunction<void>>;
    using StateMaker =
        std::conditional_t<with_state, std::function<StateType(std::size_t)>, DummyCallable>;

public:
    explicit StatefulThreadWorker(std::size_t num_workers, std::string_view name,
                                  StateMaker func = {})
        : workers_queued{num_workers}, thread_name{name} {
        const auto lambda = [this, func](std::stop_token stop_token, std::size_t index) {
            Common::SetCurrentThreadName(thread_name.data());
            {
                [[maybe_unused]] std::conditional_t<with_state, StateType, int> state{func(index)};
                while (!stop_token.stop_requested()) {
                    Task task;
                    {
                        std::unique_lock lock{queue_mutex};
                        if (requests.empty()) {
                            wait_condition.notify_all();
                        }
                        Common::CondvarWait(condition, lock, stop_token,
                                            [this] { return !requests.empty(); });
                        if (stop_token.stop_requested()) {
                            break;
                        }
                        task = std::move(requests.front());
                        requests.pop();
                    }
                    if constexpr (with_state) {
                        task(&state);
                    } else {
                        task();
                    }
                    ++work_done;
                }
            }
            ++workers_stopped;
            wait_condition.notify_all();
        };
        threads.reserve(num_workers);
        for (std::size_t i = 0; i < num_workers; ++i) {
            threads.emplace_back(lambda, i);
        }
#ifdef __SWITCH__
        std::scoped_lock lock{registry_mutex};
        next_worker = first_worker;
        first_worker = this;
#endif
    }

#ifdef __SWITCH__
    ~StatefulThreadWorker() {
        std::scoped_lock lock{registry_mutex};
        auto** link = &first_worker;
        while (*link != this) {
            link = &(*link)->next_worker;
        }
        *link = next_worker;
    }

    // A service can outlive its manager through a guest session reference.
    // Drain its tasks while the service dependencies are still available.
    void DrainAndJoin() {
        WaitForRequests();
        for (auto& thread : threads) {
            thread.request_stop();
        }
        threads.clear();
    }

    // Called once after the emulation and network threads have joined. HBL
    // reuses this process, so even an idle thread's stack must be unmapped.
    template <typename Report>
    static std::size_t JoinRemaining(Report report) {
        std::size_t count = 0;
        for (;;) {
            std::vector<std::jthread> pending;
            std::string name;
            {
                std::scoped_lock lock{registry_mutex};
                auto* worker = first_worker;
                while (worker && worker->threads.empty()) {
                    worker = worker->next_worker;
                }
                if (!worker) {
                    return count;
                }
                name = worker->thread_name;
                pending.swap(worker->threads);
            }
            report(name, pending.size());
            count += pending.size();
            for (auto& thread : pending) {
                thread.request_stop();
            }
            // Destroy (join) outside the registry lock.
        }
    }
#endif

    StatefulThreadWorker& operator=(const StatefulThreadWorker&) = delete;
    StatefulThreadWorker(const StatefulThreadWorker&) = delete;

    StatefulThreadWorker& operator=(StatefulThreadWorker&&) = delete;
    StatefulThreadWorker(StatefulThreadWorker&&) = delete;

    void QueueWork(Task work) {
        {
            std::unique_lock lock{queue_mutex};
            requests.emplace(std::move(work));
            ++work_scheduled;
        }
        condition.notify_one();
    }

    void WaitForRequests(std::stop_token stop_token = {}) {
        std::stop_callback callback(stop_token, [this] {
            for (auto& thread : threads) {
                thread.request_stop();
            }
        });
        std::unique_lock lock{queue_mutex};
        wait_condition.wait(lock, [this] {
            return workers_stopped >= workers_queued || work_done >= work_scheduled;
        });
    }

    /// Takes off the list what no worker has begun, and returns how many pieces of work that
    /// were: for work that nothing depends on, when what it was to be done for goes away. What
    /// a worker is at is not touched (WaitForRequests waits for that, and no longer for these).
    std::size_t DropQueued() {
        std::size_t dropped = 0;
        {
            std::unique_lock lock{queue_mutex};
            dropped = requests.size();
            requests = {};
            work_done += dropped;
        }
        wait_condition.notify_all();
        return dropped;
    }

    const std::size_t NumWorkers() const noexcept {
        return threads.size();
    }

private:
#ifdef __SWITCH__
    inline static std::mutex registry_mutex;
    inline static StatefulThreadWorker* first_worker{};
    StatefulThreadWorker* next_worker{};
#endif
    std::queue<Task> requests;
    std::mutex queue_mutex;
    std::condition_variable_any condition;
    std::condition_variable wait_condition;
    std::atomic<std::size_t> work_scheduled{};
    std::atomic<std::size_t> work_done{};
    std::atomic<std::size_t> workers_stopped{};
    std::atomic<std::size_t> workers_queued{};
    std::string_view thread_name;
    std::vector<std::jthread> threads;
};

using ThreadWorker = StatefulThreadWorker<>;

} // namespace Common
