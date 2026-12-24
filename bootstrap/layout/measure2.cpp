// Compiler launcher for judge2.py: spawns the real compiler and, once it has exited but before it
// is reaped, writes its rusage_info_v6 counters to <-o argument>.counter as one line:
//   pid instructions cycles p_instructions p_cycles user_time system_time user_ptime
//   runnable_time pageins energy_nj start_abstime exit_abstime
// p_ counts are those on performance cores; times are as the kernel reports them.
#include <sys/resource.h>
#include <sys/wait.h>
#include <libproc.h>
#include <spawn.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

extern char** environ;

int main(const int argc,char** argv) {
    if (argc<2) return 120;
    std::string output{};
    for (int i=2;i+1<argc;++i)
        if (std::strcmp(argv[i],"-o")==0) output=argv[i+1];
    if (output.empty()) return 121;
    output+=".counter";
    pid_t child{};
    if (posix_spawn(&child,argv[1],nullptr,nullptr,argv+1,environ)) return 122;
    siginfo_t info{};
    int waited{};
    do { waited=waitid(P_PID,static_cast<id_t>(child),&info,WEXITED|WNOWAIT); } while (waited<0 && errno==EINTR);
    rusage_info_v6 r{};
    const int probe=proc_pid_rusage(child,RUSAGE_INFO_V6,reinterpret_cast<rusage_info_t*>(&r));
    int status{};
    pid_t done{};
    do { done=waitpid(child,&status,0); } while (done<0 && errno==EINTR);
    if (done!=child || !WIFEXITED(status)) return 123;
    if (WEXITSTATUS(status)) return WEXITSTATUS(status);
    if (waited || probe || !r.ri_instructions || !r.ri_cycles) return 124;
    const int file=open(output.c_str(),O_CREAT|O_EXCL|O_WRONLY,0600);
    if (file<0) return 125;
    const int written=dprintf(file,"%d %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",child,
        r.ri_instructions,r.ri_cycles,r.ri_pinstructions,r.ri_pcycles,r.ri_user_time,r.ri_system_time,
        r.ri_user_ptime,r.ri_runnable_time,r.ri_pageins,r.ri_energy_nj,r.ri_proc_start_abstime,r.ri_proc_exit_abstime);
    if (written<=0 || close(file)) return 126;
    return 0;
}
