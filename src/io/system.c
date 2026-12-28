/* Copy all libuv snapshots into the selected Landmark arena before releasing
 * provider storage. These synchronous calls run only on the owner loop. */
#include <limits.h>
#include <lmk/values.h>
#include <string.h>
#include <unistd.h>

/* Unix installations may link an older system libuv than the SDK headers.
 * Optional queries must not break unrelated programs at link time. */
#if !defined(__APPLE__) && defined(__GNUC__)
#pragma weak uv_available_parallelism
#pragma weak uv_get_available_memory
#pragma weak uv_os_get_passwd2
#pragma weak uv_os_get_group
#pragma weak uv_os_free_group
#pragma weak uv_metrics_info
#pragma weak uv_thread_getcpu
#pragma weak uv_thread_getpriority
#pragma weak uv_thread_setpriority
#pragma weak uv_thread_getaffinity
#pragma weak uv_thread_setaffinity
#pragma weak uv_cpumask_size
#define AVAILABLE(fn) ((fn) != NULL)
#else
#define AVAILABLE(fn) true
#endif

struct lm_Host {
    union {
        struct {
            lmk_String name, address, mask;
            lmk_Array mac;
            bool local;
        } net;
        struct {
            lmk_String model;
            int speed;
            struct uv_cpu_times_s time;
        } cpu;
        struct {
            lmk_String name, home, shell;
            uint64_t uid, gid;
            lmk_Array members;
        } user;
        struct {
            lmk_String name, value;
        } env;
        uv_rusage_t usage;
        uv_metrics_t metrics;
    };
};

static lm_Host *record(void) {
    lm_Host *item = lm_new_block(sizeof(*item));
    *item = (lm_Host){0};
    return item;
}

static lm_Host *snapshot(lm_Host *const *self) {
    if (!self || !*self)
        lm_fail("Unassigned system snapshot");
    return *self;
}

static lmk_String copy_text(const char *s) { return s ? lm_text(s, strlen(s)) : (lmk_String){0}; }

static const char *argument(lmk_String s) {
    if (!s.length || memchr(s.data, 0, s.length)) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    return (const char *)lm_text((const char *)s.data, s.length).data;
}

/* Most name APIs report a required capacity on ENOBUFS. uv_exepath may
 * instead return a truncated success, so also retry a completely full buffer.
 */
static lmk_String name_of(int (*read_name)(char *, size_t *)) {
    char small[512];
    size_t capacity = sizeof small;
    for (;;) {
        char *buffer = capacity == sizeof small ? small : lm_new_block(capacity);
        size_t n = capacity;
        lm_environment_lock();
        int status = read_name(buffer, &n);
        lm_environment_unlock();
        if (!status && n < capacity - 1)
            return lm_text(buffer, n);
        if (status && status != UV_ENOBUFS) {
            lm_uv_error(status);
            return (lmk_String){0};
        }
        if (capacity >= 1048576) {
            lm_uv_error(UV_ENOBUFS);
            return (lmk_String){0};
        }
        capacity *= 2;
    }
}

lmk_String lm_cwd(void) { return name_of(uv_cwd); }
lmk_String lm_executable(void) { return name_of(uv_exepath); }
lmk_String lm_home(void) { return name_of(uv_os_homedir); }
lmk_String lm_temp(void) { return name_of(uv_os_tmpdir); }
lmk_String lm_hostname(void) { return name_of(uv_os_gethostname); }
lmk_String lm_uv_version(void) { return copy_text(uv_version_string()); }

void lm_chdir(lmk_String name) {
    const char *path = argument(name);
    if (path)
        lm_uv_error(uv_chdir(path));
}

lmk_Array lm_environment_entries(void) {
    uv_env_item_t *list;
    int count;
    lm_environment_lock();
    int status = uv_os_environ(&list, &count);
    lm_environment_unlock();
    if (status) {
        lm_uv_error(status);
        return (lmk_Array){0};
    }
    lmk_Array result = lm_array(NULL, count, sizeof(lm_Host *));
    for (int i = 0; i < count; ++i) {
        lm_Host *item = record();
        item->env.name = copy_text(list[i].name);
        item->env.value = copy_text(list[i].value);
        ((lm_Host **)result.data)[i] = item;
    }
    uv_os_free_environ(list, count);
    return result;
}

