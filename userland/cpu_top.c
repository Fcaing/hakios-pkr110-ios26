#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/arm/thread_status.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <unistd.h>

extern int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize);
extern int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);
extern int proc_name(int pid, void *buffer, uint32_t buffersize);
extern kern_return_t mach_vm_read_overwrite(vm_map_t target_task, mach_vm_address_t address,
    mach_vm_size_t size, mach_vm_address_t data, mach_vm_size_t *outsize);

#define PROC_ALL_PIDS           1
#define PROC_PIDTASKINFO        4
#define PROC_PIDTHREADINFO      5
#define PROC_PIDLISTTHREADS     6
#define PROC_PIDREGIONPATHINFO  8
#define PROC_PIDTHREADID64INFO  15
#define PROC_PIDLISTTHREADIDS   28

struct proc_taskinfo {
    uint64_t pti_virtual_size, pti_resident_size;
    uint64_t pti_total_user, pti_total_system;
    uint64_t pti_threads_user, pti_threads_system;
    int32_t pti_policy, pti_faults, pti_pageins, pti_cow_faults, pti_messages_sent;
    int32_t pti_messages_received, pti_syscalls_mach, pti_syscalls_unix, pti_csw;
    int32_t pti_threadnum, pti_numrunning, pti_priority;
};

struct proc_threadinfo {
    uint64_t pth_user_time, pth_system_time;
    int32_t pth_cpu_usage, pth_policy, pth_run_state, pth_flags, pth_sleep_time;
    int32_t pth_curpri, pth_priority, pth_maxpriority;
    char pth_name[64];
};

struct pentry {
    int pid;
    char name[64];
    uint64_t u0, s0, u1, s1;
    int32_t thr;
    int32_t csw0, csw1;
};

struct tentry {
    uint64_t tid;
    char name[64];
    uint64_t u0, s0, u1, s1;
    int32_t state, curpri, pri;
};

struct region_path_raw {
    uint32_t prinfo_raw[20];
    uint64_t pri_address;
    uint64_t pri_size;
    uint32_t vi_stat_raw[34]; /* vnode_info is 136 bytes; align to MAXPATHLEN */
    char vip_path[MAXPATHLEN];
};

static int run_sample(int pid) {
    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = task_for_pid(mach_task_self(), pid, &task);
    if (kr != KERN_SUCCESS) {
        printf("task_for_pid(%d) failed: %d (0x%x)\n", pid, kr, kr);
        return 1;
    }
    thread_act_array_t thrs = NULL;
    mach_msg_type_number_t nthr = 0;
    kr = task_threads(task, &thrs, &nthr);
    if (kr != KERN_SUCCESS) {
        printf("task_threads failed: %d\n", kr);
        return 1;
    }
    printf("SAMPLE pid=%d nthr=%u\n", pid, nthr);
    for (int s = 0; s < 5; s++) {
        printf("--- snap %d ---\n", s);
        for (mach_msg_type_number_t i = 0; i < nthr; i++) {
            arm_thread_state64_t st;
            mach_msg_type_number_t cnt = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(thrs[i], ARM_THREAD_STATE64, (thread_state_t)&st, &cnt) != KERN_SUCCESS) continue;
            uint64_t pc = (uint64_t)st.__opaque_pc & 0x0000007fffffffffULL;
            uint64_t lr = (uint64_t)st.__opaque_lr & 0x0000007fffffffffULL;
            uint64_t fp = (uint64_t)st.__opaque_fp & 0x0000007fffffffffULL;
            /* skip threads parked in kernel/idle if we want all or print nonzero/running */
            thread_basic_info_data_t bi;
            mach_msg_type_number_t bcnt = THREAD_BASIC_INFO_COUNT;
            int run_st = -1, cpu_pct = 0;
            if (thread_info(thrs[i], THREAD_BASIC_INFO, (thread_info_t)&bi, &bcnt) == KERN_SUCCESS) {
                run_st = bi.run_state;
                cpu_pct = bi.cpu_usage;
            }
            if (cpu_pct < 50 && run_st != TH_STATE_RUNNING && s > 0) continue;
            printf("  thr[%u] state=%d cpu=%d pc=0x%llx lr=0x%llx fp=0x%llx\n",
                   i, run_st, cpu_pct, (unsigned long long)pc, (unsigned long long)lr, (unsigned long long)fp);
            for (int f = 0; f < 10 && fp >= 0x100000000ULL; f++) {
                uint64_t frame[2] = {0, 0};
                mach_vm_size_t outsz = 0;
                if (mach_vm_read_overwrite(task, fp, sizeof(frame), (mach_vm_address_t)frame, &outsz) != KERN_SUCCESS || outsz != sizeof(frame))
                    break;
                uint64_t ret = frame[1] & 0x0000007fffffffffULL;
                printf("    bt[%d] = 0x%llx\n", f, (unsigned long long)ret);
                uint64_t next_fp = frame[0] & 0x0000007fffffffffULL;
                if (next_fp <= fp) break;
                fp = next_fp;
            }
        }
        usleep(100000);
    }
    return 0;
}

