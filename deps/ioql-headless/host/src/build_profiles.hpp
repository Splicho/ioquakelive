// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string_view>
namespace ioql {
struct ProxyAnchor { unsigned slot; std::uintptr_t tag_rva; std::uint32_t tag; std::uintptr_t name_insn_rva; std::uintptr_t name_rva; };
struct Profile {
    const char* id; const char* client_sha256; const char* service_sha256;
    std::uintptr_t legacy_logon; unsigned engine_user_slot;
    ProxyAnchor cached_has, cached_select;
    std::uintptr_t service_start, service_get, service_shutdown;
    const char* libvideo_sha256; // Optional inventory only; never a trust anchor.
};
// Linux x86-64 only. Do not add a new profile without static ABI evidence and live validation.
inline constexpr Profile profiles[]={{
    "linux-x64-validated-20261204",
    "dab8df0daa27ffa6594ef5d6bc8cf707f37990220628f1f249fb30f4d88ade91",
    "a6cb3ed91b1ac5907e45229bdefe63d4349ac37e2f0eb0f9f13764fb8cc18b70",
    0x11a3040,8,{49,0x146eaac,0x56b2000b,0x146eaca,0xbfa690},
    {50,0x149f756,0x90c3d368,0x149f774,0xbfa640},
    0x2d0b90,0x2d0b80,0x2d0b60,
    nullptr // TODO: maintainer supplies the observed libvideo.so digest.
}};
inline const Profile* find_hashes(std::string_view client,std::string_view service){
    for(const auto& p:profiles)if(client==p.client_sha256&&service==p.service_sha256)return &p;
    return nullptr;
}
inline const Profile* find_profile(std::string_view id){for(const auto& p:profiles)if(id==p.id)return &p;return nullptr;}
}
