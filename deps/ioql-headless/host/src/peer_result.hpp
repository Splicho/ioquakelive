// SPDX-License-Identifier: MIT
#pragma once
#include <cerrno>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
extern char** environ;
namespace peer_result {
struct FD {
    int value=-1;
    explicit FD(int n=-1):value(n){}
    FD(const FD&)=delete; FD& operator=(const FD&)=delete;
    ~FD(){reset();}
    void reset(){if(value>=0){close(value);value=-1;}}
};
inline void check(int result,const char* action){if(result)throw std::runtime_error(std::string(action)+": "+std::strerror(result));}
// The descriptor is passed only to our own exec'd test peer; no account data is sent.
inline int report(int fd,int result){
    const char value=result==0?'P':'F';
    ssize_t n;do{n=write(fd,&value,1);}while(n<0&&errno==EINTR);
    close(fd);return n==1?result:1;
}
struct Result {bool passed=false;bool reaped=false;int wait_error=0;int status=0;std::string detail;};
template<class Pump,class Stop>
Result run(const char* mode,std::chrono::milliseconds timeout,Pump pump,Stop stopped){
    int ends[2];if(pipe2(ends,O_CLOEXEC|O_NONBLOCK))throw std::runtime_error("Cannot create peer completion pipe");
    FD input(ends[0]),output(ends[1]);
    posix_spawn_file_actions_t actions;check(posix_spawn_file_actions_init(&actions),"spawn actions");
    struct ActionGuard{posix_spawn_file_actions_t* a;~ActionGuard(){posix_spawn_file_actions_destroy(a);}} guard{&actions};
    // A same-fd dup2 spawn action clears CLOEXEC under POSIX/glibc.
    check(posix_spawn_file_actions_adddup2(&actions,output.value,output.value),"inherit completion descriptor");
    check(posix_spawn_file_actions_addclose(&actions,input.value),"close child read descriptor");
    std::string number=std::to_string(output.value);char name[]="ioql-native-host";
    char* argv[]={name,const_cast<char*>(mode),number.data(),nullptr};pid_t child=-1;
    check(posix_spawn(&child,"/proc/self/exe",&actions,nullptr,argv,environ),"spawn peer");
    output.reset();
    // A pidfd allows bounded cleanup without signalling a recycled PID.
    FD pidfd;
#ifdef SYS_pidfd_open
    pidfd.value=static_cast<int>(syscall(SYS_pidfd_open,child,0));
#endif
    Result result;bool eof=false,finished=false,have_pass=false,have_fail=false,invalid=false;
    auto until=std::chrono::steady_clock::now()+timeout;
    while(!stopped()&&std::chrono::steady_clock::now()<until){
        char bytes[32];for(;;){ssize_t n=read(input.value,bytes,sizeof bytes);
            if(n>0){for(ssize_t i=0;i<n;++i){if(have_pass||have_fail)invalid=true;if(bytes[i]=='P')have_pass=true;else if(bytes[i]=='F')have_fail=true;else invalid=true;}continue;}
            if(n==0)eof=true;else if(errno==EINTR)continue;else if(errno!=EAGAIN&&errno!=EWOULDBLOCK)invalid=true;break;
        }
        if(!finished){int status=0;auto r=waitpid(child,&status,WNOHANG);
            if(r==child){finished=true;result.reaped=true;result.status=status;}
            else if(r<0&&errno!=EINTR){result.wait_error=errno;finished=true;}}
        // A library-owned SIGCHLD handler can reap the child. Require the explicit
        // post-cleanup result AND EOF; never infer a pass solely from ECHILD.
        if(eof&&finished){
            if(invalid||!have_pass||have_fail){result.detail="Peer did not send a successful completion record";return result;}
            if(result.reaped&&(!WIFEXITED(result.status)||WEXITSTATUS(result.status)!=0)){result.detail="Peer exited abnormally after reporting";return result;}
            if(!result.reaped&&result.wait_error!=ECHILD){result.detail="Unable to establish peer completion";return result;}
            result.passed=true;result.detail=result.reaped?"Completion record and zero exit status":"Post-cleanup completion record received; exit status unavailable (ECHILD)";return result;
        }
        if(invalid){result.detail="Invalid completion record";break;}
        pump();
        // The 50 ms maximum callback interval is unchanged. Completion pipe
        // activity (or a waitable pidfd) can end the startup wait sooner.
        // Ignore EOF/reaped descriptors to avoid polling permanent HUP events.
        pollfd events[]={{eof?-1:input.value,POLLIN,0},
                         {finished?-1:pidfd.value,POLLIN,0}};
        const auto remaining=until-std::chrono::steady_clock::now();
        if(remaining<=std::chrono::steady_clock::duration::zero())continue;
        const auto ms=std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
        const int timeout_ms=static_cast<int>(ms<50?ms:50);
        if(poll(events,2,timeout_ms)<0&&errno!=EINTR){result.detail="Peer completion poll failed";break;}
    }
    if(result.detail.empty())result.detail=stopped()?"Peer test cancelled":"Peer completion deadline expired";
    // Do not kill a numeric PID: Valve may have reaped it already.
#ifdef SYS_pidfd_send_signal
    if(pidfd.value>=0&&!finished){int status=0;auto r=waitpid(child,&status,WNOHANG);if(r==0)syscall(SYS_pidfd_send_signal,pidfd.value,SIGKILL,nullptr,0);else if(r==child||(r<0&&errno==ECHILD))finished=true;}
#endif
    auto cleanup_until=std::chrono::steady_clock::now()+std::chrono::seconds(1);
    while(!finished&&std::chrono::steady_clock::now()<cleanup_until){int status=0;auto r=waitpid(child,&status,WNOHANG);if(r==child|| (r<0&&errno==ECHILD))break;std::this_thread::sleep_for(std::chrono::milliseconds(20));}
    return result;
}
}
