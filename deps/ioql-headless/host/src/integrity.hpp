// SPDX-License-Identifier: MIT
#pragma once
#include "compat_elf.hpp"
#include "sha256.hpp"
#include "proc_maps.hpp"
#include <charconv>
#include <dlfcn.h>
#include <filesystem>
#include <exception>
#include <fstream>
#include <link.h>
#include <sys/sysmacros.h>
namespace ioql::integrity {
namespace fs=std::filesystem;
inline void check(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
inline File private_file(const fs::path& p,std::uint64_t cap){
    auto f=File::read_only(p.string());auto st=f.status();
    check(st.st_uid==getuid()&&(st.st_mode&0777)==0600&&static_cast<std::uint64_t>(st.st_size)<=cap,"Unsafe compatibility proof file");
    return f;
}
inline bool equivalent(const File& candidate,const fs::path& proof,const std::string& expected){
    struct stat dir{};check(lstat(proof.c_str(),&dir)==0&&S_ISDIR(dir.st_mode)&&dir.st_uid==getuid()&&(dir.st_mode&0777)==0700,"Unsafe or missing compatibility proof directory");
    auto prefix=private_file(proof/"prefix",32),tail=private_file(proof/"tail",compat::proof_limit);
    auto prefix_st=prefix.status(),tail_st=tail.status();
    std::string text(static_cast<std::size_t>(prefix_st.st_size),'\0');prefix.read_at(0,text.data(),text.size());
    if(text.empty()||text.back()!='\n')return false;
    text.pop_back();std::uint64_t old=0;auto parsed=std::from_chars(text.data(),text.data()+text.size(),old);
    if(parsed.ec!=std::errc{}||parsed.ptr!=text.data()+text.size())return false;
    compat::Elf image(candidate.fd);
    if(image.prefix!=old||std::min(old+static_cast<std::uint64_t>(tail_st.st_size),image.protected_end)!=old)return false;
    Sha256 h;hash_file_region(h,candidate,image.prefix);hash_file_region(h,tail,static_cast<std::uint64_t>(tail_st.st_size));
    return same_file(prefix_st,prefix.status())&&same_file(tail_st,tail.status())&&h.hex()==expected;
}
struct Verified {
    fs::path requested,path;
    File file;
    struct stat stamp{};
    Verified(const fs::path& p,const std::string& expected,bool allow_equivalent,const fs::path& proof)
        :requested(p),path(fs::canonical(p)),file(File::read_only(path.string())),stamp(file.status()){
        check(p.is_absolute()&&path.is_absolute(),"Steam library path must be absolute");
        const auto length=static_cast<std::uint64_t>(stamp.st_size);
        check(length<=compat::file_limit,"Steam library exceeds verification limit");
        Sha256 h;hash_file_region(h,file,length);
        if(h.hex()!=expected){
            // The shell status only permits attempting the proof. The original
            // pinned hash is independently reconstructed from this open FD.
            check(allow_equivalent&&equivalent(file,proof,expected),"In-process Steam library hash mismatch; run ioql --compat-report");
        }
        unchanged();
    }
    void unchanged() const {
        struct stat current{};
        check(fs::canonical(requested)==path&&stat(path.c_str(),&current)==0&&same_file(stamp,current)&&same_file(stamp,file.status()),"Steam library changed during verification/load");
    }
    void loaded_at(const char* name,std::uintptr_t address) const {
        unchanged();
        check(name&&*name&&fs::canonical(name)==path,"Unexpected loaded Steam library path");
        // PT_DYNAMIC is in the object's file-backed mapping (including RELRO).
        // Comparing maps dev/inode proves which inode was actually mapped, not
        // merely which file the loader's name happens to resolve to now.
        std::ifstream maps("/proc/self/maps");std::string line;
        while(std::getline(maps,line)){
            Mapping m;if(!parse_mapping(line,m)||address<m.start||address>=m.end)continue;
            check(m.inode==static_cast<unsigned long long>(stamp.st_ino)&&m.major==static_cast<unsigned>(major(stamp.st_dev))&&m.minor==static_cast<unsigned>(minor(stamp.st_dev)),"Loaded Steam library inode mismatch");
            unchanged();return;
        }
        throw std::runtime_error("Cannot identify file-backed Steam library mapping");
    }
    void loaded(const link_map* map) const {
        check(map,"Cannot identify loaded library");
        loaded_at(map->l_name,reinterpret_cast<std::uintptr_t>(map->l_ld));
    }
    void loaded(void* handle) const {
        link_map* map=nullptr;
        check(dlinfo(handle,RTLD_DI_LINKMAP,&map)==0&&map,"Cannot identify loaded library");
        loaded(map);
    }
};
struct Pair {
    Verified client,service;
    Pair(const fs::path& root,const std::string& client_hash,const std::string& service_hash,bool equivalent_ok,const fs::path& proof)
        :client(root/"steamrt64/steamclient.so",client_hash,equivalent_ok,proof/"client"),
         service(root/"steamrt64/steamservice.so",service_hash,equivalent_ok,proof/"service"){}
    void unchanged() const {client.unchanged();service.unchanged();}
    const Verified* named(const char* raw) const {
        if(!raw||!*raw)return nullptr;
        const fs::path name=raw;
        if(name.filename()=="steamclient.so"||name==client.path)return &client;
        if(name.filename()=="steamservice.so"||name==service.path)return &service;
        return nullptr;
    }
    void loaded(void* handle,const Verified& target) const {
        target.loaded(handle);unchanged();
        // In the base namespace, dl_iterate_phdr serializes iteration against
        // concurrent loader activity (the service may have started threads).
        Lmid_t ns=-1;check(dlinfo(handle,RTLD_DI_LMID,&ns)==0,"Cannot identify loaded namespace");
        if(ns==LM_ID_BASE){
            struct Query{const Pair& pair;std::exception_ptr error;};Query q{*this,{}};
            dl_iterate_phdr([](dl_phdr_info* info,size_t,void* data){
                auto& query=*static_cast<Query*>(data);
                try{
                    if(auto lib=query.pair.named(info->dlpi_name)){
                        for(unsigned i=0;i<info->dlpi_phnum;++i)if(info->dlpi_phdr[i].p_type==PT_DYNAMIC){
                            lib->loaded_at(info->dlpi_name,info->dlpi_addr+info->dlpi_phdr[i].p_vaddr);return 0;
                        }
                        throw std::runtime_error("Missing loaded PT_DYNAMIC segment");
                    }
                    return 0;
                }catch(...){query.error=std::current_exception();return 1;}
            },&q);
            if(q.error)std::rethrow_exception(q.error);
        }else{
            // Only the separate-namespace loader diagnostic uses this branch,
            // before making any explicit call into the new namespace.
            link_map* map=nullptr;check(dlinfo(handle,RTLD_DI_LINKMAP,&map)==0&&map,"Cannot identify loaded namespace");
            while(map->l_prev)map=map->l_prev;
            for(;map;map=map->l_next)if(auto lib=named(map->l_name))lib->loaded(map);
        }
    }
};
}
