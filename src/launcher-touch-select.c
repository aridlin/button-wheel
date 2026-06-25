#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVICES 8
#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, array) ((array[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

static long long started_at_ms;
static pid_t target_pid;
static bool external_lifecycle;
static bool use_x_axis;
static bool invert_axis;

struct touchdev {
    int fd;
    int x_code;
    int y_code;
    bool has_tracking_id;
    int x;
    int y;
    int start_axis;
    int last_step_axis;
    bool moved;
    bool down;
    bool have_baseline;
};

static long long monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void spawn_key_repeat(const char *key, int repeat) {
    pid_t pid = fork();
    if (pid == 0) {
        int log_fd = open("/tmp/launcher-touch-select.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (log_fd >= 0) {
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            close(log_fd);
        }
        if (repeat >= 2)
            execlp("wtype", "wtype", "-k", key, "-k", key, NULL);
        else
            execlp("wtype", "wtype", "-k", key, NULL);
        _exit(127);
    }
}

static bool fuzzel_running(void) {
    if (external_lifecycle)
        return true;
    if (target_pid > 1 && (kill(target_pid, 0) == 0 || errno == EPERM))
        return true;
    int status = system("pgrep -x fuzzel >/dev/null 2>&1");
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void detect_scroll_axis(void) {
    FILE *fp = popen("swaymsg -t get_outputs 2>/dev/null", "r");
    if (!fp)
        return;

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "\"transform\": \"90\"") || strstr(line, "\"transform\": \"flipped-90\"")) {
            use_x_axis = true;
            invert_axis = false;
            break;
        }
        if (strstr(line, "\"transform\": \"270\"") || strstr(line, "\"transform\": \"flipped-270\"")) {
            use_x_axis = true;
            invert_axis = true;
            break;
        }
    }
    pclose(fp);
}

static int active_axis(const struct touchdev *dev) {
    return use_x_axis ? dev->x : dev->y;
}

static bool is_touch_device(int fd, int *x_code, int *y_code, bool *has_tracking_id) {
    unsigned long evbits[NBITS(EV_MAX)] = {0};
    unsigned long absbits[NBITS(ABS_MAX)] = {0};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0)
        return false;
    if (!TEST_BIT(EV_ABS, evbits))
        return false;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0)
        return false;
    if (TEST_BIT(ABS_MT_POSITION_X, absbits))
        *x_code = ABS_MT_POSITION_X;
    else if (TEST_BIT(ABS_X, absbits))
        *x_code = ABS_X;
    else
        return false;
    if (TEST_BIT(ABS_MT_POSITION_Y, absbits))
        *y_code = ABS_MT_POSITION_Y;
    else if (TEST_BIT(ABS_Y, absbits))
        *y_code = ABS_Y;
    else
        return false;
    *has_tracking_id = TEST_BIT(ABS_MT_TRACKING_ID, absbits);
    return true;
}

static int open_devices(struct touchdev *devices, struct pollfd *pfds) {
    int count = 0;
    for (int i = 0; i < 64 && count < MAX_DEVICES; i++) {
        char path[64];
        int x_code = ABS_MT_POSITION_X;
        int y_code = ABS_MT_POSITION_Y;
        bool has_tracking_id = false;
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (!is_touch_device(fd, &x_code, &y_code, &has_tracking_id)) {
            close(fd);
            continue;
        }
        if (ioctl(fd, EVIOCGRAB, 1) < 0)
            fprintf(stderr, "launcher-touch-select: warning: could not grab %s: %s\n", path, strerror(errno));
        devices[count].fd = fd;
        devices[count].x_code = x_code;
        devices[count].y_code = y_code;
        devices[count].has_tracking_id = has_tracking_id;
        devices[count].x = 0;
        devices[count].y = 0;
        devices[count].start_axis = 0;
        devices[count].last_step_axis = 0;
        devices[count].moved = false;
        devices[count].down = false;
        devices[count].have_baseline = false;
        pfds[count].fd = fd;
        pfds[count].events = POLLIN;
        count++;
    }
    return count;
}

static void begin_touch(struct touchdev *dev) {
    dev->down = true;
    dev->have_baseline = false;
    dev->moved = false;
}

static void end_touch(struct touchdev *dev) {
    if (!dev->down)
        return;
    dev->down = false;
    if (dev->have_baseline && !dev->moved && abs(active_axis(dev) - dev->start_axis) < 70 && monotonic_ms() - started_at_ms > 650)
        spawn_key_repeat("Return", 1);
    dev->have_baseline = false;
}

static void handle_event(struct touchdev *dev, const struct input_event *ev) {
    const int threshold = 58;
    if (ev->type == EV_ABS) {
        if (ev->code == ABS_MT_TRACKING_ID) {
            if (ev->value >= 0)
                begin_touch(dev);
            else
                end_touch(dev);
        } else if (ev->code == dev->x_code || ev->code == dev->y_code) {
            if (ev->code == dev->x_code)
                dev->x = ev->value;
            else
                dev->y = ev->value;
            if (dev->down) {
                int value = active_axis(dev);
                if (!dev->have_baseline) {
                    dev->start_axis = value;
                    dev->last_step_axis = value;
                    dev->have_baseline = true;
                    return;
                }
                int delta = invert_axis ? dev->last_step_axis - value : value - dev->last_step_axis;
                while (delta > threshold) {
                    spawn_key_repeat("Down", 1);
                    dev->last_step_axis += invert_axis ? -threshold : threshold;
                    dev->moved = true;
                    delta -= threshold;
                }
                while (delta < -threshold) {
                    spawn_key_repeat("Up", 1);
                    dev->last_step_axis += invert_axis ? threshold : -threshold;
                    dev->moved = true;
                    delta += threshold;
                }
            }
        }
    } else if (ev->type == EV_KEY && (ev->code == BTN_TOUCH || ev->code == BTN_TOOL_FINGER)) {
        if (ev->value == 1)
            begin_touch(dev);
        else if (ev->value == 0)
            end_touch(dev);
    } else if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
        /* Single-touch stacks may not emit BTN_TOUCH or ABS_MT_TRACKING_ID. */
        if (!dev->has_tracking_id && !dev->down && active_axis(dev) != 0) {
            dev->down = true;
            dev->start_axis = active_axis(dev);
            dev->last_step_axis = active_axis(dev);
            dev->moved = false;
            dev->have_baseline = true;
        }
    }
}

int main(int argc, char **argv) {
    started_at_ms = monotonic_ms();
    if (argc > 1)
        target_pid = (pid_t)strtol(argv[1], NULL, 10);
    if (argc > 2 && strcmp(argv[2], "external-lifecycle") == 0)
        external_lifecycle = true;
    detect_scroll_axis();
    struct touchdev devices[MAX_DEVICES];
    struct pollfd pfds[MAX_DEVICES];
    int count = open_devices(devices, pfds);
    fprintf(stderr, "launcher-touch-select: using %d touch device(s), axis=%s%s\n",
            count, use_x_axis ? "x" : "y", invert_axis ? " inverted" : "");
    if (count == 0)
        return 1;

    while (fuzzel_running()) {
        int ready = poll(pfds, count, 180);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        for (int i = 0; i < count; i++) {
            if (!(pfds[i].revents & POLLIN))
                continue;
            struct input_event ev;
            while (read(devices[i].fd, &ev, sizeof(ev)) == sizeof(ev))
                handle_event(&devices[i], &ev);
        }
    }

    for (int i = 0; i < count; i++) {
        ioctl(devices[i].fd, EVIOCGRAB, 0);
        close(devices[i].fd);
    }
    return 0;
}
