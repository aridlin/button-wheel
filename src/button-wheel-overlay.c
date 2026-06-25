#include <cairo/cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"

#define CONFIG_FILE "/home/aridlin/.config/button-wheel/menu.conf"
#define STATE_FILE "/tmp/button-wheel-state"
#define PID_FILE "/tmp/button-wheel-overlay.pid"
#define SELECTOR "/home/aridlin/.local/bin/button-wheel-select"
#define MAX_ITEMS 64
#define MAX_FIELD 160
#define WIDTH 500
#define HEIGHT 500
#define PI 3.14159265358979323846

struct item {
    char menu[MAX_FIELD];
    char label[MAX_FIELD];
    char type[24];
    char value[MAX_FIELD];
};

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct wl_touch *touch;
static struct wl_surface *surface;
static struct xdg_surface *xdg_surface;
static struct xdg_toplevel *toplevel;
static struct wl_buffer *buffer;
static void *pixels;
static int32_t pointer_x;
static int32_t pointer_y;
static int32_t touch_x;
static int32_t touch_y;
static bool configured = false;

static struct item items[MAX_ITEMS];
static int item_count = 0;
static int selected = 0;
static char current_menu[MAX_FIELD] = "root";
static volatile sig_atomic_t reload_requested = 0;
static volatile sig_atomic_t quit_requested = 0;

static void on_signal(int sig) {
    if (sig == SIGUSR1)
        reload_requested = 1;
    else
        quit_requested = 1;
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

static int read_state(void) {
    FILE *f = fopen(STATE_FILE, "r");
    int open = 1;
    int got_selected = 0;
    char got_menu[MAX_FIELD] = "root";
    if (!f)
        return 1;
    if (fscanf(f, "%d %d %159s", &open, &got_selected, got_menu) < 2) {
        fclose(f);
        return 1;
    }
    fclose(f);
    if (!open)
        quit_requested = 1;
    selected = got_selected < 0 ? 0 : got_selected;
    snprintf(current_menu, sizeof(current_menu), "%s", got_menu);
    return open;
}

static int collect_menu(struct item **out, int max) {
    int count = 0;
    for (int i = 0; i < item_count && count < max; i++) {
        if (strcmp(items[i].menu, current_menu) == 0)
            out[count++] = &items[i];
    }
    if (selected >= count)
        selected = 0;
    return count;
}

static int temp_file(size_t size) {
    char name[] = "/tmp/button-wheel-shm-XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0)
        return -1;
    unlink(name);
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool create_buffer(void) {
    int stride = WIDTH * 4;
    int size = stride * HEIGHT;
    int fd = temp_file((size_t)size);
    struct wl_shm_pool *pool;
    if (fd < 0)
        return false;
    pixels = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        close(fd);
        pixels = NULL;
        return false;
    }
    pool = wl_shm_create_pool(shm, fd, size);
    buffer = wl_shm_pool_create_buffer(pool, 0, WIDTH, HEIGHT, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer != NULL;
}

static void set_rgba(cairo_t *cr, unsigned char r, unsigned char g, unsigned char b, double a) {
    cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, a);
}

static void wedge(cairo_t *cr, int cx, int cy, int inner, int outer, double a0, double a1) {
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, outer, a0, a1);
    cairo_arc_negative(cr, cx, cy, inner, a1, a0);
    cairo_close_path(cr);
    cairo_fill(cr);
}

static void text_center(cairo_t *cr, const char *text, double x, double y, double size) {
    cairo_text_extents_t ext;
    cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, text, &ext);
    cairo_move_to(cr, x - ext.width / 2.0 - ext.x_bearing, y - ext.height / 2.0 - ext.y_bearing);
    cairo_show_text(cr, text);
}

