// SPDX-License-Identifier: MIT
// Static inspection only. Never dlopen an unapproved ELF file.
#pragma once
#include "file.hpp"
#include <algorithm>
#include <array>
#include <string_view>
#include <cstring>
#include <cstdint>
#include <elf.h>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace ioql::compat {
inline constexpr std::uint64_t file_limit = 512ull * 1024 * 1024;
inline constexpr std::uint64_t proof_limit = 64ull * 1024 * 1024;
inline void check(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
struct Elf {
    ioql::File file;
    std::uint64_t size=0, prefix=0, protected_end=0;
    Elf64_Ehdr eh{};
    std::vector<Elf64_Phdr> ph;
    explicit Elf(const std::string& path):Elf(ioql::File::read_only(std::filesystem::canonical(path).string())){}
    explicit Elf(int fd):Elf(ioql::File(fcntl(fd,F_DUPFD_CLOEXEC,3))){}
    explicit Elf(ioql::File input):file(std::move(input)){
        auto st=file.status();
        check(static_cast<std::uint64_t>(st.st_size)<=file_limit,"Not a bounded regular ELF file");
        size=static_cast<std::uint64_t>(st.st_size);
        read(0,&eh,sizeof(eh));
        check(std::memcmp(eh.e_ident,ELFMAG,SELFMAG)==0&&eh.e_ident[EI_CLASS]==ELFCLASS64&&eh.e_ident[EI_DATA]==ELFDATA2LSB&&eh.e_ident[EI_VERSION]==EV_CURRENT&&eh.e_version==EV_CURRENT&&eh.e_type==ET_DYN&&eh.e_machine==EM_X86_64,"Not an x86-64 little-endian shared ELF object");
        check(eh.e_ehsize==sizeof(eh)&&eh.e_phentsize==sizeof(Elf64_Phdr)&&eh.e_phnum>0&&eh.e_phnum<1024,"Unsupported ELF program header layout");
        ph.resize(eh.e_phnum);read(eh.e_phoff,ph.data(),ph.size()*sizeof(Elf64_Phdr));
        std::uint64_t end=std::max<std::uint64_t>(sizeof(eh),eh.e_phoff+ph.size()*sizeof(Elf64_Phdr));
        bool executable=false,dynamic=false;
        for(const auto& p:ph){
            if(p.p_filesz){check(span(p.p_offset,p.p_filesz),"ELF segment exceeds file");end=std::max(end,p.p_offset+p.p_filesz);}
            if(p.p_type==PT_LOAD){check(p.p_filesz<=p.p_memsz,"Invalid PT_LOAD size");check(p.p_offset%4096==p.p_vaddr%4096,"Invalid PT_LOAD alignment");if((p.p_flags&PF_X)&&p.p_filesz)executable=true;}
            if(p.p_type==PT_DYNAMIC&&p.p_filesz)dynamic=true;
        }
        check(executable&&dynamic,"Missing executable or dynamic ELF segment");
        // Protect all bytes from byte 0 through the last program-header segment,
        // including holes, ELF headers, relocation data and trailing mapped page.
        // This is deliberately stricter than hashing only executable instructions.
        const long page=sysconf(_SC_PAGESIZE);
        check(page>=4096&&page<=65536&&(page&(page-1))==0,"Unsupported page size");
        const auto granularity=static_cast<std::uint64_t>(page);
        protected_end=((end+granularity-1)/granularity)*granularity;
        prefix=std::min(size,protected_end);
        check(prefix>0&&prefix<=size,"Invalid protected prefix");
    }
    bool span(std::uint64_t at,std::uint64_t n) const {return at<=size&&n<=size-at;}
    void read(std::uint64_t at,void* p,std::uint64_t n){
        check(span(at,n),"ELF read outside file");file.read_at(at,p,static_cast<std::size_t>(n));
    }
    std::vector<unsigned char> bytes(std::uint64_t at,std::uint64_t n){
        check(span(at,n)&&n<=file_limit,"ELF region too large");std::vector<unsigned char> b(static_cast<std::size_t>(n));if(n)read(at,b.data(),n);return b;
    }
    std::vector<std::string> exports(){
        std::vector<std::string> out;
        // A report only: section tables can be stripped and are not ABI evidence.
        if(!eh.e_shoff||!eh.e_shnum||eh.e_shentsize!=sizeof(Elf64_Shdr)||eh.e_shnum>=8192)return out;
        std::vector<Elf64_Shdr> sh(eh.e_shnum);read(eh.e_shoff,sh.data(),sh.size()*sizeof(Elf64_Shdr));
        for(const auto& s:sh){
            if(s.sh_type!=SHT_DYNSYM||s.sh_link>=sh.size()||s.sh_entsize!=sizeof(Elf64_Sym)||s.sh_size%sizeof(Elf64_Sym)||s.sh_size>16*1024*1024)continue;
            const auto& strings=sh[s.sh_link];if(strings.sh_type!=SHT_STRTAB||strings.sh_size>32*1024*1024)continue;
            auto table=bytes(strings.sh_offset,strings.sh_size);auto syms=bytes(s.sh_offset,s.sh_size);
            for(std::size_t off=0;off<syms.size();off+=sizeof(Elf64_Sym)){
                Elf64_Sym sym{};std::memcpy(&sym,syms.data()+off,sizeof(sym));
                if(sym.st_shndx==SHN_UNDEF||sym.st_name>=table.size())continue;
                const auto* p=reinterpret_cast<const char*>(table.data()+sym.st_name);const auto* end=static_cast<const char*>(std::memchr(p,0,table.size()-sym.st_name));
                if(!end||end-p>256)continue;
                out.emplace_back(p,end);
            }
        }
        std::sort(out.begin(),out.end());out.erase(std::unique(out.begin(),out.end()),out.end());return out;
    }
    // Diagnostic only: scan the same protected prefix as the original report,
    // including holes, without allocating a potentially 512 MiB image buffer.
    // Retain enough overlap for a NUL-terminated name crossing a read boundary.
    template<std::size_t N>
    std::array<bool,N> names_present(const std::array<std::string_view,N>& names){
        constexpr std::size_t chunk=65536,overlap=64;
        std::array<char,chunk+overlap> buffer;
        std::array<std::string,N> needles;
        std::array<bool,N> found{};
        for(std::size_t i=0;i<N;++i){
            check(!names[i].empty()&&names[i].size()<overlap,"Interface diagnostic name too long");
            needles[i]=names[i];needles[i].push_back('\0');
        }
        std::size_t carry=0;std::uint64_t offset=0;
        while(offset<prefix){
            const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(chunk,prefix-offset));
            read(offset,buffer.data()+carry,n);
            const std::string_view view(buffer.data(),carry+n);
            for(std::size_t i=0;i<N;++i)
                if(!found[i]&&view.find(std::string_view(needles[i]))!=std::string_view::npos)found[i]=true;
            carry=std::min(overlap,view.size());
            std::memmove(buffer.data(),buffer.data()+view.size()-carry,carry);
            offset+=n;
        }
        return found;
    }
};
inline int prefix_command(const std::string& path){Elf e(path);std::cout<<e.prefix<<' '<<e.size<<' '<<e.protected_end<<'\n';return 0;}
inline int report_command(const std::string& path,bool client){
    Elf e(path);
    std::cout<<"ELF architecture: x86-64 little-endian ET_DYN\nFile bytes: "<<e.size<<"\nProtected prefix bytes: "<<e.prefix<<"\n";
    const auto exports=e.exports();
    const std::vector<std::string> names=client?std::vector<std::string>{"CreateInterface","Steam_CreateGlobalUser","Steam_CreateSteamPipe","Steam_ConnectToGlobalUser","Steam_ReleaseUser","Steam_BReleaseSteamPipe","Steam_LogOn","Steam_LogOff","Steam_BLoggedOn","Steam_BConnected","Steam_BGetCallback","Steam_FreeLastCallback"}:std::vector<std::string>{"CreateInterface","SteamService_StartThread","SteamService_GetIPCServer","SteamService_Shutdown"};
    for(const auto& n:names)std::cout<<"Export "<<n<<": "<<(std::binary_search(exports.begin(),exports.end(),n)?"present":"not found in dynamic symbol table")<<'\n';
    if(client){
        constexpr std::array<std::string_view,10> names{{"SteamClient017","SteamClient023","CLIENTENGINE_INTERFACE_VERSION005","SteamUser018","SteamFriends015","SteamMatchMaking009","SteamMatchMakingServers002","SteamNetworking005","STEAMUGC_INTERFACE_VERSION007","STEAMUSERSTATS_INTERFACE_VERSION011"}};
        const auto found=e.names_present(names);
        for(std::size_t i=0;i<names.size();++i)std::cout<<"Interface name "<<names[i]<<": "<<(found[i]?"present":"not found")<<'\n';
    }
    std::cout<<"Static inspection only.\n";return 0;
}
}
