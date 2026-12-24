// Compiler launcher for tally.py: spawns the real compiler and, once it has exited but before it
// is reaped, writes its rusage_info_v6 counters to <-o argument>.counter as one line:
//   pid instructions cycles p_instructions p_cycles user_time system_time user_ptime
//   runnable_time pageins energy_nj start_abstime exit_abstime busy_ticks all_ticks
// busy_ticks and all_ticks are the whole machine's processor ticks (all cores) between the spawn
// and the exit: what else ran beside the compiler.
// p_ counts are those on performance cores; times are as the kernel reports them.
#include <mach/mach.h>
#include <mach/processor_info.h>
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

static void ticks(unsigned long long& busy,unsigned long long& all) {
    natural_t count{}; processor_info_array_t info{}; mach_msg_type_number_t size{};
    busy=all=0;
    if (host_processor_info(mach_host_self(),PROCESSOR_CPU_LOAD_INFO,&count,&info,&size)!=KERN_SUCCESS) return;
    const processor_cpu_load_info_t load=reinterpret_cast<processor_cpu_load_info_t>(info);
    for (natural_t i=0;i<count;++i) {
        const unsigned* t=load[i].cpu_ticks;
        busy+=t[CPU_STATE_USER]+t[CPU_STATE_SYSTEM]+t[CPU_STATE_NICE];
        all+=t[CPU_STATE_USER]+t[CPU_STATE_SYSTEM]+t[CPU_STATE_NICE]+t[CPU_STATE_IDLE];
    }
    vm_deallocate(mach_task_self(),reinterpret_cast<vm_address_t>(info),size*sizeof(int));
}

int main(const int argc,char** argv) {
    if (argc<2) return 120;
    std::string output{};
    for (int i=2;i+1<argc;++i)
        if (std::strcmp(argv[i],"-o")==0) output=argv[i+1];
    if (output.empty()) return 121;
    output+=".counter";
    unsigned long long b0{},a0{},b1{},a1{};
    ticks(b0,a0);
    pid_t child{};
    if (posix_spawn(&child,argv[1],nullptr,nullptr,argv+1,environ)) return 122;
    siginfo_t info{};
    int waited{};
    do { waited=waitid(P_PID,static_cast<id_t>(child),&info,WEXITED|WNOWAIT); } while (waited<0 && errno==EINTR);
    ticks(b1,a1);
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
    const int written=dprintf(file,"%d %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",child,
        r.ri_instructions,r.ri_cycles,r.ri_pinstructions,r.ri_pcycles,r.ri_user_time,r.ri_system_time,
        r.ri_user_ptime,r.ri_runnable_time,r.ri_pageins,r.ri_energy_nj,r.ri_proc_start_abstime,r.ri_proc_exit_abstime,b1-b0,a1-a0);
    if (written<=0 || close(file)) return 126;
    return 0;
}
