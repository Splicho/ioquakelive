// SPDX-License-Identifier: MIT
// IOQL launcher.
#include <algorithm>
#include "settings_helpers.hpp"
#include "session_signals.hpp"
#include "../host/src/account.hpp"
#ifndef IOQL_VERSION
#error IOQL_VERSION must be set from VERSION
#endif
#include <cerrno>
#include <chrono>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <poll.h>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/file.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <termios.h>
#include <unistd.h>
#include <fcntl.h>
#include <vector>
namespace fs = std::filesystem;
using std::string;
using ioql::cpu_mask;
using ioql::parse_nice;
using namespace std::chrono;
static volatile sig_atomic_t interrupted = 0;
static mode_t original_umask = 022;
static void on_signal(int) { interrupted = 1; }
static string env(const char* name, const string& fallback = {}) { const char* v = std::getenv(name); return v && *v ? v : fallback; }
static const string home = env("HOME");
static const fs::path state = fs::path(env("XDG_CONFIG_HOME", home + "/.config")) / "ioql-headless";
static const fs::path cache = fs::path(env("XDG_CACHE_HOME", home + "/.cache")) / "ioql-headless";
static constexpr size_t body_limit = 65536;
static void private_dir(const fs::path& p) {
    fs::create_directories(p);
    if (!fs::is_directory(p) || fs::is_symlink(p)) throw std::runtime_error("Unsafe directory: " + p.string());
    if (chmod(p.c_str(), 0700) != 0) throw std::runtime_error("chmod: " + p.string());
}
static string safe_text(string v) {
    // ASCII-only to prevent terminal escapes, bidi and width errors from remote data.
    for (char& c : v) if (static_cast<unsigned char>(c) < 32 || static_cast<unsigned char>(c) > 126) c = ' ';
    return v;
}
static string read_file(const fs::path& p, size_t cap = body_limit) {
    int fd=open(p.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if(fd<0){if(errno==ENOENT)return {};throw std::runtime_error("Cannot read configuration");}
    struct Guard{int fd;~Guard(){close(fd);}} guard{fd};
    struct stat st{};
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=getuid())throw std::runtime_error("Unsafe configuration file");
    string s;char b[8192];
    for(;;){auto n=read(fd,b,sizeof b);if(n<0&&errno==EINTR)continue;
        if(n<0)throw std::runtime_error("Cannot read configuration");
        if(!n)break;
        if(static_cast<size_t>(n)>cap-s.size())throw std::runtime_error("Configuration file too large");
        s.append(b,static_cast<size_t>(n));
    }
    return s;
}
static void atomic_write(const fs::path& p, const string& s) {
    private_dir(p.parent_path());
    string tmp = (p.parent_path() / ".tmp-XXXXXX").string(); std::vector<char> n(tmp.begin(), tmp.end()); n.push_back(0);
    int fd = mkstemp(n.data()); if (fd < 0) throw std::runtime_error("Cannot create temporary file");
    size_t off = 0; bool ok = true;
    while (off < s.size()) { ssize_t w = write(fd, s.data()+off, s.size()-off); if (w < 0 && errno == EINTR) continue; if (w <= 0) { ok = false; break; } off += static_cast<size_t>(w); }
    if (fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (!ok || rename(n.data(), p.c_str()) != 0) { unlink(n.data()); throw std::runtime_error("Cannot save " + p.string()); }
}
static string expand_home(string p){
    if(p=="~")return home;
    if(p.rfind("~/",0)==0)return home+p.substr(1);
    return p;
}
static string display_path(const string& p){
    if(!home.empty() && p==home)return "~";
    if(!home.empty() && p.rfind(home+"/",0)==0)return "~"+p.substr(home.size());
    return p;
}
static void validate_path(const string& p,const char* label){
    if(!fs::path(p).is_absolute() || p.find_first_of(":\r\n")!=string::npos)
        throw std::runtime_error(string(label)+" must be an absolute path without colon or newline");
}
struct Config {
    string game=home+"/Games/ioquakelive", steam=home+"/.steam/root", game_cpu="", renderer="vulkan";
    int game_nice=0, backend_nice=0;
    string backend_cpu="", account="", account_id="", conty="";
    void validate() const {
        validate_path(game,"Game directory"); validate_path(steam,"Steam root");
        if(!conty.empty())validate_path(conty,"Conty script");
        (void)cpu_mask(game_cpu); (void)cpu_mask(backend_cpu);
        if(!account.empty()&&(account.size()>64||!std::all_of(account.begin(),account.end(),[](unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.'||c=='@';}))) throw std::runtime_error("Invalid Steam account name");
        if(!account_id.empty()&&!ioql::parse_id(account_id))throw std::runtime_error("SteamID64 must be a 17-digit individual ID or blank");
        if(backend_nice< -20 || backend_nice>19 || game_nice< -20 || game_nice>19) throw std::runtime_error("Niceness must be -20 to 19");
        if (renderer!="vulkan" && renderer!="opengl") throw std::runtime_error("Invalid renderer");
    }
    fs::path executable() const {
        return fs::path(game)/(renderer=="vulkan"?"ioquakelive-vulkan.x86_64":"ioquakelive.x86_64");
    }
    void load() {
        auto raw=read_file(state/"config",65536);
        std::istringstream in(raw); string line,k,v;
        while(std::getline(in,line)) {
            std::istringstream row(line);
            if(!(row>>k))continue;
            if(!(row>>std::quoted(v)))throw std::runtime_error("Malformed configuration");
            row>>std::ws;
            if(!row.eof())throw std::runtime_error("Malformed configuration");
            if(k=="game")game=expand_home(v);
            else if(k=="steam_root")steam=expand_home(v);
            else if(k=="conty_script")conty=expand_home(v);
            else if(k=="game_cpu")game_cpu=v;
            else if(k=="game_nice")game_nice=parse_nice(v);
            else if(k=="backend_cpu")backend_cpu=v;
            else if(k=="backend_nice")backend_nice=parse_nice(v);
            else if(k=="account")account=v;
            else if(k=="account_id")account_id=v;
            else if(k=="renderer")renderer=v;
        }
        if(!in.eof())throw std::runtime_error("Malformed configuration");
        validate();
    }
    void save() const {
        validate();std::ostringstream out;
        auto put=[&](const string& k,const string& v){out<<k<<' '<<std::quoted(v)<<'\n';};
        put("game",display_path(game));put("steam_root",display_path(steam));put("conty_script",display_path(conty));put("game_cpu",game_cpu);put("game_nice",std::to_string(game_nice));put("renderer",renderer);
        put("backend_cpu",backend_cpu);put("backend_nice",std::to_string(backend_nice));put("account",account);put("account_id",account_id);
        atomic_write(state/"config",out.str());
    }
};

// Runtime library discovery.
static string runtime_dir(){
    auto configured=env("IOQL_RUNTIME_DIR");
    if(!configured.empty()){validate_path(configured,"Runtime directory");if(!fs::is_directory(configured))throw std::runtime_error("Configured private runtime not found");return configured;}
    auto preferred=fs::path(env("XDG_DATA_HOME",home+"/.local/share"))/"ioql-headless/runtime";
    if(fs::is_directory(preferred)){validate_path(preferred.string(),"Runtime directory");return preferred.string();}
    return "";
}
static string steam_root(const Config& c){auto path=env("IOQL_STEAM_ROOT",c.steam);validate_path(path,"Steam root");return path;}
static void configure_runtime(const Config& c){
    auto runtime=runtime_dir(),root=steam_root(c);
    if(setenv("IOQL_RUNTIME_DIR",runtime.c_str(),1)!=0||setenv("IOQL_STEAM_ROOT",root.c_str(),1)!=0||setenv("IOQL_CONTY_SCRIPT",c.conty.c_str(),1)!=0)
        throw std::runtime_error("Cannot set host runtime paths");
}

static void launch_game(const Config& c) {
    c.validate();
    const auto binary=c.executable().string();
    if(access(binary.c_str(),X_OK)!=0)throw std::runtime_error("Executable not found: "+display_path(binary));
    if(chdir(c.game.c_str())!=0)throw std::runtime_error("Cannot enter game directory");
    // Splicho's binaries and shared libraries live in the installation root.
    string libraries=c.game; auto runtime=runtime_dir();if(!runtime.empty())libraries+=":"+runtime;libraries+=":"+steam_root(c)+"/steamrt64";
    if(setenv("LD_LIBRARY_PATH",libraries.c_str(),1)!=0)throw std::runtime_error("Cannot set library path");
    unsetenv("IOQL_HEADLESS_BROWSE");unsetenv("IOQL_HEADLESS_SERVER_FILE");unsetenv("IOQUAKELIVE_LAUNCHER");
    std::vector<string> args={binary,"+set","com_steamPrompt","0"};
    std::vector<char*> av;for(auto& arg:args)av.push_back(arg.data());av.push_back(nullptr);
    // Apply the absolute scheduling settings before exec.
    cpu_set_t prior{},requested=cpu_mask(c.game_cpu),actual{};
    bool changed_affinity=false;
    errno=0;
    const int prior_nice=getpriority(PRIO_PROCESS,0);
    if(errno) throw std::runtime_error("Cannot read niceness: "+string(std::strerror(errno)));
    if(!c.game_cpu.empty()) {
        if(sched_getaffinity(0,sizeof(prior),&prior)!=0) throw std::runtime_error("Cannot read CPU affinity");
        if(sched_setaffinity(0,sizeof(requested),&requested)!=0)
            throw std::runtime_error("Cannot set CPU affinity: "+string(std::strerror(errno)));
        changed_affinity=true;
        if(sched_getaffinity(0,sizeof(actual),&actual)!=0 || !CPU_EQUAL(&actual,&requested)) {
            if(sched_setaffinity(0,sizeof(prior),&prior)!=0) {std::cerr<<"Cannot restore CPU affinity\n";std::exit(1);}
            throw std::runtime_error("Requested CPUs not all available to this process");
        }
    }
    if(prior_nice!=c.game_nice && setpriority(PRIO_PROCESS,0,c.game_nice)!=0) {
        const int err=errno;
        if(changed_affinity && sched_setaffinity(0,sizeof(prior),&prior)!=0) {std::cerr<<"Cannot restore CPU affinity\n";std::exit(1);}
        throw std::runtime_error("Cannot set game niceness: "+string(std::strerror(err))+" (raising priority needs permission)");
    }
    umask(original_umask);
    execv(av[0],av.data());
    const int err=errno;umask(0077);
    // Restore scheduling if exec fails.
    if((prior_nice!=c.game_nice && setpriority(PRIO_PROCESS,0,prior_nice)!=0) ||
       (changed_affinity && sched_setaffinity(0,sizeof(prior),&prior)!=0)) {
        std::cerr<<"Game exec failed: "<<std::strerror(err)<<"; cannot restore scheduling\n";
        std::exit(1);
    }
    throw std::runtime_error("Cannot execute game: "+string(std::strerror(err)));
}

// Truecolor, alternate screen, no background threads or timers.
class Terminal {
    termios saved{};bool active=false;
public:
    Terminal(){if(!isatty(0)||!isatty(1))throw std::runtime_error("Open IOQL settings in a terminal");enter();}
    void enter(){if(active)return;if(tcgetattr(0,&saved)!=0)throw std::runtime_error("tcgetattr failed");termios raw=saved;raw.c_lflag &= ~(ICANON|ECHO|ISIG|IEXTEN);raw.c_iflag &= ~(IXON|ICRNL);raw.c_cc[VMIN]=1;raw.c_cc[VTIME]=0;if(tcsetattr(0,TCSAFLUSH,&raw)!=0)throw std::runtime_error("tcsetattr failed");active=true;std::cout<<"\033[?1049h\033[?25l\033[?7l"<<std::flush;}
    void leave(){if(!active)return;tcsetattr(0,TCSAFLUSH,&saved);std::cout<<"\033[0m\033[?7h\033[?25h\033[?1049l"<<std::flush;active=false;}
    ~Terminal(){leave();}
};
static std::pair<int,int> dimensions(){winsize w{};if(ioctl(1,TIOCGWINSZ,&w)!=0||!w.ws_col||!w.ws_row)return {100,30};return {std::min<int>(w.ws_col,300),std::min<int>(w.ws_row,120)};}
static string fit(string s,int n){s=safe_text(std::move(s));if(n<=0)return {};if(static_cast<int>(s.size())>n){s.resize(n);if(n>=3)s.replace(n-3,3,"...");}else s.append(n-s.size(),' ');return s;}
// Monochrome terminal palette.
static constexpr auto BG="\033[48;2;0;0;0m", FG="\033[38;2;255;255;255m";
static void line(int y,int width,const string& s,const char* bg=BG,const char* fg=FG){std::cout<<"\033["<<y<<";1H"<<bg<<fg<<fit(s,width);}
static void blank(){std::cout<<BG<<FG<<"\033[2J";}
static int key(){
    char c;ssize_t n=read(0,&c,1);if(n<0&&errno==EINTR)return interrupted?-1:0;if(n<=0)return -1;if(c!=27)return static_cast<unsigned char>(c);
    pollfd p{0,POLLIN,0};if(poll(&p,1,35)<=0)return 27;char b;if(read(0,&b,1)!=1)return 27;if(b!='['&&b!='O')return 0;
    string seq;for(int i=0;i<12;++i){if(poll(&p,1,35)<=0)break;char x;if(read(0,&x,1)!=1)break;seq+=x;if((x>='A'&&x<='Z')||x=='~')break;}
    if(seq=="A")return 1001;
    if(seq=="B")return 1002;
    if(seq=="5~")return 1005;
    if(seq=="6~")return 1006;
    if(seq=="H"||seq=="1~"||seq=="7~")return 1007;
    if(seq=="F"||seq=="4~"||seq=="8~")return 1008;
    return 0;
}
// Resize interrupts a blocking read. No wakeups on idle.
static void on_resize(int){}
static std::optional<string> edit_line(const string& label,string value,size_t limit=4096){
    while(!interrupted){auto[w,h]=dimensions();line(std::max(1,h-1),w,"  "+label+": "+value+"_",BG,FG);line(h,w,"  Enter apply   Esc cancel   Ctrl+U clear",BG,FG);std::cout<<std::flush;int k=key();
        if(k==27||k==3||k<0)return std::nullopt;
        if(k==10||k==13)return value;
        if(k==21)value.clear();else if(k==127||k==8){if(!value.empty())value.pop_back();}
        else if(k>=32&&k<=126&&value.size()<limit)value+=static_cast<char>(k);
    }return std::nullopt;
}
static bool settings(Config& c, bool first,const string& load_error={}){
    Terminal t; Config edit=c;int sel=first?0:1;string msg=load_error;
    while(!interrupted){auto[w,h]=dimensions();blank();line(1,w,"  IOQL  /  Settings",BG,FG);
        if(w<50||h<18){line(2,w,"  Resize to 50x18. Esc returns.",BG,FG);std::cout<<std::flush;int k=key();if(k==27||k==3||k<0)return false;continue;}
        auto cpus=[](const string& a){return a.empty()?string("Unrestricted (inherit)"):a;};
        std::vector<string> rows={"Steam account name     "+(edit.account.empty()?"Not set":edit.account),"Game CPU affinity      "+cpus(edit.game_cpu),"Game niceness          "+std::to_string(edit.game_nice),"Backend CPU affinity   "+cpus(edit.backend_cpu),"Backend niceness       "+std::to_string(edit.backend_nice),"Steam root             "+display_path(edit.steam),"ioQuakeLive directory  "+display_path(edit.game),"Conty script (optional) "+(edit.conty.empty()?"None":display_path(edit.conty)),"SteamID64 (blank = auto) "+edit.account_id,"Renderer (vulkan|opengl) "+edit.renderer};
        for(int i=0;i<static_cast<int>(rows.size());++i)line(i+3,w,(i==sel?"> ":"  ")+rows[i],BG,FG);
        line(h-4,w,"  Blank CPU list = inherit. Nice is absolute (-20 to 19).",BG,FG);
        line(h-3,w,"  Conty: only used by ioql --prepare.",BG,FG);
        line(h-2,w,"  "+msg,BG,FG);line(h-1,w,first?"  S save and launch   Esc cancel":"  S save   Esc discard",BG,FG);
        line(h,w,"  Up/Down select   Enter edit",BG,FG);std::cout<<std::flush;
        int k=key();if(k==27||k==3||k<0)return false;
        if(k==1001||k=='k')sel=std::max(0,sel-1);else if(k==1002||k=='j')sel=std::min(static_cast<int>(rows.size())-1,sel+1);
        else if(k=='s'||k=='S'){try{if(edit.account.empty())throw std::runtime_error("Enter a Steam login name");edit.save();c=edit;return true;}catch(const std::exception&e){msg=e.what();}}
        else if(k==10||k==13){try{
            if(sel==0){if(auto v=edit_line("Steam login name",edit.account,64)){if(*v!=edit.account)edit.account_id.clear();edit.account=*v;}}
            else if(sel==1||sel==3){auto& x=sel==1?edit.game_cpu:edit.backend_cpu;if(auto v=edit_line("CPU list (blank = inherit)",x,128)){(void)cpu_mask(*v);x=*v;}}
            else if(sel==2||sel==4){auto& x=sel==2?edit.game_nice:edit.backend_nice;if(auto v=edit_line("Nice",std::to_string(x),3))x=parse_nice(*v);}
            else if(sel==7){if(auto v=edit_line("Conty script (blank = disabled)",display_path(edit.conty))){auto path=expand_home(*v);if(!path.empty()){validate_path(path,"Conty script");if(!fs::is_regular_file(path)||access(path.c_str(),X_OK)!=0)throw std::runtime_error("Select an executable Conty script");}edit.conty=path;}}
            else if(sel==8){if(auto v=edit_line("SteamID64 (blank = auto)",edit.account_id,64)){if(!v->empty()&&!ioql::parse_id(*v))throw std::runtime_error("SteamID64 must be a 17-digit individual ID or blank");edit.account_id=*v;}}
            else if(sel==9){if(auto v=edit_line("Renderer (vulkan|opengl)",edit.renderer,32)){if(*v!="vulkan"&&*v!="opengl")throw std::runtime_error("Choose vulkan or opengl");edit.renderer=*v;}}
            else {auto& x=sel==5?edit.steam:edit.game;if(auto v=edit_line(sel==5?"Steam root":"ioQuakeLive directory",display_path(x))){auto path=expand_home(*v);validate_path(path,"Directory");x=path;}}
            msg.clear();
        }catch(const std::exception&e){msg=e.what();}}
    }return false;
}
// Supervise the game and native host.
struct Child {
    pid_t pid=-1;
    bool group=false;
    const ioql::SessionSignals& signals;
    explicit Child(const ioql::SessionSignals& s):signals(s){}
    Child(const Child&)=delete;Child& operator=(const Child&)=delete;
    // Both sides establish the group, closing the fork/exec signalling race.
    void establish_group(){
        if(pid<=1||pid==getpgrp())throw std::runtime_error("Invalid child process group");
        if(setpgid(pid,pid)==0||getpgid(pid)==pid){group=true;return;}
        throw std::runtime_error("Cannot establish child process group");
    }
    void signal_child(int sig) const {
        if(pid<=1)return;
        if(group){if(pid!=getpgrp())(void)kill(-pid,sig);}
        else (void)kill(pid,sig); // Only a direct, not-yet-reaped child.
    }
    bool exited(int options){
        siginfo_t info{};
        if(waitid(P_PID,static_cast<id_t>(pid),&info,WEXITED|WNOWAIT|options)==0)return info.si_pid==pid;
        if(errno==EINTR)return false;
        throw std::runtime_error("waitid: "+string(std::strerror(errno)));
    }
    bool live_group_members() const {
        if(!group)return false;
        // Keep the leader waitable until group cleanup is done, preventing its
        // PID/PGID from being recycled. Zombies do not need another signal.
        std::error_code ec;
        for(fs::directory_iterator it("/proc",fs::directory_options::skip_permission_denied,ec),end;it!=end&&!ec;it.increment(ec)){
            auto name=it->path().filename().string();
            if(name.empty()||!std::all_of(name.begin(),name.end(),[](char c){return c>='0'&&c<='9';}))continue;
            std::ifstream f(it->path()/"stat");string line;
            if(!std::getline(f,line))continue;
            auto at=line.rfind(')');if(at==string::npos)continue;
            std::istringstream in(line.substr(at+1));char state='?';pid_t parent=0,pgid=0;
            if(in>>state>>parent>>pgid&&pgid==pid&&state!='Z'&&state!='X')return true;
        }
        return bool(ec); // On an incomplete scan, escalate conservatively.
    }
    int stop() noexcept {
        if(pid<=0)return 0;
        int status=0;
        try{
            // Observe exit without reaping. Even a normally exiting leader may
            // have left descendants. Never signal a recycled group or our own.
            bool done=exited(WNOHANG);
            if(!done||live_group_members()){
                signal_child(SIGTERM);
                const auto until=steady_clock::now()+seconds(10);
                while(steady_clock::now()<until){
                    done=exited(WNOHANG);
                    if(done&&!live_group_members())break;
                    const auto ns=duration_cast<nanoseconds>(until-steady_clock::now()).count();
                    if(ns<=0)break;
                    if(!done){
                        const timespec timeout{static_cast<time_t>(ns/1000000000),static_cast<long>(ns%1000000000)};
                        if(signals.wait_child(timeout)<0&&errno!=EAGAIN&&errno!=EINTR)
                            std::this_thread::sleep_for(std::min(nanoseconds(ns),duration_cast<nanoseconds>(milliseconds(50))));
                    }else{
                        // Reparented descendants do not send SIGCHLD here.
                        // Retain the bounded group scan only in this case.
                        std::this_thread::sleep_for(std::min(nanoseconds(ns),duration_cast<nanoseconds>(milliseconds(50))));
                    }
                }
                done=exited(WNOHANG);
                if(!done||live_group_members())signal_child(SIGKILL);
            }
            pid_t r;do{r=waitpid(pid,&status,0);}while(r<0&&errno==EINTR);
            if(r!=pid)status=-1;
        }catch(...){status=-1;}
        pid=-1;group=false;
        return status;
    }
    bool reap(int& status,int options){
        if(pid<=0)return true;
        if(!exited(options))return false;
        status=stop();return true;
    }
    ~Child(){stop();}
};
static bool exited_ok(int status){return status>=0&&WIFEXITED(status)&&WEXITSTATUS(status)==0;}
static void child_setup(){
    signal(SIGINT,SIG_DFL);signal(SIGTERM,SIG_DFL);signal(SIGHUP,SIG_DFL);signal(SIGPIPE,SIG_DFL);signal(SIGWINCH,SIG_DFL);
    if(setpgid(0,0)!=0)throw std::runtime_error("Cannot create child process group");
}
static void redirect_output(const fs::path& file){
    int fd=open(file.c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0)throw std::runtime_error("Cannot open log: "+display_path(file.string()));
    struct stat st{};if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=getuid()||fchmod(fd,0600)!=0){close(fd);throw std::runtime_error("Unsafe log file");}
    if(dup2(fd,1)<0||dup2(fd,2)<0){close(fd);throw std::runtime_error("Log redirection failed");}close(fd);
}
static void apply_backend_schedule(const Config& c){
    if(!c.backend_cpu.empty()){
        cpu_set_t requested=cpu_mask(c.backend_cpu),actual{};
        if(sched_setaffinity(0,sizeof(requested),&requested)!=0||sched_getaffinity(0,sizeof(actual),&actual)!=0||!CPU_EQUAL(&requested,&actual))throw std::runtime_error("Cannot apply requested backend CPU affinity");
    }
    errno=0;int n=getpriority(PRIO_PROCESS,0);if(errno)throw std::runtime_error("Cannot read backend niceness");
    if(n!=c.backend_nice&&setpriority(PRIO_PROCESS,0,c.backend_nice)!=0)throw std::runtime_error("Cannot set backend niceness (raising priority needs permission)");
}
static fs::path host_runner(){
    if(!env("IOQL_HOST_RUNNER").empty())return fs::path(env("IOQL_HOST_RUNNER"));
    const auto exe=fs::canonical("/proc/self/exe");
    const auto local=exe.parent_path()/"host/run.sh";if(access(local.c_str(),X_OK)==0)return local;
    return exe.parent_path().parent_path()/"libexec/ioql-native-host/run.sh";
}
static void managed_game(const Config& c){
    if(c.account.empty())throw std::runtime_error("Run ioql --settings first");
    c.validate();
    if(access(c.executable().c_str(),X_OK)!=0)throw std::runtime_error("Game executable not found: "+display_path(c.executable().string()));
    const auto runner=host_runner();if(access(runner.c_str(),X_OK)!=0)throw std::runtime_error("Native host runner not found: "+display_path(runner.string()));
    private_dir(cache);
    ioql::SessionSignals signals;
    if(interrupted||signals.cancelled())throw std::runtime_error("Cancelled");
    int inputs[2],ready[2];
    if(pipe2(inputs,O_CLOEXEC)!=0)throw std::runtime_error("Cannot create account selection pipe");
    if(pipe2(ready,O_CLOEXEC)!=0){close(inputs[0]);close(inputs[1]);throw std::runtime_error("Cannot create readiness pipe");}
    Child host(signals);host.pid=fork();
    if(host.pid==0){
        try{
            close(inputs[1]);close(ready[0]);child_setup();signals.restore_child();redirect_output(cache/"host.log");
            if(dup2(inputs[0],0)<0)throw std::runtime_error("Account selection pipe failed");
            close(inputs[0]);if(fcntl(ready[1],F_SETFD,0)!=0)throw std::runtime_error("Readiness descriptor failed");
            apply_backend_schedule(c);configure_runtime(c);
            auto fd=std::to_string(ready[1]);execl(runner.c_str(),runner.c_str(),"--managed",fd.c_str(),(char*)nullptr);
            throw std::runtime_error("Cannot start native host: "+string(std::strerror(errno)));
        }catch(const std::exception&e){std::cerr<<e.what()<<'\n';_exit(127);}
    }
    close(inputs[0]);close(ready[1]);
    if(host.pid<0){close(inputs[1]);close(ready[0]);throw std::runtime_error("Cannot fork native host");}
    try{host.establish_group();}catch(...){close(inputs[1]);close(ready[0]);throw;}
    const string selection=c.account_id+"\n"+c.account+"\n";
    ssize_t n;do{n=write(inputs[1],selection.data(),selection.size());}while(n<0&&errno==EINTR);
    close(inputs[1]);
    if(n!=static_cast<ssize_t>(selection.size())){close(ready[0]);throw std::runtime_error("Cannot send account selection");}
    // One blocking readiness wait, bounded by a monotonic deadline.
    const auto until=steady_clock::now()+seconds(105);bool authenticated=false;
    while(!interrupted&&!signals.cancelled()&&steady_clock::now()<until){
        // The runner can fail while an inherited write end remains open in
        // its descendant. SIGCHLD alone is enough to reject readiness; do
        // not wait the entire deadline for that descriptor to close.
        if(host.exited(WNOHANG))break;
        pollfd fd{ready[0],POLLIN,0};
        const auto ns=std::max<long long>(1,duration_cast<nanoseconds>(until-steady_clock::now()).count());
        const timespec timeout{static_cast<time_t>(ns/1000000000),static_cast<long>(ns%1000000000)};
        int r=signals.ready(fd,timeout);
        if(r<0&&errno==EINTR)continue;
        if(r<=0)break;
        if(fd.revents&(POLLIN|POLLHUP|POLLERR)){char b=0;ssize_t count=read(ready[0],&b,1);authenticated=count==1&&b=='R';break;}
    }
    close(ready[0]);
    if(!authenticated||interrupted||signals.cancelled()){host.stop();throw std::runtime_error("Backend not ready; see "+display_path((cache/"host.log").string()));}
    int status=0;if(host.reap(status,WNOHANG))throw std::runtime_error("Backend exited before launch; see host.log");
    Child game(signals);game.pid=fork();
    if(game.pid==0){try{child_setup();signals.restore_child();redirect_output(cache/"game.log");int fd=open("/dev/null",O_RDONLY);if(fd<0||dup2(fd,0)<0)throw std::runtime_error("Cannot redirect game stdin");close(fd);launch_game(c);}catch(const std::exception&e){std::cerr<<e.what()<<'\n';_exit(127);}}
    if(game.pid<0)throw std::runtime_error("Cannot fork game");
    game.establish_group();
    // Wait on both children: no periodic timer is needed to notice a lost host.
    // If authentication drops, do not forcibly kill the game; the user can
    // leave normally, and the original game handles the connection state.
    bool lost_host=false;int host_status=0;
    while(!interrupted&&!signals.cancelled()&&game.pid>0){
        siginfo_t info{};
        if(waitid(P_ALL,0,&info,WEXITED|WNOWAIT|WNOHANG)<0){if(errno==EINTR)continue;throw std::runtime_error("Session wait failed: "+string(std::strerror(errno)));}
        if(info.si_pid==0){signals.wait_event();continue;}
        if(info.si_pid==game.pid){status=game.stop();}
        else if(info.si_pid==host.pid){host_status=host.stop();lost_host=true;std::cerr<<"IOQL: backend exited while the game was running. Exit the game normally; see host.log.\n"<<std::flush;}
        else {int ignored=0;while(waitpid(info.si_pid,&ignored,0)<0&&errno==EINTR){}}
    }
    if(interrupted||signals.cancelled())status=game.stop();
    if(host.pid>0)host_status=host.stop();
    if(lost_host)throw std::runtime_error("Backend exited during play; see host.log in IOQL cache.");
    if(!exited_ok(status))throw std::runtime_error("Game exited with an error; see game.log in IOQL cache.");
    if(!exited_ok(host_status))throw std::runtime_error("Backend shutdown failed; see host.log in IOQL cache.");
    std::cout<<"Session closed.\n"<<std::flush;
}
// Prevent multiple launches from racing over the same host/session/log files.
class SessionLock {
    int fd=-1;
public:
    SessionLock(){private_dir(cache);fd=open((cache/"session.lock").c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);if(fd<0)throw std::runtime_error("Cannot open session lock");struct stat st{};if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=getuid()||fchmod(fd,0600)!=0||flock(fd,LOCK_EX|LOCK_NB)!=0){close(fd);fd=-1;throw std::runtime_error("IOQL is already running");}}
    ~SessionLock(){if(fd>=0)close(fd);}
};
// Run dependency preparation in the foreground on first setup. No login or game
// process is created here. Subsequent launches have no terminal or preparation UI.
static int prepare_runtime(const Config& c){
    SessionLock lock;
    if(access(c.executable().c_str(),X_OK)!=0)throw std::runtime_error("Game executable not found: "+display_path(c.executable().string()));
    auto runner=host_runner();
    if(access(runner.c_str(),X_OK)!=0)throw std::runtime_error("Native host runner not found: "+display_path(runner.string()));
    ioql::SessionSignals signals;
    if(interrupted||signals.cancelled())return 1;
    Child preparation(signals);preparation.pid=fork();
    if(preparation.pid==0){try{child_setup();signals.restore_child();configure_runtime(c);execl(runner.c_str(),runner.c_str(),"--prepare",(char*)nullptr);throw std::runtime_error("Cannot prepare runtime");}catch(const std::exception&e){std::cerr<<e.what()<<'\n';_exit(127);}}
    if(preparation.pid<0)throw std::runtime_error("Cannot fork runtime preparation");
    preparation.establish_group();
    int status=0;while(!interrupted&&!signals.cancelled()&&!preparation.reap(status,WNOHANG))signals.wait_event();
    if(interrupted||signals.cancelled()){preparation.stop();return 1;}
    return status>=0&&WIFEXITED(status)?WEXITSTATUS(status):1;
}
static void open_settings_terminal(const string& cmd){
    auto exe=fs::canonical("/proc/self/exe").string();
    string term=env("IOQL_TERMINAL");
    if(!term.empty())execlp(term.c_str(),term.c_str(),"-e",exe.c_str(),cmd.c_str(),(char*)nullptr);
    else {
        for(const char* t:{"x-terminal-emulator","st","kitty","alacritty","konsole","xterm"})
            execlp(t,t,"-e",exe.c_str(),cmd.c_str(),(char*)nullptr);
        execlp("gnome-terminal","gnome-terminal","--",exe.c_str(),cmd.c_str(),(char*)nullptr);
    }
    throw std::runtime_error("Open a terminal and run ioql "+cmd);
}
int main(int argc,char** argv){try{
    if(!fs::path(home).is_absolute()||home=="/")throw std::runtime_error("HOME must be an absolute non-root path");
    validate_path(state.string(),"Config directory");validate_path(cache.string(),"Cache directory");
    validate_path(env("XDG_DATA_HOME",home+"/.local/share"),"Data directory");
    // dmenu or another GUI launcher may leave standard descriptors closed.
    for(int i=0;i<3;++i){if(fcntl(i,F_GETFD)<0&&errno==EBADF){int fd=open("/dev/null",O_RDWR);if(fd<0)throw std::runtime_error("Cannot open /dev/null");if(fd!=i){if(dup2(fd,i)<0){close(fd);throw std::runtime_error("Cannot establish standard descriptors");}close(fd);}}}
    original_umask=umask(0077);signal(SIGCHLD,SIG_DFL);signal(SIGPIPE,SIG_IGN);struct sigaction sa{};sa.sa_handler=on_signal;sigemptyset(&sa.sa_mask);sigaction(SIGTERM,&sa,nullptr);sigaction(SIGINT,&sa,nullptr);sigaction(SIGHUP,&sa,nullptr);sa.sa_handler=on_resize;sigaction(SIGWINCH,&sa,nullptr);
    string cmd=argc>1?argv[1]:"";if(argc>2)throw std::runtime_error("Too many arguments");
    if(cmd=="--version"||cmd=="-V"){std::cout<<"IOQL " IOQL_VERSION "\n";return 0;}
    if(cmd=="--help"||cmd=="-h"){std::cout<<"IOQL " IOQL_VERSION "\nUsage: ioql [--settings|--check|--prepare|--compat-report|--version]\nFirst launch configures the saved account and scheduling. Later launches need no terminal.\n";return 0;}
    if(!cmd.empty()&&cmd!="--settings"&&cmd!="--launch"&&cmd!="--check"&&cmd!="--prepare"&&cmd!="--compat-report")throw std::runtime_error("Unknown option; see --help");
    Config c;string load_error;
    try{c.load();}catch(const std::exception& e){
        if(cmd!="--settings")throw;
        c=Config{};load_error="Config invalid; defaults loaded: "+string(e.what());
    }
    if(cmd=="--prepare")return prepare_runtime(c);
    if(cmd=="--compat-report"){
        c.validate();configure_runtime(c);
        auto runner=host_runner();execl(runner.c_str(),runner.c_str(),"--compat-report",(char*)nullptr);
        throw std::runtime_error("Cannot run compatibility report: "+string(std::strerror(errno)));
    }
    if(cmd=="--check"){
        c.validate();configure_runtime(c);
        if(access(c.executable().c_str(),X_OK)!=0)throw std::runtime_error("Game executable not found: "+display_path(c.executable().string()));
        std::cout<<"Game executable: present\n"<<std::flush;
        auto runner=host_runner();execl(runner.c_str(),runner.c_str(),"--check",(char*)nullptr);
        throw std::runtime_error("Cannot run dependency check: "+string(std::strerror(errno)));
    }
    const bool setup=c.account.empty();
    if(setup||cmd=="--settings"){
        if(!isatty(0)||!isatty(1))open_settings_terminal(cmd=="--settings"?"--settings":"--launch");
        if(!settings(c,cmd!="--settings",load_error))return 0;
        if(cmd=="--settings")return 0;
        std::cout<<"Preparing runtime...\n"<<std::flush;
        if(int result=prepare_runtime(c);result!=0){
            std::cerr<<"Preparation failed. Run ioql --settings or ioql --prepare.\n";
            return result;
        }
        // Detach from the first-run terminal.
        auto exe=fs::canonical("/proc/self/exe").string();
        int detached[2];if(pipe2(detached,O_CLOEXEC)!=0)throw std::runtime_error("Cannot create detach pipe");
        pid_t child=fork();if(child<0){close(detached[0]);close(detached[1]);throw std::runtime_error("Cannot detach launcher");}
        if(child>0){
            close(detached[1]);char ack=0;ssize_t got;do{got=read(detached[0],&ack,1);}while(got<0&&errno==EINTR);close(detached[0]);
            if(got!=1||ack!='D')throw std::runtime_error("Cannot detach launcher");
            return 0;
        }
        close(detached[0]);if(setsid()<0)_exit(1);
        int null=open("/dev/null",O_RDWR);if(null<0)_exit(1);
        if(dup2(null,0)<0||dup2(null,1)<0||dup2(null,2)<0)_exit(1);
        if(null>2)close(null);
        const char ack='D';if(write(detached[1],&ack,1)!=1)_exit(1);close(detached[1]);
        execl(exe.c_str(),exe.c_str(),"--launch",(char*)nullptr);_exit(127);
    }
    SessionLock lock;private_dir(cache);
    // Store launch errors even when invoked from dmenu. Normal terminal launches
    // keep stderr visible; headless launches use the launcher log.
    if(!isatty(2))redirect_output(cache/"launcher.log");
    managed_game(c);return 0;
}catch(const std::exception&e){std::cerr<<"ioql: "<<e.what()<<'\n';return 1;}}
