// SPDX-License-Identifier: MIT
// FIPS 180-4 SHA-256, streaming implementation for bounded regular files.
#pragma once
#include "file.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
namespace ioql {
class Sha256 {
    std::array<std::uint32_t,8> h_{{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
    std::array<unsigned char,64> block_{};
    std::uint64_t bytes_=0;
    std::size_t used_=0;
    static std::uint32_t ror(std::uint32_t v,unsigned n){return (v>>n)|(v<<(32-n));}
    void compress(const unsigned char* p){
        static constexpr std::uint32_t k[64]={
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
        std::uint32_t w[64]{};
        for(unsigned i=0;i<16;++i){const auto* q=p+4*i;w[i]=(std::uint32_t(q[0])<<24)|(std::uint32_t(q[1])<<16)|(std::uint32_t(q[2])<<8)|q[3];}
        for(unsigned i=16;i<64;++i){auto a=w[i-15],b=w[i-2];w[i]=w[i-16]+(ror(a,7)^ror(a,18)^(a>>3))+w[i-7]+(ror(b,17)^ror(b,19)^(b>>10));}
        auto a=h_[0],b=h_[1],c=h_[2],d=h_[3],e=h_[4],f=h_[5],g=h_[6],h=h_[7];
        for(unsigned i=0;i<64;++i){
            auto t1=h+(ror(e,6)^ror(e,11)^ror(e,25))+((e&f)^(~e&g))+k[i]+w[i];
            auto t2=(ror(a,2)^ror(a,13)^ror(a,22))+((a&b)^(a&c)^(b&c));
            h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        const std::uint32_t v[]={a,b,c,d,e,f,g,h};for(unsigned i=0;i<8;++i)h_[i]+=v[i];
    }
public:
    void update(const void* input,std::size_t size){
        const auto* p=static_cast<const unsigned char*>(input);bytes_+=size;
        if(used_&&size){auto n=std::min(size,block_.size()-used_);std::memcpy(block_.data()+used_,p,n);used_+=n;p+=n;size-=n;
            if(used_==block_.size()){compress(block_.data());used_=0;}}
        while(size>=64){compress(p);p+=64;size-=64;}
        if(size){std::memcpy(block_.data(),p,size);used_=size;}
    }
    std::string hex() const {
        auto copy=*this;const auto bits=copy.bytes_*8;
        std::array<unsigned char,128> pad{};pad[0]=0x80;
        const auto n=copy.used_<56?56-copy.used_:120-copy.used_;
        for(unsigned i=0;i<8;++i)pad[n+i]=static_cast<unsigned char>(bits>>(56-8*i));
        copy.update(pad.data(),n+8);
        static constexpr char digits[]="0123456789abcdef";
        std::string out;out.reserve(64);
        for(auto word:copy.h_)for(int shift=28;shift>=0;shift-=4)out+=digits[(word>>shift)&15];
        return out;
    }
};
inline void hash_file_region(Sha256& hash,const File& file,std::uint64_t length){
    std::array<unsigned char,65536> buf{};
    for(std::uint64_t offset=0;offset<length;){
        auto n=static_cast<std::size_t>(std::min<std::uint64_t>(buf.size(),length-offset));
        file.read_at(offset,buf.data(),n);hash.update(buf.data(),n);offset+=n;
    }
}
}
