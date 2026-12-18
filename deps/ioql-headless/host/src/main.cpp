// SPDX-License-Identifier: MIT
// Linux x86-64 client host.
#include <algorithm>
#include "peer_result.hpp"
#include "build_profiles.hpp"
#include "compat_elf.hpp"
#include "integrity.hpp"
#include "inventory.hpp"
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <link.h>
#include "account.hpp"
#include "proxy.hpp"
#include <set>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <thread>
#include <unistd.h>
namespace fs = std::filesystem;
using namespace std::chrono;
extern char **environ;
static volatile sig_atomic_t stopped=0;
static void signal_stop(int){stopped=1;}
static void require(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
static const char* yes(bool b){return b?"PASS":"FAIL";}
static std::string env(const char* k){auto p=getenv(k);return p?p:"";}
static const ioql::Profile& profile(){auto p=ioql::find_profile(env("IOQL_BUILD_PROFILE"));require(p,"Unknown build profile; use run.sh");return *p;}
// Construct once per process (including the independently exec'd peer).
// Keep open descriptors through all library loads and post-load identity
// checks. No digest supplied by the environment is an authority.
static ioql::integrity::Pair verified_libraries(){
    const auto root=fs::path(env("IOQL_STEAM_ROOT"));const auto home=fs::path(env("HOME"));
    auto data=fs::path(env("XDG_DATA_HOME"));if(data.empty())data=home/".local/share";
    require(root.is_absolute()&&home.is_absolute()&&home!="/"&&data.is_absolute(),"Steam root, HOME and XDG_DATA_HOME must be absolute");
    const auto& p=profile();
    return ioql::integrity::Pair(root,p.client_sha256,p.service_sha256,env("IOQL_MATCH_KIND")=="equivalent",data/"ioql-headless/compatibility-v1"/p.id);
}
using ioql::individual;
using ioql::parse_id;
// Read cached account IDs from a bounded, regular file only.
static std::set<std::uint64_t> cached_ids(){
    return ioql::cached_ids_from_file((fs::path(env("IOQL_STEAM_ROOT"))/"config/loginusers.vdf").string());
}
static std::uint64_t choose_id(){
    auto ids=cached_ids();
    if(ids.size()==1){
        std::cout<<"Use cached Steam account? [y/N] "<<std::flush;
        std::string answer;std::getline(std::cin,answer);require(answer=="y"||answer=="Y","Cancelled");return *ids.begin();
    }
    std::cout<<"SteamID64: "<<std::flush;
    std::string v;std::getline(std::cin,v);auto id=parse_id(v);require(id!=0,"Invalid individual SteamID64");return id;
}
static std::string ask_account(bool prompt=true){
    if(prompt)std::cout<<"Steam login name: "<<std::flush;
    std::string name;std::getline(std::cin,name);
    require(!name.empty()&&name.size()<=64&&std::all_of(name.begin(),name.end(),[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'||c=='@';}),"Invalid account name");
    return name;
}
static bool other_client(){
    std::error_code ec;
    for(fs::directory_iterator it("/proc",fs::directory_options::skip_permission_denied,ec),end;it!=end&&!ec;it.increment(ec)){
        auto p=it->path();auto n=p.filename().string();if(n.empty()||!std::all_of(n.begin(),n.end(),[](char c){return c>='0'&&c<='9';}))continue;
        struct stat st{};if(stat(p.c_str(),&st)||st.st_uid!=getuid())continue;
        std::ifstream f(p/"comm");std::string s;std::getline(f,s);
        if(s=="steam"||s=="steamwebhelper"||s=="steamservice"||s=="bootstrap"||s=="ioql-session")return true;
    }
    require(!ec,"Unable to inspect local process list");return false;
}
struct Lock{
    int fd=-1;
    Lock(){auto p=ioql::inventory::cache_dir();fs::create_directories(p);struct stat s{};
        require(lstat(p.c_str(),&s)==0&&S_ISDIR(s.st_mode)&&s.st_uid==getuid(),"Unsafe lock directory");require(chmod(p.c_str(),0700)==0,"Cannot secure lock directory");
        fd=open((p/"host.lock").c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);require(fd>=0,"Cannot open lock");
        if(fstat(fd,&s)||!S_ISREG(s.st_mode)||s.st_uid!=getuid()||fchmod(fd,0600)!=0||flock(fd,LOCK_EX|LOCK_NB)){close(fd);fd=-1;throw std::runtime_error("Another host is running or lock is unsafe");}
        try{ioql::inventory::record_pid(fd);}catch(...){close(fd);fd=-1;throw;}
    }
    ~Lock(){if(fd>=0)close(fd);}
};
// Signatures of Valve's exported legacy C ABI, as documented in SteamRE/open-steamworks.
struct Callback{int user;int id;void* payload;int size;};
// Read-only executable segment checks; use module-relative addresses only.
struct SegmentQuery { std::uintptr_t base, start; size_t size; bool found=false; };
static int locate_exec(dl_phdr_info* info,size_t,void* opaque){
    auto& q=*static_cast<SegmentQuery*>(opaque);
    if(static_cast<std::uintptr_t>(info->dlpi_addr)!=q.base)return 0;
    for(unsigned i=0;i<info->dlpi_phnum;++i){const auto& h=info->dlpi_phdr[i];
        if(h.p_type!=PT_LOAD || (h.p_flags&(PF_R|PF_X))!=(PF_R|PF_X))continue;
        const auto start=q.base+h.p_vaddr;
        if(q.start>=start && q.start-start<=h.p_memsz && q.size<=h.p_memsz-(q.start-start)){q.found=true;return 1;}
    }
    return 0;
}
static bool executable_range(void* base,std::uintptr_t address,size_t size){
    SegmentQuery q{reinterpret_cast<std::uintptr_t>(base),address,size};dl_iterate_phdr(locate_exec,&q);return q.found;
}
static bool readable_span(const void* pointer,size_t size){
    const auto address=reinterpret_cast<std::uintptr_t>(pointer);
    if(!address||!size)return false;
    std::ifstream maps("/proc/self/maps");std::string line;
    while(std::getline(maps,line)){
        unsigned long long start=0,end=0;char flags[5]{};
        if(std::sscanf(line.c_str(),"%llx-%llx %4s",&start,&end,flags)!=3||flags[0]!='r')continue;
        if(address>=start&&address<end&&size<=end-address)return true;
    }
    return false;
}
struct Api{
    void* lib=nullptr;void* base=nullptr;
    void*(*factory)(const char*,int*)=nullptr;
    int(*create_global)(int*)=nullptr;int(*create_pipe)()=nullptr;int(*connect_global)(int)=nullptr;
    void(*release_user)(int,int)=nullptr;bool(*release_pipe)(int)=nullptr;
    void(*logon)(int,int,std::uint64_t)=nullptr;void(*logoff)(int,int)=nullptr;
    bool(*logged)(int,int)=nullptr;bool(*connected)(int,int)=nullptr;
    bool(*get_callback)(int,Callback*,int*)=nullptr;void(*free_callback)(int)=nullptr;
    template<class T>T get(const char* name){auto v=dlsym(lib,name);if(!v)throw std::runtime_error(std::string("Missing export: ")+name);return reinterpret_cast<T>(v);}
    explicit Api(const ioql::integrity::Pair& verified){verified.unchanged();lib=dlopen(verified.client.path.c_str(),RTLD_NOW|RTLD_LOCAL);if(!lib)throw std::runtime_error(dlerror());
        verified.loaded(lib,verified.client);
        factory=get<decltype(factory)>("CreateInterface");Dl_info info{};require(dladdr(reinterpret_cast<void*>(factory),&info)!=0,"Cannot identify client module");base=info.dli_fbase;
        create_global=get<decltype(create_global)>("Steam_CreateGlobalUser");create_pipe=get<decltype(create_pipe)>("Steam_CreateSteamPipe");connect_global=get<decltype(connect_global)>("Steam_ConnectToGlobalUser");release_user=get<decltype(release_user)>("Steam_ReleaseUser");release_pipe=get<decltype(release_pipe)>("Steam_BReleaseSteamPipe");logon=get<decltype(logon)>("Steam_LogOn");logoff=get<decltype(logoff)>("Steam_LogOff");logged=get<decltype(logged)>("Steam_BLoggedOn");connected=get<decltype(connected)>("Steam_BConnected");get_callback=get<decltype(get_callback)>("Steam_BGetCallback");free_callback=get<decltype(free_callback)>("Steam_FreeLastCallback");
    }
    // Reject method pointers outside Valve's executable mappings; private callers need additional evidence checks.
    template<class T>T method(void* obj,unsigned slot){require(readable_span(obj,sizeof(void*)),"Missing or unreadable Steamworks interface");void** table=nullptr;std::memcpy(&table,obj,sizeof table);require(slot<512&&readable_span(table,(slot+1)*sizeof(void*)),"Unreadable method table");void* entry=nullptr;std::memcpy(&entry,table+slot,sizeof entry);Dl_info i{};require(entry&&dladdr(entry,&i)&&i.dli_fbase==base&&executable_range(base,reinterpret_cast<std::uintptr_t>(entry),1),"Unexpected interface method module");return reinterpret_cast<T>(entry);}
    void* interface(const char* version){int rc=-1;auto p=factory(version,&rc);return rc==0?p:nullptr;}
    void* user_interface(void* client,unsigned slot,int user,int pipe,const char* version){return method<void*(*)(void*,int,int,const char*)>(client,slot)(client,user,pipe,version);}
    void pump(int pipe){for(int n=0;n<64;++n){Callback cb{};int call=0;if(!get_callback(pipe,&cb,&call))break;const int id=cb.id;free_callback(pipe);if(id==101||id==102||id==103||id==117||id==125)std::cout<<"Valve callback: "<<id<<'\n';}}
};
// Verify private IPC proxy methods against the selected profile.
static void check_proxy(Api& a,void* obj,unsigned slot,std::uintptr_t tag_rva,
                        std::uint32_t tag,std::uintptr_t name_insn_rva,std::uintptr_t name_rva){
    auto f=a.method<void(*)()>(obj,slot);
    auto entry=reinterpret_cast<std::uintptr_t>(f), base=reinterpret_cast<std::uintptr_t>(a.base);
    require(entry>=base,"Invalid method address");auto rva=entry-base;
    require(rva<=tag_rva&&tag_rva-rva<=384&&name_insn_rva>tag_rva&&name_insn_rva-tag_rva<64,"Private method entry does not match the reported proxy; no call made");
    require(executable_range(a.base,entry,static_cast<size_t>(name_insn_rva+7-rva)),"Reported method range is not executable");
    require(ioql::proxy_matches(reinterpret_cast<const unsigned char*>(entry),
        static_cast<size_t>(name_insn_rva+7-rva),rva,tag_rva,tag,name_insn_rva,name_rva),
        "Unexpected proxy instruction, method identifier or name reference");
    // Check immediately adjacent entries do not start within this stub prefix.
    for(unsigned other: {slot-1,slot+1}){
        auto p=reinterpret_cast<std::uintptr_t>(a.method<void(*)()>(obj,other));
        require(!(p>=entry&&p<=base+name_insn_rva),"Ambiguous proxy method boundary");
    }
}
struct CachedLogin{
    Api& a;void* object=nullptr;
    CachedLogin(Api& api,int user,int pipe):a(api){
        auto engine=a.interface("CLIENTENGINE_INTERFACE_VERSION005");
        require(engine,"ClientEngine005 missing");
        // The observed Steam_LogOn export calls the client-engine getter at
        // byte offset 0x40 with the same user and pipe arguments. Compare the
        // actual export prefix to the observed calling sequence before using it.
        auto log=reinterpret_cast<const unsigned char*>(a.logon);
        const unsigned char prefix[]={0x41,0x54,0x41,0x89,0xf4,0x55,0x48,0x89,0xd5,0x53,0x89,0xfb};
        const unsigned char tail[]={0x89,0xde,0x44,0x89,0xe2,0x48,0x89,0xc7,0x48,0x8b,0x00,0xff,0x50,0x40};
        require(reinterpret_cast<std::uintptr_t>(log)-reinterpret_cast<std::uintptr_t>(a.base)==profile().legacy_logon && executable_range(a.base,reinterpret_cast<std::uintptr_t>(log),32),"Legacy export layout mismatch");
        require(std::memcmp(log,prefix,sizeof prefix)==0&&log[12]==0xe8&&std::memcmp(log+17,tail,sizeof tail)==0,"Engine getter evidence mismatch");
        object=a.method<void*(*)(void*,int,int)>(engine,profile().engine_user_slot)(engine,user,pipe);
        require(object,"Client user interface unavailable");
        for(const auto& anchor:{profile().cached_has,profile().cached_select})
            check_proxy(a,object,anchor.slot,anchor.tag_rva,anchor.tag,anchor.name_insn_rva,anchor.name_rva);
    }
    bool has(const std::string& name){return a.method<bool(*)(void*,const char*)>(object,profile().cached_has.slot)(object,name.c_str());}
    bool select(const std::string& name){return a.method<bool(*)(void*,const char*,bool)>(object,profile().cached_select.slot)(object,name.c_str(),false);}
};
struct Context{
    Api& a;int pipe=0,user=0;bool owner=false,attempted=false;
    Context(Api& api,bool global):a(api),owner(global){if(global)user=a.create_global(&pipe);else{pipe=a.create_pipe();if(pipe)user=a.connect_global(pipe);}if(!pipe||!user){if(pipe)a.release_pipe(pipe);throw std::runtime_error("Unable to create/connect Steam user and pipe");}}
    bool close(){
        if(!pipe)return true;
        bool logged_off=true;
        if(owner&&attempted){a.logoff(user,pipe);auto until=steady_clock::now()+seconds(2);while(steady_clock::now()<until){a.pump(pipe);if(!a.logged(user,pipe))break;std::this_thread::sleep_for(milliseconds(100));}logged_off=!a.logged(user,pipe);}
        a.release_user(pipe,user);bool released=a.release_pipe(pipe);
        pipe=0;user=0;
        if(owner)std::cout<<"Host logoff: "<<yes(logged_off)<<'\n'<<"Host pipe released: "<<yes(released)<<'\n';
        else if(!released)std::cerr<<"Peer pipe release failed\n";
        return logged_off&&released;
    }
    ~Context(){if(pipe)(void)close();}
    bool online(){return a.logged(user,pipe)&&a.connected(user,pipe);}
};
static std::uint64_t identity(Api& a,void* client,Context& c){auto u=a.user_interface(client,5,c.user,c.pipe,"SteamUser018");require(u!=nullptr,"SteamUser018 unavailable");require(a.method<bool(*)(void*)>(u,1)(u),"SteamUser018 reports offline");return a.method<std::uint64_t(*)(void*)>(u,2)(u);}
static bool licensed(Api& a,void* client,Context& c){auto apps=a.user_interface(client,15,c.user,c.pipe,"STEAMAPPS_INTERFACE_VERSION008");require(apps!=nullptr,"SteamApps008 unavailable");return a.method<bool(*)(void*,std::uint32_t)>(apps,6)(apps,282440);}
static int peer(){
    // The real engine sets these variables before opening steamclient.so.
    setenv("SteamAppId","282440",1);setenv("SteamGameId","282440",1);
    Api a(verified_libraries());Context c(a,false);auto client=a.interface("SteamClient017");require(client,"SteamClient017 unavailable");
    std::cout<<"Peer online: "<<yes(c.online())<<'\n';require(c.online(),"Peer is not authenticated");
    require(individual(identity(a,client,c)),"Peer identity invalid");
    auto utils=a.method<void*(*)(void*,int,const char*)>(client,9)(client,c.pipe,"SteamUtils007");require(utils,"SteamUtils007 unavailable");
    auto appid=a.method<unsigned(*)(void*)>(utils,9)(utils);std::cout<<"Peer AppID 282440: "<<yes(appid==282440)<<'\n';require(appid==282440,"Incorrect game app context");
    bool has=false;auto deadline=steady_clock::now()+seconds(12);while(!stopped&&steady_clock::now()<deadline&&c.online()){a.pump(c.pipe);if(licensed(a,client,c)){has=true;break;}std::this_thread::sleep_for(milliseconds(250));}std::cout<<"Peer subscription check: "<<yes(has)<<'\n';require(has,"Valve did not report Quake Live subscription");
    // Exact public interface versions requested by Splicho's SD_API_Init at the target revision.
    struct Need{unsigned slot;const char* name;};
    const Need needs[]={{5,"SteamUser018"},{8,"SteamFriends015"},{10,"SteamMatchMaking009"},{11,"SteamMatchMakingServers002"},{16,"SteamNetworking005"},{26,"STEAMUGC_INTERFACE_VERSION007"},{13,"STEAMUSERSTATS_INTERFACE_VERSION011"}};
    bool ok=true;for(auto n:needs){bool found=a.user_interface(client,n.slot,c.user,c.pipe,n.name)!=nullptr;std::cout<<n.name<<": "<<yes(found)<<'\n';ok=ok&&found;}
    require(ok,"One or more game interfaces unavailable");require(c.close(),"Peer pipe release failed");std::cout<<"Authenticated game IPC: PASS\n";return 0;
}
static void check_peer(Api& a,Context& c){
    auto r=peer_result::run("--peer",seconds(20),[&]{a.pump(c.pipe);},[]{return stopped!=0;});
    if(r.wait_error)std::cout<<"Peer waitpid: "<<std::strerror(r.wait_error)<<'\n';
    std::cout<<"Peer completion: "<<r.detail<<'\n';
    require(r.passed,"Independent IPC completion check failed");
    // run() requires both EOF and a waitpid completion (or ECHILD from a
    // library-owned reaper). The peer's second library mapping exists only
    // during startup. Its local buffers/descriptors are gone before hold.
    require(r.reaped||r.wait_error==ECHILD,"Peer still waitable after IPC check");
    require(c.online(),"Host disconnected during IPC check");
    std::cout<<"Authenticated game IPC (parent-confirmed): PASS\n";
}
static int service_loader(bool separate){
    const auto verified=verified_libraries();
    verified.unchanged();
    const auto& path=verified.service.path;
    dlerror();
    void* module=separate?dlmopen(LM_ID_NEWLM,path.c_str(),RTLD_NOW|RTLD_LOCAL):dlopen(path.c_str(),RTLD_NOW|RTLD_LOCAL);
    const char* error=dlerror();
    std::cout<<(separate?"New loader namespace":"Base loader namespace")<<": "<<yes(module!=nullptr)<<'\n';
    if(!module){std::cerr<<"Loader error: "<<(error?error:"No error detail returned")<<'\n';return 1;}
    verified.loaded(module,verified.service);
    dlerror();auto f=dlsym(module,"CreateInterface");error=dlerror();
    std::cout<<"Service factory export: "<<yes(f!=nullptr&&!error)<<'\n';
    return f&&!error?0:1;
}
// Keep the service module in the base loader namespace.
static void* hold_service_module(const ioql::integrity::Pair& verified){
    verified.unchanged();
    const auto& expected=verified.service.path;
    dlerror();
    void* module=dlopen(expected.c_str(),RTLD_NOW|RTLD_LOCAL);
    if(!module){const char* error=dlerror();throw std::runtime_error(std::string("Service dependency load failed: ")+(error?error:"no loader error detail"));}
    verified.loaded(module,verified.service);
    link_map* map=nullptr;Lmid_t ns=-1;
    require(dlinfo(module,RTLD_DI_LINKMAP,&map)==0&&map&&map->l_name&&*map->l_name,"Cannot identify service module");
    require(fs::canonical(map->l_name)==expected,"Unexpected service module path");
    require(dlinfo(module,RTLD_DI_LMID,&ns)==0&&ns==LM_ID_BASE,"Unexpected service namespace");
    dlerror();auto factory=dlsym(module,"CreateInterface");const char* error=dlerror();
    require(factory&&!error,"Service factory export unavailable");
    Dl_info info{};require(dladdr(factory,&info)&&info.dli_fname&&fs::canonical(info.dli_fname)==expected,"Unexpected service factory module");
    // Test name-based residency without loading or substituting another object.
    void* resident=dlmopen(LM_ID_BASE,"steamservice.so",RTLD_NOW|RTLD_NOLOAD|RTLD_LOCAL);
    require(resident&&resident==module,"Service residency lookup did not return the expected module");
    dlclose(resident);
    std::cout<<"Service library loaded.\n";
    // Keep the original handle until process exit, as with the client library.
    return module;
}
// Service initialization and teardown.
struct ServiceSession {
    void* module=nullptr;
    using Start=std::uintptr_t(*)(const char*);
    using GetServer=void*(*)();
    using Shutdown=void(*)();
    Shutdown shutdown=nullptr;
    bool attempted=false;
    std::string name;
    ServiceSession()=default;
    ServiceSession(const ServiceSession&)=delete;
    ServiceSession& operator=(const ServiceSession&)=delete;
    template<class T> T checked(const char* symbol,std::uintptr_t rva) {
        dlerror();void* entry=dlsym(module,symbol);const char* error=dlerror();
        require(entry&&!error,"Required service export unavailable");
        link_map* map=nullptr;Dl_info info{};
        require(dlinfo(module,RTLD_DI_LINKMAP,&map)==0&&map&&dladdr(entry,&info)&&info.dli_fbase,"Cannot identify service export");
        auto base=static_cast<std::uintptr_t>(map->l_addr);
        auto addr=reinterpret_cast<std::uintptr_t>(entry);
        require(reinterpret_cast<std::uintptr_t>(info.dli_fbase)==base&&addr>=base&&addr-base==rva&&executable_range(info.dli_fbase,addr,1),"Unexpected service export layout; no service startup attempted");
        return reinterpret_cast<T>(entry);
    }
    void start(const ioql::integrity::Pair& verified){
        module=hold_service_module(verified);
        auto start_fn=checked<Start>("SteamService_StartThread",profile().service_start);
        auto get_server=checked<GetServer>("SteamService_GetIPCServer",profile().service_get);
        shutdown=checked<Shutdown>("SteamService_Shutdown",profile().service_shutdown);
        // Verify the startup entry against the supported ABI.
        const unsigned char entry[]={0x53,0x48,0x89,0xfb,0xe8};
        const unsigned char tail[]={0x48,0x8b,0x00,0xc3};
        const auto* p=reinterpret_cast<const unsigned char*>(start_fn);
        require(readable_span(p,42)&&std::memcmp(p,entry,sizeof(entry))==0&&std::memcmp(p+38,tail,sizeof(tail))==0,"Service startup instruction mismatch; no service startup attempted");
        // Per-process service endpoint.
        name="SteamClientService_"+std::to_string(getpid());
        attempted=true;
        auto result=start_fn(name.c_str());
        auto server=get_server();
        require(result&&server,"Service initialization failed");
        std::cout<<"Service started.\n";
    }
    ~ServiceSession(){
        if(attempted&&shutdown){
            shutdown();
            std::cout<<"Service stopped.\n";
        }
        // Do not unload the module while the client library might retain references.
    }
};
int main(int argc,char** argv){
    if(argc==6&&std::string_view(argv[1])=="--inventory"){
        try{auto p=ioql::find_profile(argv[4]);return ioql::inventory::report(argv[2],argv[3],p!=nullptr,p?p->libvideo_sha256:nullptr,std::string_view(argv[5])=="--compat-report");}
        catch(const std::exception& e){std::cerr<<"Inventory: "<<e.what()<<'\n';return 3;}
    }
    if(argc==3&&std::string_view(argv[1])=="--compat-prefix"){
        try{return ioql::compat::prefix_command(argv[2]);}catch(const std::exception& e){std::cerr<<"ELF inspection: "<<e.what()<<'\n';return 3;}
    }
    if(argc==4&&std::string_view(argv[1])=="--compat-inspect"){
        try{std::string_view kind=argv[3];require(kind=="client"||kind=="service","Unknown library kind");return ioql::compat::report_command(argv[2],kind=="client");}catch(const std::exception& e){std::cerr<<"ELF inspection: "<<e.what()<<'\n';return 3;}
    }
    if(argc==4&&std::string_view(argv[1])=="--match-build"){
        auto p=ioql::find_hashes(argv[2],argv[3]);if(!p)return 3;std::cout<<p->id<<'\n';return 0;
    }
    if(argc==2&&std::string_view(argv[1])=="--list-builds"){
        for(const auto& p:ioql::profiles){std::cout<<p.id<<" "<<p.client_sha256<<" "<<p.service_sha256<<'\n';}
        return 0;
    }
    try{std::cout.setf(std::ios::unitbuf);umask(0077);rlimit lim{0,0};setrlimit(RLIMIT_CORE,&lim);signal(SIGINT,signal_stop);signal(SIGTERM,signal_stop);signal(SIGHUP,signal_stop);
        std::string mode=argc>=2?argv[1]:"";const bool managed=mode=="--managed";require(((mode=="--peer"||managed)&&argc==3)||(mode!="--peer"&&!managed&&argc==2),"Use run.sh [--hold|--once|--service-check|--service-resident|--service-start|--service-hold]");
        require(!env("IOQL_STEAM_ROOT").empty(),"Use run.sh to select and verify the installed libraries");(void)profile();
        if(mode=="--peer"){
            int fd=-1;const std::string n=argv[2];auto r=std::from_chars(n.data(),n.data()+n.size(),fd);
            require(r.ec==std::errc{}&&r.ptr==n.data()+n.size()&&fd>=3,"Invalid peer completion descriptor");
            require(fcntl(fd,F_SETFD,FD_CLOEXEC)==0,"Cannot protect peer completion descriptor");
            int status=1;try{status=peer();}catch(const std::exception& e){std::cerr<<"Peer: "<<e.what()<<'\n';}
            // peer()'s context and its cleanup have finished before this report.
            return peer_result::report(fd,status);
        }
        if(mode=="--service-base"||mode=="--service-namespace"){
            require(!other_client(),"Close Steam and other hosts first");Lock lock;
            return service_loader(mode=="--service-namespace");
        }
        require(mode=="--hold"||mode=="--once"||mode=="--service-resident"||mode=="--service-start"||mode=="--service-hold"||managed,"Unknown mode");require(managed||isatty(STDIN_FILENO),"Interactive terminal required");require(!other_client(),"Close Steam and other IOQL sessions");Lock lock;
        int ready_fd=-1;std::uint64_t id=0;std::string name;
        if(managed){
            signal(SIGPIPE,SIG_IGN);
            const std::string n=argv[2];auto r=std::from_chars(n.data(),n.data()+n.size(),ready_fd);
            require(r.ec==std::errc{}&&r.ptr==n.data()+n.size()&&ready_fd>=3,"Invalid readiness descriptor");
            require(fcntl(ready_fd,F_SETFD,FD_CLOEXEC)==0,"Cannot protect readiness descriptor");
            // Read the saved account selection.
            std::string selected;require(bool(std::getline(std::cin,selected)),"Missing account selection");
            name=ask_account(false);const auto ids=cached_ids();
            if(selected.empty()){require(ids.size()==1,"Set SteamID64 (blank = auto) in ioql --settings; no unique cached account");id=*ids.begin();}
            else{id=parse_id(selected);require(id&&ids.count(id),"SteamID64 is not a locally cached account");}
        }else{id=choose_id();name=ask_account();}
        require(!other_client(),"Another Steam client appeared");
        unsetenv("SteamAppId");unsetenv("SteamGameId");
        ServiceSession service;
        const bool service_mode=mode=="--service-start"||mode=="--service-hold"||managed;
        // The checked descriptors are needed only until the final load and
        // mapping-identity checks. They do not pin or protect writable bytes
        // after verification. The loaded module handles remain resident.
        Api a=[&]{
            const auto verified=verified_libraries();
            if(mode=="--service-resident") (void)hold_service_module(verified);
            if(service_mode)service.start(verified);
            return Api(verified);
        }();
        auto client=a.interface("SteamClient017");require(client,"SteamClient017 unavailable");Context c(a,true);std::cout<<"Global user/pipe: PASS\n";
        if(!c.online()){
            CachedLogin cached(a,c.user,c.pipe);
            bool available=cached.has(name);std::cout<<"Valve reports saved sign-in available: "<<yes(available)<<'\n';
            require(available,"No saved Steam sign-in. Sign in with Steam first.");
            require(!stopped&&!other_client(),"Cancelled or another Steam client appeared");
            bool selected=cached.select(name);std::cout<<"Valve selected account: "<<yes(selected)<<'\n';
            require(selected,"Valve refused cached account selection");
            require(!stopped&&!other_client(),"Cancelled or another Steam client appeared");
            c.attempted=true;std::cout<<"Signing in...\n";a.logon(c.user,c.pipe,id);
        }
        auto end=steady_clock::now()+seconds(60);auto progress=steady_clock::now();bool account=false;
        while(!stopped&&steady_clock::now()<end){a.pump(c.pipe);if(steady_clock::now()>=progress){std::cout<<"Waiting for sign-in ("<<std::max<long long>(0,duration_cast<seconds>(end-steady_clock::now()).count())<<"s remaining).\n";progress=steady_clock::now()+seconds(5);}if(c.online()){auto actual=identity(a,client,c);if(actual!=id)throw std::runtime_error("Valve returned a different account identity");std::cout<<"Online account identity: PASS\n";account=true;break;}std::this_thread::sleep_for(milliseconds(200));}
        require(!stopped,"Cancelled");require(account&&c.online(),"Valve did not establish an online session after cached account selection");
        c.attempted=true;check_peer(a,c);
        if(mode=="--hold"||mode=="--service-hold"||managed){
            if(managed){
                // Publish readiness after identity, licence and peer checks.
                const char ready='R';ssize_t n;do{n=write(ready_fd,&ready,1);}while(n<0&&errno==EINTR);
                close(ready_fd);require(n==1,"Launcher readiness channel closed");
                std::cout<<"Session active.\n";
            }else std::cout<<"Session active. Press Ctrl+C to stop.\n";
            // Leave allocator and page-cache reclamation to glibc/Linux. No
            // malloc_trim, mapping scans or page advice overlap gameplay.
            while(!stopped){
                a.pump(c.pipe);if(!c.online())throw std::runtime_error("Valve session disconnected");
                std::this_thread::sleep_for(milliseconds(250));
            }
        }
        require(c.close(),"Host logoff or pipe release failed");
        if(service_mode){
            // Valve's public SteamClient017 SDK v1.37 declares this method at
            // slot 22 (including the deprecated RunFrame slot). Use only after
            // our own pipes close; false is a failure, not a forced shutdown.
            const bool closed=a.method<bool(*)(void*)>(client,22)(client);
            std::cout<<"Global client shutdown: "<<yes(closed)<<'\n';
            require(closed,"Client shutdown failed");
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<"ioql-native-host: "<<e.what()<<'\n';return 1;}
}
