// SPDX-License-Identifier: MIT
#pragma once
#include <cerrno>
#include <csignal>
#include <initializer_list>
#include <poll.h>
#include <stdexcept>
#include <time.h>
#include <unistd.h>
namespace ioql {
// Single-threaded launcher only. Block cancellation and child-exit signals
// before inspecting state; atomically unblock them in ppoll/sigsuspend.
// No periodic wakeup, additional descriptor, or inherited blocked child mask.
class SessionSignals {
    sigset_t watched_{},old_{},wait_{};
    struct sigaction prior_child_{};
    static void child_event(int) noexcept {}
public:
    SessionSignals(){
        sigemptyset(&watched_);
        for(int s:{SIGCHLD,SIGINT,SIGTERM,SIGHUP})sigaddset(&watched_,s);
        if(sigprocmask(SIG_BLOCK,&watched_,&old_)!=0)throw std::runtime_error("Cannot block session signals");
        wait_=old_;
        for(int s:{SIGCHLD,SIGINT,SIGTERM,SIGHUP})sigdelset(&wait_,s);
        struct sigaction action{};action.sa_handler=child_event;sigemptyset(&action.sa_mask);action.sa_flags=SA_NOCLDSTOP;
        if(sigaction(SIGCHLD,&action,&prior_child_)!=0){sigprocmask(SIG_SETMASK,&old_,nullptr);throw std::runtime_error("Cannot handle child exit");}
    }
    SessionSignals(const SessionSignals&)=delete;
    SessionSignals& operator=(const SessionSignals&)=delete;
    ~SessionSignals(){sigaction(SIGCHLD,&prior_child_,nullptr);sigprocmask(SIG_SETMASK,&old_,nullptr);}
    bool cancelled() const {
        sigset_t pending{};
        if(sigpending(&pending)!=0)throw std::runtime_error("Cannot inspect pending signals");
        return sigismember(&pending,SIGINT)==1||sigismember(&pending,SIGTERM)==1||sigismember(&pending,SIGHUP)==1;
    }
    int ready(pollfd& fd,const timespec& timeout) const {return ppoll(&fd,1,&timeout,&wait_);}
    void wait_event() const {(void)sigsuspend(&wait_);}
    // SIGCHLD is blocked in this single-threaded supervisor. During shutdown,
    // wait for a child exit or the remaining deadline, not a polling tick.
    // The caller always rechecks waitid before and after this notification.
    int wait_child(const timespec& timeout) const noexcept {
        sigset_t child;sigemptyset(&child);sigaddset(&child,SIGCHLD);
        return sigtimedwait(&child,nullptr,&timeout);
    }
    // Restore the original mask before executing any child, after resetting
    // handlers in the child. Children retain their original scheduling policy.
    void restore_child() const {
        if(sigaction(SIGCHLD,&prior_child_,nullptr)!=0||sigprocmask(SIG_SETMASK,&old_,nullptr)!=0)
            throw std::runtime_error("Cannot restore child signal state");
    }
};
}
