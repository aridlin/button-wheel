#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVICES 16
#define MAX_ITEMS 64
#define MAX_FIELD 160
#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, array) ((array[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

#define CONFIG_FILE "/home/aridlin/.config/button-wheel/menu.conf"
#define STATE_FILE "/tmp/button-wheel-state"
#define PID_FILE "/tmp/button-wheel-overlay.pid"
#define DISPLAY_SLEEP_FILE "/tmp/phone-display-sleeping"

struct keydev {
    int fd;
    char path[64];
};

struct item {
    char menu[MAX_FIELD];
    char label[MAX_FIELD];
    char type[24];
    char value[MAX_FIELD];
};

static struct item items[MAX_ITEMS];
static int item_count = 0;
static int selected = 0;
static bool open_menu = false;
static char current_menu[MAX_FIELD] = "root";
static struct timespec last_press;
static struct timespec last_power_release;
static struct timespec power_pressed_at;
static struct timespec last_mono;
static struct timespec last_boot;
static bool power_pressed = false;
static bool ignore_power_sequence = false;
static bool display_wake_pending = false;

static long elapsed_ms(struct timespec a, struct timespec b) {
    return (b.tv_sec - a.tv_sec) * 1000L + (b.tv_nsec - a.tv_nsec) / 1000000L;
}

static long suspend_gap_ms(void) {
    struct timespec mono;
    struct timespec boot;
    long mono_elapsed;
    long boot_elapsed;
    clock_gettime(CLOCK_MONOTONIC, &mono);
    clock_gettime(CLOCK_BOOTTIME, &boot);
    if (last_mono.tv_sec == 0 || last_boot.tv_sec == 0) {
        last_mono = mono;
        last_boot = boot;
        return 0;
    }
    mono_elapsed = elapsed_ms(last_mono, mono);
    boot_elapsed = elapsed_ms(last_boot, boot);
    last_mono = mono;
    last_boot = boot;
    return boot_elapsed - mono_elapsed;
}

static bool debounce(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (last_press.tv_sec != 0 && elapsed_ms(last_press, now) < 160)
        return true;
    last_press = now;
    return false;
}

static void trim_newline(char *s) {
    s[strcspn(s, "\r\n")] = '\0';
}

static void load_config(void) {
    FILE *f = fopen(CONFIG_FILE, "r");
    char line[512];
    item_count = 0;
    if (!f)
        return;
    while (fgets(line, sizeof(line), f) && item_count < MAX_ITEMS) {
        char *menu;
        char *label;
        char *type;
        char *value;
        trim_newline(line);
        if (line[0] == '#' || line[0] == '\0')
            continue;
        menu = strtok(line, "|");
        label = strtok(NULL, "|");
        type = strtok(NULL, "|");
        value = strtok(NULL, "");
        if (!menu || !label || !type)
            continue;
        snprintf(items[item_count].menu, sizeof(items[item_count].menu), "%s", menu);
        snprintf(items[item_count].label, sizeof(items[item_count].label), "%s", label);
        snprintf(items[item_count].type, sizeof(items[item_count].type), "%s", type);
        snprintf(items[item_count].value, sizeof(items[item_count].value), "%s", value ? value : "");
        item_count++;
    }
    fclose(f);
}

static int menu_count(const char *menu) {
    int count = 0;
    for (int i = 0; i < item_count; i++) {
        if (strcmp(items[i].menu, menu) == 0)
            count++;
    }
    return count;
}

static struct item *menu_item(const char *menu, int index) {
    int seen = 0;
    for (int i = 0; i < item_count; i++) {
        if (strcmp(items[i].menu, menu) != 0)
            continue;
        if (seen == index)
            return &items[i];
        seen++;
    }
    return NULL;
}

static void spawn_shell(const char *command) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-lc", command, NULL);
        _exit(127);
    }
}

static void spawn_program(const char *path) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl(path, path, NULL);
        _exit(127);
    }
}

