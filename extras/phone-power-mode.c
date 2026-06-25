#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define STATE_FILE "/tmp/phone-power-mode-state"
#define CGROUP_DIR "/sys/fs/cgroup/phone-sleep-throttle"
#define CGROUP_PROCS CGROUP_DIR "/cgroup.procs"

static bool read_file(const char *path, char *buf, size_t len) {
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    if (!fgets(buf, len, f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    buf[strcspn(buf, "\r\n")] = '\0';
    return true;
}

static bool write_file(const char *path, const char *value) {
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    bool ok = fprintf(f, "%s\n", value) > 0;
    fclose(f);
    return ok;
}

static void save_one(FILE *state, const char *path) {
    char value[256];
    if (read_file(path, value, sizeof(value)))
        fprintf(state, "F\t%s\t%s\n", path, value);
}

static bool write_pid_file(const char *path, pid_t pid) {
    FILE *f = fopen(path, "w");
    if (!f)
        return false;
    bool ok = fprintf(f, "%ld\n", (long)pid) > 0;
    fclose(f);
    return ok;
}

static long lowest_available_freq(const char *dir) {
    char path[PATH_MAX];
    char buf[1024];
    snprintf(path, sizeof(path), "%s/scaling_available_frequencies", dir);
    if (read_file(path, buf, sizeof(buf))) {
        long best = LONG_MAX;
        char *p = buf;
        while (*p) {
            while (*p && !isdigit((unsigned char)*p))
                p++;
            if (!*p)
                break;
            char *end = p;
            long v = strtol(p, &end, 10);
            if (v > 0 && v < best)
                best = v;
            p = end;
        }
        if (best != LONG_MAX)
            return best;
    }

    snprintf(path, sizeof(path), "%s/cpuinfo_min_freq", dir);
    if (read_file(path, buf, sizeof(buf)))
        return strtol(buf, NULL, 10);
    snprintf(path, sizeof(path), "%s/scaling_min_freq", dir);
    if (read_file(path, buf, sizeof(buf)))
        return strtol(buf, NULL, 10);
    return 0;
}

static void each_cpu(void (*fn)(const char *cpu, const char *cpufreq, FILE *state), FILE *state) {
    DIR *d = opendir("/sys/devices/system/cpu");
    if (!d)
        return;
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (strncmp(ent->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)ent->d_name[3]))
            continue;
        char cpu[PATH_MAX];
        char cpufreq[PATH_MAX];
        snprintf(cpu, sizeof(cpu), "/sys/devices/system/cpu/%s", ent->d_name);
        snprintf(cpufreq, sizeof(cpufreq), "%s/cpufreq", cpu);
        fn(cpu, access(cpufreq, F_OK) == 0 ? cpufreq : NULL, state);
    }
    closedir(d);
}

static void save_cpu(const char *cpu, const char *cpufreq, FILE *state) {
    char path[PATH_MAX];
    (void)cpu;
    if (!cpufreq)
        return;
    snprintf(path, sizeof(path), "%s/scaling_governor", cpufreq);
    save_one(state, path);
    snprintf(path, sizeof(path), "%s/scaling_min_freq", cpufreq);
    save_one(state, path);
    snprintf(path, sizeof(path), "%s/scaling_max_freq", cpufreq);
    save_one(state, path);
}

static void throttle_cpu(const char *cpu, const char *cpufreq, FILE *state) {
    (void)state;
    (void)cpu;
    char path[PATH_MAX];
    char value[64];
    long low = cpufreq ? lowest_available_freq(cpufreq) : 0;

    if (cpufreq) {
        snprintf(path, sizeof(path), "%s/scaling_governor", cpufreq);
        write_file(path, "powersave");
        if (low > 0) {
            snprintf(value, sizeof(value), "%ld", low);
            snprintf(path, sizeof(path), "%s/scaling_max_freq", cpufreq);
            write_file(path, value);
            snprintf(path, sizeof(path), "%s/scaling_min_freq", cpufreq);
            write_file(path, value);
        }
    }
}

static bool read_proc_uid(pid_t pid, uid_t *uid) {
    char path[PATH_MAX];
    char line[256];
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "Uid:", 4) == 0) {
            unsigned long real_uid = 0;
            fclose(f);
            if (sscanf(line, "Uid:\t%lu", &real_uid) == 1) {
                *uid = (uid_t)real_uid;
                return true;
            }
            return false;
        }
    }
    fclose(f);
    return false;
}