static double ticks_to_ms(uint64_t ticks, const mach_timebase_info_data_t *tb) {
    return ((double)ticks * (double)tb->numer / (double)tb->denom) / 1e6;
}

static int cmp_proc(const void *a, const void *b) {
    const struct pentry *pa = a, *pb = b;
    uint64_t da = (pa->u1 >= pa->u0 ? pa->u1 - pa->u0 : 0) + (pa->s1 >= pa->s0 ? pa->s1 - pa->s0 : 0);
    uint64_t db = (pb->u1 >= pb->u0 ? pb->u1 - pb->u0 : 0) + (pb->s1 >= pb->s0 ? pb->s1 - pb->s0 : 0);
    if (db > da) return 1;
    if (db < da) return -1;
    return 0;
}

static int cmp_thr(const void *a, const void *b) {
    const struct tentry *ta = a, *tb = b;
    uint64_t da = (ta->u1 >= ta->u0 ? ta->u1 - ta->u0 : 0) + (ta->s1 >= ta->s0 ? ta->s1 - ta->s0 : 0);
    uint64_t db = (tb->u1 >= tb->u0 ? tb->u1 - tb->u0 : 0) + (tb->s1 >= tb->s0 ? tb->s1 - tb->s0 : 0);
    if (db > da) return 1;
    if (db < da) return -1;
    return 0;
}