static void session_command(char *buf, size_t len, const char *command) {
    snprintf(buf, len,
             "export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}; "
             "export WAYLAND_DISPLAY=${WAYLAND_DISPLAY:-$(basename $(find \"$XDG_RUNTIME_DIR\" -maxdepth 1 -type s -name 'wayland-*' | sort | tail -1))}; "
             "export SWAYSOCK=${SWAYSOCK:-$(find \"$XDG_RUNTIME_DIR\" -maxdepth 1 -type s -name 'sway-ipc.*.sock' 2>/dev/null | sort | tail -1)}; "
             "%s >/tmp/button-wheel-action.log 2>&1",
             command);
}

static pid_t overlay_pid(void) {
    FILE *f = fopen(PID_FILE, "r");
    long pid = 0;
    if (!f)
        return 0;
    if (fscanf(f, "%ld", &pid) != 1)
        pid = 0;
    fclose(f);
    if (pid <= 1 || kill((pid_t)pid, 0) < 0)
        return 0;
    return (pid_t)pid;
}

static void write_state(void) {
    FILE *f = fopen(STATE_FILE, "w");
    if (!f)
        return;
    fprintf(f, "%d %d %s\n", open_menu ? 1 : 0, selected, current_menu);
    fclose(f);
}

static void read_state(void) {
    FILE *f = fopen(STATE_FILE, "r");
    int state_open = open_menu ? 1 : 0;
    int state_selected = selected;
    char state_menu[MAX_FIELD] = "root";
    if (!f)
        return;
    if (fscanf(f, "%d %d %159s", &state_open, &state_selected, state_menu) >= 2) {
        open_menu = state_open == 1;
        selected = state_selected < 0 ? 0 : state_selected;
        snprintf(current_menu, sizeof(current_menu), "%s", state_menu);
    }
    fclose(f);
}

static void show_menu(void) {
    char command[1024];
    pid_t pid;
    int count;
    load_config();
    count = menu_count(current_menu);
    if (count <= 0) {
        snprintf(current_menu, sizeof(current_menu), "root");
        count = menu_count(current_menu);
    }
    if (selected >= count)
        selected = 0;
    open_menu = true;
    write_state();
    pid = overlay_pid();
    if (pid > 0) {
        kill(pid, SIGUSR1);
        return;
    }
    (void)command;
    spawn_program("/home/aridlin/.local/bin/button-wheel-overlay");
}

static void close_menu(void) {
    pid_t pid;
    open_menu = false;
    write_state();
    pid = overlay_pid();
    if (pid > 0)
        kill(pid, SIGTERM);
}

static void run_exec(const char *value) {
    char command[1024];
    session_command(command, sizeof(command), value);
    spawn_shell(command);
}

static void confirm_action(void) {
    struct item *it;
    load_config();
    it = menu_item(current_menu, selected);
    if (!it)
        return;
    if (strcmp(it->type, "menu") == 0) {
        snprintf(current_menu, sizeof(current_menu), "%s", it->value);
        selected = 0;
        show_menu();
    } else if (strcmp(it->type, "back") == 0) {
        snprintf(current_menu, sizeof(current_menu), "%s", it->value[0] ? it->value : "root");
        selected = 0;
        show_menu();
    } else if (strcmp(it->type, "cancel") == 0) {
        snprintf(current_menu, sizeof(current_menu), "root");
        selected = 0;
        close_menu();
    } else if (strcmp(it->type, "exec") == 0) {
        close_menu();
        snprintf(current_menu, sizeof(current_menu), "root");
        selected = 0;
        run_exec(it->value);
    } else if (strcmp(it->type, "keep") == 0) {
        run_exec(it->value);
        show_menu();
    } else {
        show_menu();
    }
}

static void close_active_window(void) {
    char command[1024];
    session_command(command, sizeof(command), "swaymsg kill");
    spawn_shell(command);
}

static bool display_is_sleeping(void) {
    return access(DISPLAY_SLEEP_FILE, F_OK) == 0;
}

static void wake_display(void) {
    char command[1024];
    session_command(command, sizeof(command), "/home/aridlin/.local/bin/phone-display-wake");
    spawn_shell(command);
}

