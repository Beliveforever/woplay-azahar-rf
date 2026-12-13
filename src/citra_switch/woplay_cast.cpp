// SPDX-License-Identifier: GPL-3.0-or-later
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

// The Switch resolver in Eden ignores addrinfo hints, so numeric addresses
// can come back as TCP even for the ICE UDP listener. Limit this correction
// to the WebRTC transport. Keep the resolver's allocation and freeaddrinfo.
extern "C" int rf_cast_getaddrinfo(const char* host, const char* service,
                                    const addrinfo* hints, addrinfo** result) {
    const int status = getaddrinfo(host, service, hints, result);
    if (status == 0 && hints && hints->ai_socktype == SOCK_DGRAM &&
        hints->ai_protocol == IPPROTO_UDP) {
        for (auto* address = *result; address; address = address->ai_next) {
            address->ai_socktype = SOCK_DGRAM;
            address->ai_protocol = IPPROTO_UDP;
        }
    }
    return status;
}

#include <poll.h>
#include <mutex>
#include <thread>
#include <vector>

extern "C" int rf_cast_poll(struct pollfd* fds, nfds_t count, int timeout) {
    // Eden expects revents to be zero on every IPC call, including reuse after a wakeup.
    for (nfds_t i = 0; i < count; ++i) fds[i].revents = 0;
    return poll(fds,count,timeout);
}

// libnx cannot detach std::thread. Keep libdatachannel's cleanup and DNS workers
// joinable until its cleanup future completes, including across a mode switch.
namespace {
std::mutex workers_mutex;
std::vector<std::thread> workers;
}
extern "C" void rf_cast_retain_thread(std::thread* worker) {
    std::lock_guard lock(workers_mutex);
    workers.push_back(std::move(*worker));
}
void JoinCastWorkers() {
    for (;;) {
        std::vector<std::thread> pending;
        {
            std::lock_guard lock(workers_mutex);
            pending.swap(workers);
        }
        if (pending.empty()) break;
        for (auto& worker : pending) if (worker.joinable()) worker.join();
    }
}