static lmk_String uname_field(int field) {
    uv_utsname_t info;
    int rc = uv_os_uname(&info);
    if (rc) {
        lm_uv_error(rc);
        return (lmk_String){0};
    }
    return copy_text(field == 0   ? info.sysname
                     : field == 1 ? info.release
                     : field == 2 ? info.version
                                  : info.machine);
}
lmk_String lm_os_name(void) { return uname_field(0); }
lmk_String lm_os_release(void) { return uname_field(1); }
lmk_String lm_os_version(void) { return uname_field(2); }
lmk_String lm_os_machine(void) { return uname_field(3); }

double lm_uptime(void) {
    double seconds = 0;
    lm_uv_error(uv_uptime(&seconds));
    return seconds;
}

lmk_Array lm_load_average(void) {
    double values[3];
    uv_loadavg(values);
    return lm_array(values, 3, sizeof(double));
}

uint64_t lm_available_memory(void) {
    if (!AVAILABLE(uv_get_available_memory)) {
        lm_uv_error(UV_ENOSYS);
        return 0;
    }
    return uv_get_available_memory();
}

int64_t lm_parallelism(void) {
    if (AVAILABLE(uv_available_parallelism))
        return uv_available_parallelism();
    long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count > 0 ? count : 1;
}

lmk_Array lm_cpus(void) {
    uv_cpu_info_t *list;
    int count;
    int status = uv_cpu_info(&list, &count);
    if (status) {
        lm_uv_error(status);
        return (lmk_Array){0};
    }
    lmk_Array result = lm_array(NULL, count, sizeof(lm_Host *));
    for (int i = 0; i < count; ++i) {
        lm_Host *item = record();
        item->cpu.model = copy_text(list[i].model);
        item->cpu.speed = list[i].speed;
        item->cpu.time = list[i].cpu_times;
        ((lm_Host **)result.data)[i] = item;
    }
    uv_free_cpu_info(list, count);
    return result;
}

lmk_Array lm_interfaces(void) {
    uv_interface_address_t *list;
    int count;
    int status = uv_interface_addresses(&list, &count);
    if (status) {
        lm_uv_error(status);
        return (lmk_Array){0};
    }
    lmk_Array result = lm_array(NULL, count, sizeof(lm_Host *));
    for (int i = 0; i < count; ++i) {
        lm_Host *item = record();
        char address[INET6_ADDRSTRLEN], mask[INET6_ADDRSTRLEN];
        status = uv_ip_name((struct sockaddr *)&list[i].address, address, sizeof address);
        if (!status)
            status = uv_ip_name((struct sockaddr *)&list[i].netmask, mask, sizeof mask);
        if (status)
            break;
        item->net.name = copy_text(list[i].name);
        item->net.address = copy_text(address);
        item->net.mask = copy_text(mask);
        item->net.local = list[i].is_internal;
        item->net.mac = lm_array(list[i].phys_addr, sizeof list[i].phys_addr, 1);
        ((lm_Host **)result.data)[i] = item;
    }
    uv_free_interface_addresses(list, count);
    if (status) {
        lm_uv_error(status);
        return (lmk_Array){0};
    }
    return result;
}

static lmk_String interface_name(int64_t index, bool id) {
    if (index < 1 || index > UINT_MAX) {
        lm_uv_error(UV_EINVAL);
        return (lmk_String){0};
    }
    char name[UV_IF_NAMESIZE];
    size_t n = sizeof name;
    int rc =
        id ? uv_if_indextoiid((unsigned)index, name, &n) : uv_if_indextoname((unsigned)index, name, &n);
    if (rc) {
        lm_uv_error(rc);
        return (lmk_String){0};
    }
    return lm_text(name, n);
}
lmk_String lm_interface_name(int64_t index) { return interface_name(index, false); }
lmk_String lm_interface_id(int64_t index) { return interface_name(index, true); }