static void draw(void) {
    struct item *visible[MAX_ITEMS];
    int count;
    cairo_surface_t *cs;
    cairo_t *cr;
    int cx = WIDTH / 2;
    int cy = HEIGHT / 2;
    int inner = 62;
    int outer = 236;

    load_config();
    read_state();
    count = collect_menu(visible, MAX_ITEMS);

    cs = cairo_image_surface_create_for_data((unsigned char *)pixels, CAIRO_FORMAT_ARGB32, WIDTH, HEIGHT, WIDTH * 4);
    cr = cairo_create(cs);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_FAST);

    if (count <= 0) {
        set_rgba(cr, 12, 18, 16, 0.72);
        cairo_arc(cr, cx, cy, outer, -PI, PI);
        cairo_fill(cr);
        set_rgba(cr, 236, 246, 238, 1.0);
        text_center(cr, "No menu", cx, cy, 26);
    } else {
        double slice = (2.0 * PI) / count;
        for (int i = 0; i < count; i++) {
            double start = -PI / 2.0 + i * slice + 0.012;
            double end = start + slice - 0.024;
            bool disabled = strcmp(visible[i]->type, "disabled") == 0;
            if (disabled)
                set_rgba(cr, 38, 42, 40, 0.30);
            else if (i == selected)
                set_rgba(cr, 62, 143, 97, 0.72);
            else
                set_rgba(cr, 8, 16, 14, 0.46);
            wedge(cr, cx, cy, inner, outer, start, end);
        }

        set_rgba(cr, 4, 9, 8, 0.58);
        cairo_arc(cr, cx, cy, inner - 8, -PI, PI);
        cairo_fill(cr);

        set_rgba(cr, 168, 211, 178, 1.0);
        text_center(cr, current_menu, cx, cy - 13, 18);
        set_rgba(cr, 236, 246, 238, 1.0);
        text_center(cr, "OK", cx, cy + 18, 30);

        for (int i = 0; i < count; i++) {
            double mid = -PI / 2.0 + (i + 0.5) * slice;
            int tx = cx + (int)(cos(mid) * 152.0);
            int ty = cy + (int)(sin(mid) * 152.0);
            if (strcmp(visible[i]->type, "disabled") == 0)
                set_rgba(cr, 140, 150, 145, 1.0);
            else
                set_rgba(cr, 236, 246, 238, 1.0);
            text_center(cr, visible[i]->label, tx, ty, 25);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(cs);
    cairo_surface_destroy(cs);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, WIDTH, HEIGHT);
    wl_surface_commit(surface);
}

static int hit_index(int x, int y) {
    struct item *visible[MAX_ITEMS];
    int count = collect_menu(visible, MAX_ITEMS);
    int cx = WIDTH / 2;
    int cy = HEIGHT / 2;
    double dx = x - cx;
    double dy = y - cy;
    double radius = sqrt(dx * dx + dy * dy);
    if (radius < 62 || radius > 240 || count <= 0)
        return -1;
    double a = atan2(dy, dx) + PI / 2.0;
    while (a < 0)
        a += 2.0 * PI;
    while (a >= 2.0 * PI)
        a -= 2.0 * PI;
    int idx = (int)(a / ((2.0 * PI) / count));
    return (idx >= 0 && idx < count) ? idx : -1;
}

static void select_index(int idx) {
    char command[128];
    snprintf(command, sizeof(command), SELECTOR " %d >/tmp/button-wheel-action.log 2>&1 &", idx);
    system(command);
}

static void pointer_enter(void *data, struct wl_pointer *wl_pointer, uint32_t serial, struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)wl_pointer; (void)serial; (void)surface;
    pointer_x = (int32_t)wl_fixed_to_double(sx);
    pointer_y = (int32_t)wl_fixed_to_double(sy);
}
static void pointer_leave(void *data, struct wl_pointer *wl_pointer, uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)wl_pointer; (void)serial; (void)surface;
}
static void pointer_motion(void *data, struct wl_pointer *wl_pointer, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)wl_pointer; (void)time;
    pointer_x = (int32_t)wl_fixed_to_double(sx);
    pointer_y = (int32_t)wl_fixed_to_double(sy);
}
static void pointer_button(void *data, struct wl_pointer *wl_pointer, uint32_t serial, uint32_t time, uint32_t button, uint32_t state) {
    (void)data; (void)wl_pointer; (void)serial; (void)time; (void)button;
    if (state == WL_POINTER_BUTTON_STATE_RELEASED)
        select_index(hit_index(pointer_x, pointer_y));
}
static void pointer_axis(void *data, struct wl_pointer *wl_pointer, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)wl_pointer; (void)time; (void)axis; (void)value;
}
static const struct wl_pointer_listener pointer_listener = {
    pointer_enter, pointer_leave, pointer_motion, pointer_button, pointer_axis,
};

static void touch_down(void *data, struct wl_touch *wl_touch, uint32_t serial, uint32_t time, struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)wl_touch; (void)serial; (void)time; (void)surface; (void)id;
    touch_x = (int32_t)wl_fixed_to_double(x);
    touch_y = (int32_t)wl_fixed_to_double(y);
}
static void touch_up(void *data, struct wl_touch *wl_touch, uint32_t serial, uint32_t time, int32_t id) {
    (void)data; (void)wl_touch; (void)serial; (void)time; (void)id;
    select_index(hit_index(touch_x, touch_y));
}
static void touch_motion(void *data, struct wl_touch *wl_touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)data; (void)wl_touch; (void)time; (void)id;
    touch_x = (int32_t)wl_fixed_to_double(x);
    touch_y = (int32_t)wl_fixed_to_double(y);
}
static void touch_frame(void *data, struct wl_touch *wl_touch) { (void)data; (void)wl_touch; }
static void touch_cancel(void *data, struct wl_touch *wl_touch) { (void)data; (void)wl_touch; }
static const struct wl_touch_listener touch_listener = {
    touch_down, touch_up, touch_motion, touch_frame, touch_cancel,
};

