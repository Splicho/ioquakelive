// SPDX-License-Identifier: MIT
#pragma once
#include <cstdio>
#include <cstdint>
#include <string>
#include <string_view>
namespace ioql {
struct Mapping {
    unsigned long long start=0,end=0,offset=0,inode=0;
    unsigned major=0,minor=0;
    std::string perms,path;
};
inline bool parse_mapping(const std::string& line,Mapping& m){
    int at=0;char perms[5]{};
    if(std::sscanf(line.c_str(),"%llx-%llx %4s %llx %x:%x %llu %n",&m.start,&m.end,perms,&m.offset,&m.major,&m.minor,&m.inode,&at)!=7||at<=0||m.start>=m.end)return false;
    m.perms=perms;m.path=line.substr(static_cast<std::size_t>(at));
    return m.perms.size()==4;
}
inline bool below(std::string_view path,std::string_view root){
    return !root.empty()&&root.front()=='/'&&path.size()>root.size()&&path.compare(0,root.size(),root)==0&&path[root.size()]=='/';
}
}
