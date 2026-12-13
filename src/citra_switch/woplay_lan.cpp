// SPDX-License-Identifier: GPL-3.0-or-later

#include "citra_switch/woplay_lan.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#define u128 HorizonU128
#define Result HorizonResult
#define Service HorizonService
#include <switch.h>
#undef Service
#undef Result
#undef u128

#include "core/core.h"
#include "core/hle/service/cfg/cfg.h"
#include "native_game.h"
#include "network/network.h"
#include "network/verify_user.h"
#include "tico_glass.h"

// The libnx vectored datagram calls use SendMMsg and RecvMMsg. A single ENet
// packet fits in one datagram, so use the older BSD calls supported by Eden too.
namespace {
constexpr size_t EnetMaxMtu = 4096;
}

extern "C" ssize_t __wrap_sendmsg(int socket, const msghdr* message, int flags) {
    std::array<unsigned char, EnetMaxMtu> packet;
    size_t length = 0;
    for (int i = 0; i < message->msg_iovlen; ++i) {
        const auto& buffer = message->msg_iov[i];
        if (buffer.iov_len > packet.size() - length) {
            errno = EMSGSIZE;
            return -1;
        }
        if (buffer.iov_len) std::memcpy(packet.data() + length, buffer.iov_base, buffer.iov_len);
        length += buffer.iov_len;
    }
    return sendto(socket, packet.data(), length, flags & ~MSG_NOSIGNAL,
                  static_cast<const sockaddr*>(message->msg_name), message->msg_namelen);
}

extern "C" ssize_t __wrap_recvmsg(int socket, msghdr* message, int flags) {
    // ENet receives into one buffer. The extra byte lets it reject oversized UDP packets.
    if (message->msg_iovlen != 1) {
        errno = EINVAL;
        return -1;
    }
    std::array<unsigned char, EnetMaxMtu + 1> packet;
    const auto& buffer = message->msg_iov[0];
    const auto limit = std::min(buffer.iov_len, EnetMaxMtu);
    const auto received = recvfrom(socket, packet.data(), limit + 1, flags & ~MSG_NOSIGNAL,
                                   static_cast<sockaddr*>(message->msg_name), &message->msg_namelen);
    if (received < 0) return received;
    const auto copied = std::min(static_cast<size_t>(received), limit);
    if (copied) std::memcpy(buffer.iov_base, packet.data(), copied);
    message->msg_flags = static_cast<size_t>(received) > limit ? MSG_TRUNC : 0;
    message->msg_controllen = 0;
    return copied;
}

namespace SwitchFrontend {
namespace {
bool initialized{};
std::thread connection;
std::atomic<bool> connecting{};
std::string address, local_address, message;
std::mutex message_mutex;
Network::RoomMember::CallbackHandle<Network::RoomMember::Error> error_callback;

void SetMessage(std::string text) {
    std::lock_guard lock{message_mutex};
    message = std::move(text);
}

void LeaveRoom() {
    if (connection.joinable()) connection.join();
    if (const auto member = Network::GetRoomMember().lock(); member && member->IsConnected())
        member->Leave();
    if (const auto room = Network::GetRoom().lock(); room && room->GetState() == Network::Room::State::Open)
        room->Destroy();
}

std::string EditAddress() {
    SwkbdConfig keyboard{};
    if (swkbdCreate(&keyboard, 0) != 0) return {};
    swkbdConfigMakePresetDefault(&keyboard);
    swkbdConfigSetHeaderText(&keyboard, "房主 IPv4 地址");
    swkbdConfigSetInitialText(&keyboard, address.c_str());
    swkbdConfigSetStringLenMax(&keyboard, 15);
    char text[16]{};
    const auto result = swkbdShow(&keyboard, text, sizeof(text));
    swkbdClose(&keyboard);
    return result == 0 ? text : std::string{};
}
} // namespace

void InitWoPlayNetwork() {
    initialized = Network::Init();
    if (!initialized) return;
    in_addr ip{static_cast<in_addr_t>(gethostid())};
    char text[INET_ADDRSTRLEN]{};
    if (ip.s_addr != 0 && ip.s_addr != INADDR_NONE && inet_ntop(AF_INET, &ip, text, sizeof(text)))
        local_address = text;
    error_callback = Network::GetRoomMember().lock()->BindOnError([](const auto& error) {
        SetMessage(error == Network::RoomMember::Error::CouldNotConnect ? "无法连接到房间"
                                                                        : Network::GetErrorStr(error));
    });
}

void ShutdownWoPlayNetwork() {
    if (!initialized) return;
    LeaveRoom();
    Network::GetRoomMember().lock()->Unbind(error_callback);
    Network::Shutdown();
    initialized = false;
}

void PrepareWoPlayRoom(WoPauseFrame& frame) {
    const auto member = Network::GetRoomMember().lock();
    const auto room = Network::GetRoom().lock();
    const auto state = member ? member->GetState() : Network::RoomMember::State::Uninitialized;
    const bool active = connecting || (member && member->IsConnected()) ||
                        (room && room->GetState() == Network::Room::State::Open);
    static std::string status;
    {
        std::lock_guard lock{message_mutex};
        status = message;
    }
    if (status.empty()) {
        if (!initialized) status = "网络初始化失败";
        else if (connecting || state == Network::RoomMember::State::Joining) status = "正在连接";
        else if (member && member->IsConnected()) status = "已连接";
        else status = "未连接";
    }
    static std::array<WoDetailRow, 5> rows;
    rows = {{{"创建房间", local_address.c_str(), active || !initialized, 0},
             {"房主 IPv4 地址", address.c_str(), active || !initialized, 0},
             {"加入房间", "", active || address.empty() || !initialized, 0},
             {"离开房间", "", !active || connecting, 0},
             {"连接状态", status.c_str(), 1, 0}}};
    frame.detailPage = 31;
    frame.detailTitle = "3DS 局域网联机";
    frame.rows = rows.data();
    frame.rowCount = rows.size();
}

void ActivateWoPlayRoom(Core::System& system, int row) {
    if (!initialized || connecting) return;
    if (row == 1) {
        const auto text = EditAddress();
        if (text.empty()) return;
        in_addr ip{};
        if (inet_pton(AF_INET, text.c_str(), &ip) == 1) {
            address = text;
            SetMessage("");
        } else {
            SetMessage("请输入有效的 IPv4 地址");
        }
    } else if (row == 3) {
        LeaveRoom();
        SetMessage("");
    } else if (row == 0 || (row == 2 && !address.empty())) {
        auto member = Network::GetRoomMember().lock();
        const auto room = Network::GetRoom().lock();
        if (member->IsConnected() || room->GetState() == Network::Room::State::Open) return;
        if (connection.joinable()) connection.join();
        const auto identity = Service::CFG::GetConsoleIdHash(system);
        const auto nick = "WoPlay-" + identity.substr(0, 8);
        if (row == 0 && !room->Create(wo_title(), "", "", Network::DefaultRoomPort, "", 8, "",
                                      wo_title(), 0, std::make_unique<Network::VerifyUser::NullBackend>())) {
            SetMessage("无法创建房间");
            return;
        }
        SetMessage("");
        connecting = true;
        connection = std::thread([member = std::move(member), room, nick, identity, hosting = row == 0,
                                  host = row == 0 ? std::string("127.0.0.1") : address] {
            member->Join(nick, identity, host.c_str());
            if (hosting && !member->IsConnected()) room->Destroy();
            connecting = false;
        });
    }
}
} // namespace SwitchFrontend
