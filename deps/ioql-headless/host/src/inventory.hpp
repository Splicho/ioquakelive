// SPDX-License-Identifier: MIT
#pragma once
#include "proc_maps.hpp"
#include "sha256.hpp"
#include "compat_elf.hpp"
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sys/file.h>
namespace ioql::inventory {
namespace fs=std::filesystem;
inline fs::path cache_dir(){
    const char* home=getenv("HOME"),*cache=getenv("XDG_CACHE_HOME");
    fs::path h=home?home:"";
    if(!h.is_absolute()||h=="/")throw std::runtime_error("HOME must be an absolute non-root path");
    fs::path base=cache&&*cache?fs::path(cache):h/".cache";
    if(!base.is_absolute())throw std::runtime_error("XDG_CACHE_HOME must be absolute");
    return base/"ioql-headless";
}
inline void record_pid(int fd){
    auto pid=std::to_string(getpid())+"\n";
    if(ftruncate(fd,0)||pwrite(fd,pid.data(),pid.size(),0)!=static_cast<ssize_t>(pid.size()))throw std::runtime_error("Cannot record host PID");
}
inline std::set<std::string> mapped_objects(const fs::path& maps,const std::string& root,const std::string& runtime){
    std::ifstream in(maps);if(!in)throw std::runtime_error("Cannot read host mappings");
    std::set<std::string> paths;std::string line;
    while(std::getline(in,line)){
        Mapping m;if(parse_mapping(line,m)&&m.inode&&(below(m.path,root)||below(m.path,runtime)))paths.insert(m.path);
    }
    if(in.bad())throw std::runtime_error("Cannot finish reading host mappings");
    return paths;
}
// The lock is only opened read-only; no state is created by reports. The PID
// is informational, never used for signalling or authorizing a load.
inline bool live_objects(const std::string& root,const std::string& runtime,std::set<std::string>& paths){
    try{
        auto lock=File::read_only((cache_dir()/"host.lock").string());auto st=lock.status();
        if(st.st_uid!=getuid()||(st.st_mode&0777)!=0600||st.st_size<=0||st.st_size>32)return false;
        if(flock(lock.fd,LOCK_SH|LOCK_NB)==0)return false;
        if(errno!=EWOULDBLOCK)return false;
        std::string pid_text(static_cast<std::size_t>(st.st_size),'\0');lock.read_at(0,pid_text.data(),pid_text.size());
        if(pid_text.back()!='\n')return false;
        pid_text.pop_back();int pid=0;auto r=std::from_chars(pid_text.data(),pid_text.data()+pid_text.size(),pid);
        if(r.ec!=std::errc{}||r.ptr!=pid_text.data()+pid_text.size()||pid<=1)return false;
        auto proc=fs::path("/proc")/std::to_string(pid);struct stat ps{};
        if(stat(proc.c_str(),&ps)||ps.st_uid!=getuid()||fs::canonical(proc/"exe")!=fs::canonical("/proc/self/exe"))return false;
        auto observed=mapped_objects(proc/"maps",root,runtime);
        // Do not present a snapshot as active if the lock was released while reading.
        if(flock(lock.fd,LOCK_SH|LOCK_NB)==0||errno!=EWOULDBLOCK)return false;
        paths=std::move(observed);return true;
    }catch(const std::exception&){return false;}
}
inline std::string canonical_if_present(const fs::path& p){std::error_code ec;auto c=fs::canonical(p,ec);return ec?p.string():c.string();}
inline void print_objects(const std::set<std::string>& paths,const std::string& root,bool supported){
    const auto client=canonical_if_present(fs::path(root)/"steamrt64/steamclient.so"),service=canonical_if_present(fs::path(root)/"steamrt64/steamservice.so");
    for(const auto& p:paths){
        const bool target=p==client||p==service;
        std::cout<<(target?(supported?"pinned target (profile matched)":"pin target (unsupported)"):"unpinned")<<": "<<p<<'\n';
    }
}
inline int report(const std::string& root,const std::string& runtime,bool supported,const char* video_reference,bool include_candidates){
    if(!fs::path(root).is_absolute()||(!runtime.empty()&&!fs::path(runtime).is_absolute()))throw std::runtime_error("Inventory paths must be absolute");
    std::cout<<"libvideo.so current SHA-256 (unpinned): ";
    try{
        auto f=File::read_only(fs::canonical(fs::path(root)/"steamrt64/libvideo.so").string());auto st=f.status();
        if(static_cast<std::uint64_t>(st.st_size)>compat::file_limit)throw std::runtime_error("Inventory file too large");
        Sha256 h;hash_file_region(h,f,static_cast<std::uint64_t>(st.st_size));
        if(!same_file(st,f.status()))throw std::runtime_error("File changed");
        std::cout<<h.hex()<<'\n';
    }catch(const std::exception&){std::cout<<"unavailable\n";}
    std::cout<<"libvideo.so reference (informational only): "<<(video_reference?video_reference:"not recorded")<<'\n';
    std::set<std::string> paths;
    if(live_objects(root,runtime,paths)){
        std::cout<<"Observed active host file-backed mappings (snapshot; pin labels describe policy, not re-verification of memory):\n";
        print_objects(paths,root,supported);
    }else{
        std::cout<<"No readable active host mapping snapshot.\n";
        if(include_candidates){
            for(const auto& dir:{(fs::path(root)/"steamrt64").string(),runtime}){
                if(dir.empty())continue;
                std::error_code ec;
                for(fs::directory_iterator it(dir,fs::directory_options::skip_permission_denied,ec),end;it!=end&&!ec;it.increment(ec)){
                    auto name=it->path().filename().string();
                    if(name.find(".so")!=std::string::npos&&it->is_regular_file(ec))paths.insert(it->path().string());
                }
            }
            std::cout<<"Static library candidates (not live mappings or a dependency trace):\n";print_objects(paths,root,supported);
        }
    }
    return 0;
}
}