static void long_power_action(void) {
    spawn_shell("loginctl poweroff >/tmp/button-wheel-power.log 2>&1 || poweroff >/tmp/button-wheel-power.log 2>&1");
}

static bool is_key_device(int fd) {
    unsigned long evbits[NBITS(EV_MAX)] = {0};
    unsigned long keybits[NBITS(KEY_MAX)] = {0};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0 || !TEST_BIT(EV_KEY, evbits))
        return false;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0)
        return false;
    return TEST_BIT(KEY_VOLUMEUP, keybits) || TEST_BIT(KEY_VOLUMEDOWN, keybits) || TEST_BIT(KEY_POWER, keybits);
}

static int open_devices(struct keydev *devices, struct pollfd *pfds) {
    int count = 0;
    for (int i = 0; i < 64 && count < MAX_DEVICES; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (!is_key_device(fd)) {
            close(fd);
            continue;
        }
        if (ioctl(fd, EVIOCGRAB, 1) < 0)
            fprintf(stderr, "button-wheel: warning: could not grab %s: %s\n", path, strerror(errno));
        devices[count].fd = fd;
        snprintf(devices[count].path, sizeof(devices[count].path), "%s", path);
        pfds[count].fd = fd;
        pfds[count].events = POLLIN;
        count++;
    }
    return count;
}

static void handle_key(int code, int value) {
    int count;
    read_state();
    if (code == KEY_POWER) {
        struct timespec now;
        if (display_is_sleeping()) {
            if (value == 1) {
                display_wake_pending = true;
                wake_display();
            } else if (value == 0) {
                display_wake_pending = false;
                power_pressed = false;
            }
            return;
        }
        if (display_wake_pending) {
            if (value == 0)
                display_wake_pending = false;
            return;
        }
        if (suspend_gap_ms() > 1500)
            ignore_power_sequence = true;
        if (ignore_power_sequence) {
            if (value == 0) {
                ignore_power_sequence = false;
                power_pressed = false;
            }
            return;
        }
        if (value == 1) {
            clock_gettime(CLOCK_MONOTONIC, &power_pressed_at);
            power_pressed = true;
            return;
        }
        if (value != 0 || !power_pressed)
            return;
        power_pressed = false;
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (last_power_release.tv_sec != 0 && elapsed_ms(last_power_release, now) < 600)
            return;
        last_power_release = now;
        if (elapsed_ms(power_pressed_at, now) >= 2500) {
            long_power_action();
        } else if (open_menu) {
            close_menu();
        } else {
            close_active_window();
        }
        return;
    }

    if (value != 1 || debounce())
        return;

    if (code == KEY_VOLUMEUP) {
        if (!open_menu) {
            snprintf(current_menu, sizeof(current_menu), "root");
            selected = 0;
            show_menu();
        } else {
            load_config();
            count = menu_count(current_menu);
            if (count > 0)
                selected = (selected + 1) % count;
            show_menu();
        }
    } else if (code == KEY_VOLUMEDOWN) {
        if (!open_menu)
            return;
        confirm_action();
    }
}

int main(void) {
    struct keydev devices[MAX_DEVICES];
    struct pollfd pfds[MAX_DEVICES];
    signal(SIGCHLD, SIG_IGN);
    clock_gettime(CLOCK_MONOTONIC, &last_mono);
    clock_gettime(CLOCK_BOOTTIME, &last_boot);
    load_config();
    write_state();
    int count = open_devices(devices, pfds);
    if (count == 0) {
        fprintf(stderr, "button-wheel: no readable volume/power key devices found\n");
        return 1;
    }
    fprintf(stderr, "button-wheel: watching %d key device(s)\n", count);

    for (;;) {
        int ready = poll(pfds, count, -1);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            return 1;
        }
        for (int i = 0; i < count; i++) {
            if (!(pfds[i].revents & POLLIN))
                continue;
            struct input_event ev;
            while (read(devices[i].fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_KEY)
                    handle_key(ev.code, ev.value);
            }
        }
    }
}
