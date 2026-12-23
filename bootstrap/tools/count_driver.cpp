// macOS compiler launcher. The child is the real, unmodified compiler.
// Its PID remains waitable until the accounting snapshot is complete.
#include <sys/resource.h>
#include <sys/wait.h>
#include <libproc.h>
#include <spawn.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>

extern char** environ;

int main(const int argc,char** argv) {
    if (argc<2) return 120;
    std::string output{};
    for (int i=2;i+1<argc;++i) {
        if (std::strcmp(argv[i],"-o")==0) output=argv[i+1];
    }
    if (output.empty()) return 121;
    output+=".counter";
    pid_t child{};
    const int rc=posix_spawn(&child,argv[1],nullptr,nullptr,argv+1,environ);
    if (rc) {
        std::fprintf(stderr,"compiler spawn failed %d\n",rc);
        return 122;
    }
    siginfo_t info{};
    int result{};
    do {
        result=waitid(P_PID,static_cast<id_t>(child),&info,WEXITED|WNOWAIT);
    } while (result<0 && errno==EINTR);
    rusage_info_v4 counters{};
    const int probe=proc_pid_rusage(child,RUSAGE_INFO_V4,reinterpret_cast<rusage_info_t*>(&counters));
    const int reason=errno;
    int status{};
    pid_t finished{};
    do {
        finished=waitpid(child,&status,0);
    } while (finished<0 && errno==EINTR);
    if (finished!=child || !WIFEXITED(status)) return 123;
    if (WEXITSTATUS(status)) return WEXITSTATUS(status);
    if (result || probe || !counters.ri_instructions || !counters.ri_cycles) {
        std::fprintf(stderr,"no accounting for %d, wait %d probe %d errno %d\n",
                     child,result,probe,reason);
        return 124;
    }
    const int file=open(output.c_str(),O_CREAT|O_EXCL|O_WRONLY,0600);
    if (file<0) return 125;
    const int written=dprintf(file,"%d %llu %llu %llu %llu %llu %llu %llu\n",
        child,counters.ri_instructions,counters.ri_cycles,counters.ri_user_time,
        counters.ri_system_time,counters.ri_child_user_time,counters.ri_child_system_time,
        counters.ri_runnable_time);
    const int closed=close(file);
    if (written<=0 || closed) return 126;
    return 0;
}
