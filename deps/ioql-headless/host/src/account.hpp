// SPDX-License-Identifier: MIT
#pragma once
#include "file.hpp"
#include <charconv>
#include <cstdint>
#include <set>
#include <string_view>
namespace ioql {
inline bool individual(std::uint64_t id){return (id>>56)==1 && ((id>>52)&15)==1 && ((id>>32)&0xfffff)==1 && (id&0xffffffffu)!=0;}
inline std::uint64_t parse_id(std::string_view v){
    if(v.size()!=17)return 0;
    for(char c:v)if(c<'0'||c>'9')return 0;
    std::uint64_t id=0;auto r=std::from_chars(v.data(),v.data()+v.size(),id);
    return r.ec==std::errc{}&&r.ptr==v.data()+v.size()&&individual(id)?id:0;
}
inline constexpr std::size_t cached_ids_limit=1024*1024;
inline bool space(char c){return c==' '||c=='\t'||c=='\r'||c=='\v'||c=='\f';}
inline std::string_view trim(std::string_view s){
    while(!s.empty()&&space(s.front()))s.remove_prefix(1);
    while(!s.empty()&&space(s.back()))s.remove_suffix(1);
    return s;
}
// Steam uses both a standalone quoted key and a key followed by an opening brace.
inline std::set<std::uint64_t> parse_cached_ids(std::string_view text){
    std::set<std::uint64_t> ids;
    if(text.size()>cached_ids_limit)return ids;
    while(!text.empty()){
        auto n=text.find('\n');auto line=trim(text.substr(0,n));
        if(line.size()>=19&&line[0]=='"'&&line[18]=='"'){
            auto rest=trim(line.substr(19));
            if(rest.empty()||rest=="{")if(auto id=parse_id(line.substr(1,17)))ids.insert(id);
        }
        if(n==std::string_view::npos)break;
        text.remove_prefix(n+1);
    }
    return ids;
}
inline std::set<std::uint64_t> cached_ids_from_file(const std::string& path){
    try{
        auto f=File::read_only(path);auto st=f.status();
        if(static_cast<std::uint64_t>(st.st_size)>cached_ids_limit)return {};
        std::string text(static_cast<std::size_t>(st.st_size),'\0');f.read_at(0,text.data(),text.size());
        if(!same_file(st,f.status()))return {};
        return parse_cached_ids(text);
    }catch(const std::exception&){return {};}
}
}