static bool read_proc_comm(pid_t pid, char *comm, size_t len) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/proc/%ld/comm", (long)pid);
    return read_file(path, comm, len);
}

static bool skip_process(pid_t pid, const char *comm) {
    if (pid <= 1 || pid == getpid() || pid == getppid())
        return true;
    return strcmp(comm, "button-wheel") == 0 ||
           strcmp(comm, "sshd") == 0 ||
           strcmp(comm, "dropbear") == 0 ||
           strcmp(comm, "phone-power-mod") == 0 ||
           strcmp(comm, "phone-power-mode") == 0;
}

static uid_t target_uid(void) {
    struct passwd *pw = getpwnam("aridlin");
    return pw ? pw->pw_uid : 10000;
}

static bool cgroup_available(void) {
    char controllers[512];
    return read_file("/sys/fs/cgroup/cgroup.controllers", controllers, sizeof(controllers)) &&
           strstr(controllers, "cpu") != NULL;
}

static bool setup_cgroup(void) {
    if (!cgroup_available())
        return false;
    mkdir(CGROUP_DIR, 0755);
    write_file("/sys/fs/cgroup/cgroup.subtree_control", "+cpu");
    write_file(CGROUP_DIR "/cpu.max", "5000 100000");
    write_file(CGROUP_DIR "/cpu.weight", "1");
    return true;
}

static void throttle_processes(FILE *state) {
    DIR *d = opendir("/proc");
    if (!d)
        return;
    uid_t uid = target_uid();
    bool have_cgroup = setup_cgroup();
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (!isdigit((unsigned char)ent->d_name[0]))
            continue;
        pid_t pid = (pid_t)strtol(ent->d_name, NULL, 10);
        uid_t proc_uid = 0;
        char comm[128] = "";
        if (!read_proc_uid(pid, &proc_uid) || proc_uid != uid)
            continue;
        if (!read_proc_comm(pid, comm, sizeof(comm)))
            continue;
        if (skip_process(pid, comm))
            continue;
        errno = 0;
        int old_nice = getpriority(PRIO_PROCESS, pid);
        if (errno == 0)
            fprintf(state, "N\t%ld\t%d\n", (long)pid, old_nice);
        setpriority(PRIO_PROCESS, pid, 19);
        if (have_cgroup) {
            if (write_pid_file(CGROUP_PROCS, pid))
                fprintf(state, "C\t%ld\n", (long)pid);
        }
    }
    closedir(d);
}

static void restore_cgroup(void) {
    FILE *f = fopen(CGROUP_PROCS, "r");
    if (f) {
        long pid = 0;
        while (fscanf(f, "%ld", &pid) == 1)
            write_pid_file("/sys/fs/cgroup/cgroup.procs", (pid_t)pid);
        fclose(f);
    }
    rmdir(CGROUP_DIR);
}

static int sleep_mode(void) {
    FILE *state = fopen(STATE_FILE, "w");
    if (!state) {
        fprintf(stderr, "phone-power-mode: open %s: %s\n", STATE_FILE, strerror(errno));
        return 1;
    }
    each_cpu(save_cpu, state);
    throttle_processes(state);
    fclose(state);
    each_cpu(throttle_cpu, NULL);
    return 0;
}

static int wake_mode(void) {
    FILE *state = fopen(STATE_FILE, "r");
    restore_cgroup();
    if (!state)
        return 0;

    char path[PATH_MAX];
    char value[256];
    char type = '\0';
    long pid = 0;
    int nice_value = 0;
    while (fscanf(state, " %c", &type) == 1) {
        if (type == 'F' && fscanf(state, "\t%4095s\t%255s", path, value) == 2) {
            write_file(path, value);
        } else if (type == 'N' && fscanf(state, "\t%ld\t%d", &pid, &nice_value) == 2) {
            setpriority(PRIO_PROCESS, (pid_t)pid, nice_value);
        } else if (type == 'C' && fscanf(state, "\t%ld", &pid) == 1) {
            write_pid_file("/sys/fs/cgroup/cgroup.procs", (pid_t)pid);
        } else {
            char discard[512];
            fgets(discard, sizeof(discard), state);
        }
    }
    fclose(state);
    unlink(STATE_FILE);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: phone-power-mode sleep|wake\n");
        return 2;
    }
    if (strcmp(argv[1], "sleep") == 0)
        return sleep_mode();
    if (strcmp(argv[1], "wake") == 0)
        return wake_mode();
    fprintf(stderr, "phone-power-mode: unknown mode: %s\n", argv[1]);
    return 2;
}