static void seat_capabilities(void *data, struct wl_seat *wl_seat, uint32_t capabilities) {
    (void)data;
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer = wl_seat_get_pointer(wl_seat);
        wl_pointer_add_listener(pointer, &pointer_listener, NULL);
    }
    if ((capabilities & WL_SEAT_CAPABILITY_TOUCH) && !touch) {
        touch = wl_seat_get_touch(wl_seat);
        wl_touch_add_listener(touch, &touch_listener, NULL);
    }
}
static void seat_name(void *data, struct wl_seat *wl_seat, const char *name) {
    (void)data; (void)wl_seat; (void)name;
}
static const struct wl_seat_listener seat_listener = { seat_capabilities, seat_name };

static void xdg_ping(void *data, struct xdg_wm_base *xdg_wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(xdg_wm_base, serial);
}
static const struct xdg_wm_base_listener wm_base_listener = { xdg_ping };

static void xdg_surface_configure(void *data, struct xdg_surface *surf, uint32_t serial) {
    (void)data;
    xdg_surface_ack_configure(surf, serial);
    configured = true;
}
static const struct xdg_surface_listener xdg_surface_listener = { xdg_surface_configure };

static void toplevel_configure(void *data, struct xdg_toplevel *tl, int32_t width, int32_t height, struct wl_array *states) {
    (void)data; (void)tl; (void)width; (void)height; (void)states;
}
static void toplevel_close(void *data, struct xdg_toplevel *tl) {
    (void)data; (void)tl;
    quit_requested = 1;
}
static const struct xdg_toplevel_listener toplevel_listener = { toplevel_configure, toplevel_close };

static void registry_global(void *data, struct wl_registry *registry, uint32_t id, const char *interface, uint32_t version) {
    (void)data;
    if (strcmp(interface, wl_compositor_interface.name) == 0)
        compositor = wl_registry_bind(registry, id, &wl_compositor_interface, version < 4 ? version : 4);
    else if (strcmp(interface, wl_shm_interface.name) == 0)
        shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        wm_base = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(wm_base, &wm_base_listener, NULL);
    } else if (strcmp(interface, wl_seat_interface.name) == 0) {
        seat = wl_registry_bind(registry, id, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    }
}
static void registry_remove(void *data, struct wl_registry *registry, uint32_t id) {
    (void)data; (void)registry; (void)id;
}
static const struct wl_registry_listener registry_listener = { registry_global, registry_remove };

static bool init_wayland(void) {
    struct wl_registry *registry;
    display = wl_display_connect(NULL);
    if (!display)
        return false;
    registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    if (!compositor || !shm || !wm_base)
        return false;

    surface = wl_compositor_create_surface(compositor);
    xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, surface);
    xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, NULL);
    toplevel = xdg_surface_get_toplevel(xdg_surface);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_title(toplevel, "button-wheel");
    xdg_toplevel_set_app_id(toplevel, "button-wheel-overlay");
    wl_surface_commit(surface);
    while (!configured && wl_display_dispatch(display) != -1) {}
    return configured && create_buffer();
}

int main(void) {
    FILE *pid = fopen(PID_FILE, "w");
    if (pid) {
        fprintf(pid, "%ld\n", (long)getpid());
        fclose(pid);
    }

    signal(SIGUSR1, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    if (!init_wayland()) {
        unlink(PID_FILE);
        return 1;
    }
    draw();

    int fd = wl_display_get_fd(display);
    while (!quit_requested) {
        while (wl_display_prepare_read(display) != 0)
            wl_display_dispatch_pending(display);
        wl_display_flush(display);
        struct pollfd pfd = {fd, POLLIN, 0};
        int ready = poll(&pfd, 1, 80);
        if (ready > 0 && (pfd.revents & POLLIN))
            wl_display_read_events(display);
        else
            wl_display_cancel_read(display);
        wl_display_dispatch_pending(display);
        if (reload_requested) {
            reload_requested = 0;
            draw();
        }
    }

    if (pointer)
        wl_pointer_destroy(pointer);
    if (touch)
        wl_touch_destroy(touch);
    if (buffer)
        wl_buffer_destroy(buffer);
    if (pixels)
        munmap(pixels, WIDTH * HEIGHT * 4);
    if (toplevel)
        xdg_toplevel_destroy(toplevel);
    if (xdg_surface)
        xdg_surface_destroy(xdg_surface);
    if (surface)
        wl_surface_destroy(surface);
    if (wm_base)
        xdg_wm_base_destroy(wm_base);
    if (seat)
        wl_seat_destroy(seat);
    if (shm)
        wl_shm_destroy(shm);
    if (compositor)
        wl_compositor_destroy(compositor);
    if (display)
        wl_display_disconnect(display);
    unlink(PID_FILE);
    return 0;
}