static int run_threads(int pid, int secs) {
    uint64_t tids[512];
    struct tentry ents[512];
    int n = 0;

    int bytes = proc_pidinfo(pid, PROC_PIDLISTTHREADIDS, 0, tids, sizeof(tids));
    int flavor_list = PROC_PIDLISTTHREADIDS, flavor_info = PROC_PIDTHREADID64INFO;
    if (bytes <= 0) {
        bytes = proc_pidinfo(pid, PROC_PIDLISTTHREADS, 0, tids, sizeof(tids));
        flavor_list = PROC_PIDLISTTHREADS;
        flavor_info = PROC_PIDTHREADINFO;
    }
    if (bytes <= 0) {
        fprintf(stderr, "proc_pidinfo thread list failed for pid=%d\n", pid);
        return 1;
    }
    int count = bytes / (int)sizeof(uint64_t);
    for (int i = 0; i < count && n < 512; i++) {
        struct proc_threadinfo ti;
        memset(&ti, 0, sizeof(ti));
        if (proc_pidinfo(pid, flavor_info, tids[i], &ti, sizeof(ti)) == (int)sizeof(ti)) {
            ents[n].tid = tids[i];
            memcpy(ents[n].name, ti.pth_name, 63);
            ents[n].name[63] = '\0';
            ents[n].u0 = ti.pth_user_time;
            ents[n].s0 = ti.pth_system_time;
            ents[n].u1 = ti.pth_user_time;
            ents[n].s1 = ti.pth_system_time;
            ents[n].state = ti.pth_run_state;
            ents[n].curpri = ti.pth_curpri;
            ents[n].pri = ti.pth_priority;
            n++;
        }
    }

    sleep((unsigned int)secs);

    uint64_t tids2[512];
    int bytes2 = proc_pidinfo(pid, flavor_list, 0, tids2, sizeof(tids2));
    int count2 = bytes2 > 0 ? bytes2 / (int)sizeof(uint64_t) : 0;
    for (int i = 0; i < count2; i++) {
        struct proc_threadinfo ti;
        memset(&ti, 0, sizeof(ti));
        if (proc_pidinfo(pid, flavor_info, tids2[i], &ti, sizeof(ti)) != (int)sizeof(ti)) continue;
        int found = -1;
        for (int j = 0; j < n; j++) {
            if (ents[j].tid == tids2[i]) { found = j; break; }
        }
        if (found < 0 && n < 512) {
            found = n++;
            memset(&ents[found], 0, sizeof(ents[found]));
            ents[found].tid = tids2[i];
        }
        if (found >= 0) {
            if (ti.pth_name[0]) {
                memcpy(ents[found].name, ti.pth_name, 63);
                ents[found].name[63] = '\0';
            }
            ents[found].u1 = ti.pth_user_time;
            ents[found].s1 = ti.pth_system_time;
            ents[found].state = ti.pth_run_state;
            ents[found].curpri = ti.pth_curpri;
            ents[found].pri = ti.pth_priority;
        }
    }

    qsort(ents, (size_t)n, sizeof(ents[0]), cmp_thr);
    char pname[64] = {0};
    proc_name(pid, pname, sizeof(pname));
    printf("THREADS pid=%d (%s) window=%ds count=%d\n", pid, pname, secs, n);
    printf("%-10s %9s %9s %9s %6s %5s %5s %s\n", "TID", "TOTAL_MS", "USER_MS", "SYS_MS", "STATE", "CURP", "PRI", "NAME");
    for (int i = 0; i < n && i < 20; i++) {
        double du = (double)(ents[i].u1 >= ents[i].u0 ? ents[i].u1 - ents[i].u0 : 0) / 1e6;
        double ds = (double)(ents[i].s1 >= ents[i].s0 ? ents[i].s1 - ents[i].s0 : 0) / 1e6;
        if (i >= 10 && du + ds < 1.0) break;
        printf("0x%-8llx %9.1f %9.1f %9.1f %6d %5d %5d %s\n",
               (unsigned long long)ents[i].tid, du + ds, du, ds,
               ents[i].state, ents[i].curpri, ents[i].pri,
               ents[i].name[0] ? ents[i].name : "-");
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "--dladdr") == 0) {
        for (int i = 2; i < argc; i++) {
            uint64_t a = strtoull(argv[i], NULL, 0);
            Dl_info di;
            memset(&di, 0, sizeof(di));
            if (dladdr((const void *)(uintptr_t)a, &di)) {
                printf("0x%llx -> %s (+0x%llx) : %s (+0x%llx)\n",
                       (unsigned long long)a,
                       di.dli_fname ? di.dli_fname : "?",
                       (unsigned long long)(a - (uint64_t)(uintptr_t)di.dli_fbase),
                       di.dli_sname ? di.dli_sname : "?",
                       di.dli_saddr ? (unsigned long long)(a - (uint64_t)(uintptr_t)di.dli_saddr) : 0ULL);
            } else {
                printf("0x%llx -> unresolved\n", (unsigned long long)a);
            }
        }
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "--sample") == 0) {
        return run_sample(atoi(argv[2]));
    }
    if (argc >= 3 && strcmp(argv[1], "--threads") == 0) {
        int pid = atoi(argv[2]);
        int secs = argc >= 4 ? atoi(argv[3]) : 10;
        return run_threads(pid, secs > 0 ? secs : 10);
    }
    int secs = (argc >= 2) ? atoi(argv[1]) : 12;
    if (secs <= 0) secs = 12;

    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);

    int pids[1024];
    struct pentry ents[1024];
    int n = 0;

    int bytes = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof(pids));
    int count = bytes > 0 ? bytes / (int)sizeof(int) : 0;
    for (int i = 0; i < count && n < 1024; i++) {
        if (pids[i] <= 0) continue;
        struct proc_taskinfo ti;
        memset(&ti, 0, sizeof(ti));
        if (proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) == (int)sizeof(ti)) {
            ents[n].pid = pids[i];
            memset(ents[n].name, 0, sizeof(ents[n].name));
            proc_name(pids[i], ents[n].name, sizeof(ents[n].name));
            ents[n].u0 = ti.pti_total_user;
            ents[n].s0 = ti.pti_total_system;
            ents[n].u1 = ti.pti_total_user;
            ents[n].s1 = ti.pti_total_system;
            ents[n].thr = ti.pti_threadnum;
            ents[n].csw0 = ti.pti_csw;
            ents[n].csw1 = ti.pti_csw;
            n++;
        }
    }

    sleep((unsigned int)secs);

    int pids2[1024];
    int bytes2 = proc_listpids(PROC_ALL_PIDS, 0, pids2, sizeof(pids2));
    int count2 = bytes2 > 0 ? bytes2 / (int)sizeof(int) : 0;
    for (int i = 0; i < count2; i++) {
        if (pids2[i] <= 0) continue;
        struct proc_taskinfo ti;
        memset(&ti, 0, sizeof(ti));
        if (proc_pidinfo(pids2[i], PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) != (int)sizeof(ti)) continue;
        int found = -1;
        for (int j = 0; j < n; j++) {
            if (ents[j].pid == pids2[i]) { found = j; break; }
        }
        if (found < 0 && n < 1024) {
            found = n++;
            memset(&ents[found], 0, sizeof(ents[found]));
            ents[found].pid = pids2[i];
            proc_name(pids2[i], ents[found].name, sizeof(ents[found].name));
        }
        if (found >= 0) {
            ents[found].u1 = ti.pti_total_user;
            ents[found].s1 = ti.pti_total_system;
            ents[found].thr = ti.pti_threadnum;
            ents[found].csw1 = ti.pti_csw;
        }
    }

    qsort(ents, (size_t)n, sizeof(ents[0]), cmp_proc);
    printf("CPU_TOP window=%ds timebase=%u/%u procs=%d\n", secs, tb.numer, tb.denom, n);
    printf("%-6s %-22s %9s %9s %9s %7s %4s\n", "PID", "NAME", "TOTAL_MS", "USER_MS", "SYS_MS", "DCSW", "THR");
    for (int i = 0; i < n && i < 18; i++) {
        uint64_t du = ents[i].u1 >= ents[i].u0 ? ents[i].u1 - ents[i].u0 : 0;
        uint64_t ds = ents[i].s1 >= ents[i].s0 ? ents[i].s1 - ents[i].s0 : 0;
        double ums = ticks_to_ms(du, &tb);
        double sms = ticks_to_ms(ds, &tb);
        int32_t dcsw = ents[i].csw1 - ents[i].csw0;
        printf("%-6d %-22s %9.1f %9.1f %9.1f %7d %4d\n",
               ents[i].pid, ents[i].name[0] ? ents[i].name : "?",
               ums + sms, ums, sms, dcsw, ents[i].thr);
    }
    return 0;
}