static lm_Host *user_info(int64_t uid) {
    uv_passwd_t info;
    if (uid >= 0 && !AVAILABLE(uv_os_get_passwd2)) {
        lm_uv_error(UV_ENOSYS);
        return NULL;
    }
    int rc = uid < 0 ? uv_os_get_passwd(&info) : uv_os_get_passwd2(&info, (uv_uid_t)uid);
    if (rc) {
        lm_uv_error(rc);
        return NULL;
    }
    lm_Host *r = record();
    r->user.uid = info.uid;
    r->user.gid = info.gid;
    r->user.name = copy_text(info.username);
    r->user.home = copy_text(info.homedir);
    r->user.shell = copy_text(info.shell);
    uv_os_free_passwd(&info);
    return r;
}
lm_Host *lm_current_user(void) { return user_info(-1); }
lm_Host *lm_user_info(int64_t uid) {
    if (uid < 0 || uid >= UINT32_MAX) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    return user_info(uid);
}
lm_Host *lm_group_info(int64_t gid) {
    if (gid < 0 || gid >= UINT32_MAX) {
        lm_uv_error(UV_EINVAL);
        return NULL;
    }
    if (!AVAILABLE(uv_os_get_group) || !AVAILABLE(uv_os_free_group)) {
        lm_uv_error(UV_ENOSYS);
        return NULL;
    }
    uv_group_t group;
    int rc = uv_os_get_group(&group, (uv_gid_t)gid);
    if (rc) {
        lm_uv_error(rc);
        return NULL;
    }
    lm_Host *r = record();
    r->user.name = copy_text(group.groupname);
    r->user.gid = group.gid;
    size_t count = 0;
    if (group.members)
        while (group.members[count])
            ++count;
    r->user.members = lm_array(NULL, count, sizeof(lmk_String));
    for (size_t i = 0; i < count; ++i)
        ((lmk_String *)r->user.members.data)[i] = copy_text(group.members[i]);
    uv_os_free_group(&group);
    return r;
}

lm_Host *lm_resource_usage(void) {
    lm_Host *r = record();
    lm_uv_error(uv_getrusage(&r->usage));
    return r;
}

lm_Host *lm_loop_metrics(void) {
    if (!AVAILABLE(uv_metrics_info)) {
        lm_uv_error(UV_ENOSYS);
        return NULL;
    }
    lm_Host *r = record();
    lm_uv_error(uv_metrics_info(lmk_task_current()->runtime->loop, &r->metrics));
    return r;
}

int64_t lm_process_id(void) { return uv_os_getpid(); }
int64_t lm_process_parent(void) { return uv_os_getppid(); }
uint64_t lm_resident_memory(void) {
    size_t bytes = 0;
    lm_uv_error(uv_resident_set_memory(&bytes));
    return bytes;
}
lmk_String lm_process_title(void) {
    char title[4096];
    int rc = uv_get_process_title(title, sizeof title);
    if (rc) {
        lm_uv_error(rc);
        return (lmk_String){0};
    }
    return copy_text(title);
}
void lm_set_title(lmk_String title) {
    const char *p = argument(title);
    if (p)
        lm_uv_error(uv_set_process_title(p));
}
void lm_signal_send(int64_t pid, int64_t number) {
    if (pid < 1 || pid > INT_MAX || number < 0 || number > INT_MAX)
        lm_uv_error(UV_EINVAL);
    else
        lm_uv_error(uv_kill((uv_pid_t)pid, (int)number));
}
int64_t lm_priority(int64_t pid) {
    int value = 0;
    lm_uv_error(pid < 0 || pid > INT_MAX ? UV_EINVAL : uv_os_getpriority((uv_pid_t)pid, &value));
    return value;
}
void lm_set_priority(int64_t pid, int64_t priority) {
    lm_uv_error(pid < 0 || pid > INT_MAX || priority < UV_PRIORITY_HIGHEST || priority > UV_PRIORITY_LOW
                    ? UV_EINVAL
                    : uv_os_setpriority((uv_pid_t)pid, (int)priority));
}

