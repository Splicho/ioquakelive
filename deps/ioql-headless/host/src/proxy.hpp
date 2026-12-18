// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
namespace ioql {
// Pure byte-buffer validation; the caller separately checks executable ranges
// and adjacent vtable entries before invoking a private method.
inline bool proxy_matches(const unsigned char* data,std::size_t size,std::uintptr_t entry,
    std::uintptr_t tag_rva,std::uint32_t tag,std::uintptr_t name_insn_rva,std::uintptr_t name_rva){
    if(!data||entry>tag_rva||tag_rva-entry>384||name_insn_rva<=tag_rva||name_insn_rva-tag_rva>=64)return false;
    const auto t=tag_rva-entry,n=name_insn_rva-entry;
    if(t>size||size-t<8||n>size||size-n<7)return false;
    const unsigned char store[]={0xc7,0x44,0x24,0x0c},lea[]={0x4c,0x8d,0x05};
    std::uint32_t found=0;std::int32_t disp=0;
    if(std::memcmp(data+t,store,sizeof store)||std::memcmp(data+n,lea,sizeof lea))return false;
    std::memcpy(&found,data+t+4,4);std::memcpy(&disp,data+n+3,4);
    if(found!=tag||name_insn_rva>static_cast<std::uintptr_t>(std::numeric_limits<std::int64_t>::max()-7))return false;
    auto next=name_insn_rva+7;
    if(disp<0){auto back=static_cast<std::uint64_t>(-static_cast<std::int64_t>(disp));return next>=back&&next-back==name_rva;}
    return next+static_cast<std::uint32_t>(disp)==name_rva;
}
}
