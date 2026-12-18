// SPDX-License-Identifier: MIT
#pragma once
#include <sched.h>
#include <cctype>
#include <string>
#include <stdexcept>
namespace ioql {
using std::string;
// Empty affinity leaves the inherited CPU mask untouched. Explicit masks use
// Linux CPU-list syntax, with bounds checked before touching scheduling state.
inline cpu_set_t cpu_mask(const string& s) {
    cpu_set_t mask; CPU_ZERO(&mask);
    if (s.empty()) return mask;
    if (s.size()>128) throw std::runtime_error("CPU list too long");
    size_t i=0;
    auto number=[&]() {
        if(i==s.size() || !std::isdigit(static_cast<unsigned char>(s[i])))
            throw std::runtime_error("Invalid CPU list (e.g. 3 or 1-3)");
        unsigned n=0;
        while(i<s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
            n=n*10+static_cast<unsigned>(s[i++]-'0');
            if(n>=CPU_SETSIZE) throw std::runtime_error("CPU index out of range");
        }
        return n;
    };
    while(i<s.size()) {
        unsigned a=number(),b=a;
        if(i<s.size() && s[i]=='-') {++i;b=number();}
        if(b<a) throw std::runtime_error("Reversed CPU range");
        for(unsigned c=a;c<=b;++c) CPU_SET(c,&mask);
        if(i==s.size()) break;
        if(s[i++]!=',' || i==s.size()) throw std::runtime_error("Invalid CPU list");
    }
    return mask;
}
inline int parse_nice(const string& s) {
    if(s.empty() || s.size()>3) throw std::runtime_error("Niceness must be -20 to 19");
    size_t off=0;
    int n=0;
    try {n=std::stoi(s,&off);} catch(...) {throw std::runtime_error("Niceness must be -20 to 19");}
    if(off!=s.size() || n< -20 || n>19 || s.find_first_of(" \t\r\n")!=string::npos)
        throw std::runtime_error("Niceness must be -20 to 19");
    return n;
}
}