int64_t lm_current_cpu(void) {
    int index = AVAILABLE(uv_thread_getcpu) ? uv_thread_getcpu() : UV_ENOSYS;
    lm_uv_error(index);
    return index;
}
int64_t lm_thread_priority(void) {
    int priority = 0;
    lm_uv_error(AVAILABLE(uv_thread_getpriority) ? uv_thread_getpriority(uv_thread_self(), &priority)
                                                 : UV_ENOSYS);
    return priority;
}
void lm_thread_set_priority(int64_t value) {
    if (value < -2 || value > 2) {
        lm_uv_error(UV_EINVAL);
        return;
    }
    lm_uv_error(AVAILABLE(uv_thread_setpriority) ? uv_thread_setpriority(uv_thread_self(), (int)value)
                                                 : UV_ENOSYS);
}

static int mask_size(void) {
    int n = AVAILABLE(uv_cpumask_size) ? uv_cpumask_size() : UV_ENOSYS;
    if (n <= 0) {
        lm_uv_error(n ? n : UV_ENOSYS);
        return 0;
    }
    return n;
}

lmk_Array lm_affinity(void) {
    int n = mask_size();
    if (!n)
        return (lmk_Array){0};
    uv_thread_t thread = uv_thread_self();
    lmk_Array mask = lm_array(NULL, n, 1);
    lm_uv_error(AVAILABLE(uv_thread_getaffinity) ? uv_thread_getaffinity(&thread, mask.data, n)
                                                 : UV_ENOSYS);
    return mask;
}

