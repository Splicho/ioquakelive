// SPDX-License-Identifier: MIT
#pragma once
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
namespace ioql {
struct File {
    int fd=-1;
    explicit File(int n):fd(n){if(fd<0)throw std::runtime_error("Cannot open file descriptor");}
    File(const File&)=delete;File& operator=(const File&)=delete;
    File(File&& other) noexcept:fd(std::exchange(other.fd,-1)){}
    ~File(){if(fd>=0)close(fd);}
    static File read_only(const std::string& path){
        int n=open(path.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
        if(n<0)throw std::runtime_error("Cannot open regular file: "+path);
        return File(n);
    }
    struct stat status() const {
        struct stat st{};
        if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<0)throw std::runtime_error("Not a regular file");
        return st;
    }
    void read_at(std::uint64_t offset,void* ptr,std::size_t count) const {
        auto* p=static_cast<unsigned char*>(ptr);
        while(count){
            auto n=pread(fd,p,count,static_cast<off_t>(offset));
            if(n<0&&errno==EINTR)continue;
            if(n<=0)throw std::runtime_error("Incomplete file read");
            const auto step=static_cast<std::size_t>(n);p+=step;offset+=step;count-=step;
        }
    }
};
inline bool same_file(const struct stat& a,const struct stat& b){
    return a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_size==b.st_size&&
        a.st_mtim.tv_sec==b.st_mtim.tv_sec&&a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&
        a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
}
}