void lm_set_affinity(lmk_Array mask) {
    int n = mask_size();
    if (!n)
        return;
    if (mask.width != 1 || mask.length != (size_t)n || !mask.data) {
        lm_uv_error(UV_EINVAL);
        return;
    }
    uv_thread_t thread = uv_thread_self();
    lm_uv_error(AVAILABLE(uv_thread_setaffinity) ? uv_thread_setaffinity(&thread, mask.data, NULL, n)
                                                 : UV_ENOSYS);
}
lmk_String lm_env_value(lm_Host *const *self) { return snapshot(self)->env.value; }
lmk_String lm_env_name(lm_Host *const *self) { return snapshot(self)->env.name; }
uint64_t lm_cpu_time_irq(lm_Host *const *self) { return snapshot(self)->cpu.time.irq; }
uint64_t lm_cpu_time_idle(lm_Host *const *self) { return snapshot(self)->cpu.time.idle; }
uint64_t lm_cpu_time_sys(lm_Host *const *self) { return snapshot(self)->cpu.time.sys; }
uint64_t lm_cpu_time_nice(lm_Host *const *self) { return snapshot(self)->cpu.time.nice; }
uint64_t lm_cpu_time_user(lm_Host *const *self) { return snapshot(self)->cpu.time.user; }
int64_t lm_cpu_speed(lm_Host *const *self) { return snapshot(self)->cpu.speed; }
lmk_String lm_cpu_model(lm_Host *const *self) { return snapshot(self)->cpu.model; }
lmk_Array lm_net_mac(lm_Host *const *self) { return snapshot(self)->net.mac; }
bool lm_net_local(lm_Host *const *self) { return snapshot(self)->net.local; }
lmk_String lm_net_mask(lm_Host *const *self) { return snapshot(self)->net.mask; }
lmk_String lm_net_address(lm_Host *const *self) { return snapshot(self)->net.address; }
lmk_String lm_net_name(lm_Host *const *self) { return snapshot(self)->net.name; }
int64_t lm_user_gid(lm_Host *const *self) { return snapshot(self)->user.gid; }
int64_t lm_user_uid(lm_Host *const *self) { return snapshot(self)->user.uid; }
lmk_String lm_user_shell(lm_Host *const *self) { return snapshot(self)->user.shell; }
lmk_String lm_user_home(lm_Host *const *self) { return snapshot(self)->user.home; }
lmk_String lm_user_name(lm_Host *const *self) { return snapshot(self)->user.name; }
lmk_Array lm_user_members(lm_Host *const *self) { return snapshot(self)->user.members; }
uint64_t lm_metrics_events_waiting(lm_Host *const *self) { return snapshot(self)->metrics.events_waiting; }
uint64_t lm_metrics_events(lm_Host *const *self) { return snapshot(self)->metrics.events; }
uint64_t lm_metrics_loop_count(lm_Host *const *self) { return snapshot(self)->metrics.loop_count; }
uint64_t lm_usage_ru_isrss(lm_Host *const *self) { return snapshot(self)->usage.ru_isrss; }
uint64_t lm_usage_ru_idrss(lm_Host *const *self) { return snapshot(self)->usage.ru_idrss; }
uint64_t lm_usage_ru_ixrss(lm_Host *const *self) { return snapshot(self)->usage.ru_ixrss; }
uint64_t lm_usage_ru_msgrcv(lm_Host *const *self) { return snapshot(self)->usage.ru_msgrcv; }
uint64_t lm_usage_ru_msgsnd(lm_Host *const *self) { return snapshot(self)->usage.ru_msgsnd; }
uint64_t lm_usage_ru_nswap(lm_Host *const *self) { return snapshot(self)->usage.ru_nswap; }
uint64_t lm_usage_ru_nsignals(lm_Host *const *self) { return snapshot(self)->usage.ru_nsignals; }
uint64_t lm_usage_ru_nivcsw(lm_Host *const *self) { return snapshot(self)->usage.ru_nivcsw; }
uint64_t lm_usage_ru_nvcsw(lm_Host *const *self) { return snapshot(self)->usage.ru_nvcsw; }
uint64_t lm_usage_ru_oublock(lm_Host *const *self) { return snapshot(self)->usage.ru_oublock; }
uint64_t lm_usage_ru_inblock(lm_Host *const *self) { return snapshot(self)->usage.ru_inblock; }
uint64_t lm_usage_ru_majflt(lm_Host *const *self) { return snapshot(self)->usage.ru_majflt; }
uint64_t lm_usage_ru_minflt(lm_Host *const *self) { return snapshot(self)->usage.ru_minflt; }
uint64_t lm_usage_ru_maxrss(lm_Host *const *self) { return snapshot(self)->usage.ru_maxrss; }
uint64_t lm_usage_ru_stime(lm_Host *const *self) {
    return (uint64_t)snapshot(self)->usage.ru_stime.tv_sec * 1000000 +
           snapshot(self)->usage.ru_stime.tv_usec;
}
uint64_t lm_usage_ru_utime(lm_Host *const *self) {
    return (uint64_t)snapshot(self)->usage.ru_utime.tv_sec * 1000000 +
           snapshot(self)->usage.ru_utime.tv_usec;
}

/* Read wall time at the best resolution provided by the linked libuv.
 * Keep a checked microsecond fallback for systems predating clock_gettime. */
#if !defined(__APPLE__) && defined(__GNUC__)
#pragma weak uv_clock_gettime
#endif
int64_t lm_unix_ns(void) {
    int64_t seconds, nanos, value;
    if (AVAILABLE(uv_clock_gettime)) {
        uv_timespec64_t t;
        int status = uv_clock_gettime(UV_CLOCK_REALTIME, &t);
        if (status) {
            lm_uv_error(status);
            return 0;
        }
        seconds = t.tv_sec;
        nanos = t.tv_nsec;
    } else {
        uv_timeval64_t t;
        int status = uv_gettimeofday(&t);
        if (status) {
            lm_uv_error(status);
            return 0;
        }
        seconds = t.tv_sec;
        nanos = t.tv_usec * 1000;
    }
    if (__builtin_mul_overflow(seconds, 1000000000, &value) ||
        __builtin_add_overflow(value, nanos, &value)) {
        lm_uv_error(UV_ERANGE);
        return 0;
    }
    return value;
}
