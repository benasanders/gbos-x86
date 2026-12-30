// SPDX-License-Identifier: Apache-2.0
// Lightweight passive evdev -> uinput daemon for 4-finger horizontal touchpad swipe
// to switch Android Desktop Desks (Meta + Ctrl + [ / ]).
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MAX_SLOTS 10
#define BITS_PER_LONG (sizeof(unsigned long) * 8)
#define NBITS(x) ((((x) - 1) / BITS_PER_LONG) + 1)
#define TEST_BIT(bit, arr) (((arr)[(bit) / BITS_PER_LONG] >> ((bit) % BITS_PER_LONG)) & 1UL)

static volatile sig_atomic_t g_stop = 0;
static void on_sig(int sig) { (void)sig; g_stop = 1; }

static int find_touchpad(char *out_path, size_t out_sz, int *res_x, int *res_y) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;

        unsigned long evbits[NBITS(EV_MAX)] = {0};
        unsigned long absbits[NBITS(ABS_MAX)] = {0};
        unsigned long keybits[NBITS(KEY_MAX)] = {0};
        unsigned long propbits[NBITS(INPUT_PROP_MAX)] = {0};
        char name[128] = {0};

        ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);
        ioctl(fd, EVIOCGPROP(sizeof(propbits)), propbits);
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);

        bool is_mt = TEST_BIT(EV_ABS, evbits) &&
                     TEST_BIT(ABS_MT_SLOT, absbits) &&
                     TEST_BIT(ABS_MT_POSITION_X, absbits) &&
                     TEST_BIT(ABS_MT_POSITION_Y, absbits);
        bool is_direct = TEST_BIT(INPUT_PROP_DIRECT, propbits);
        bool is_tp = !is_direct &&
                     (TEST_BIT(INPUT_PROP_POINTER, propbits) ||
                      TEST_BIT(BTN_TOOL_QUADTAP, keybits) ||
                      strcasestr(name, "touchpad") != NULL);

        if (is_mt && is_tp) {
            struct input_absinfo ax = {0}, ay = {0};
            ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax);
            ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay);
            *res_x = ax.resolution > 0 ? ax.resolution : ((ax.maximum - ax.minimum) / 100);
            *res_y = ay.resolution > 0 ? ay.resolution : ((ay.maximum - ay.minimum) / 65);
            if (*res_x <= 0) *res_x = 30;
            if (*res_y <= 0) *res_y = 30;
            snprintf(out_path, out_sz, "%s", path);
            fprintf(stderr, "desk_swipe_daemon: using %s (%s, res=%dx%d/mm)\n",
                    path, name, *res_x, *res_y);
            closedir(d);
            return fd;
        }
        close(fd);
    }
    closedir(d);
    return -1;
}

static int wait_for_touchpad(char *out_path, size_t out_sz, int *res_x, int *res_y) {
    for (int tries = 0; tries < 15 && !g_stop; tries++) {
        int fd = find_touchpad(out_path, out_sz, res_x, res_y);
        if (fd >= 0) return fd;
        sleep(2);
    }
    return -1;
}

static int create_uinput_kbd(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "desk_swipe_daemon: open /dev/uinput failed: %s\n", strerror(errno));
        return -1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTMETA);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTCTRL);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTBRACE);
    ioctl(fd, UI_SET_KEYBIT, KEY_RIGHTBRACE);

    struct uinput_setup us = {0};
    snprintf(us.name, sizeof(us.name), "gbos-desk-swipe");
    us.id.bustype = BUS_VIRTUAL;
    us.id.vendor = 0x18d1;
    us.id.product = 0x4453;
    us.id.version = 1;

    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "desk_swipe_daemon: UI_DEV_CREATE failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void emit(int ufd, uint16_t type, uint16_t code, int32_t val) {
    struct input_event ev = {0};
    ev.type = type;
    ev.code = code;
    ev.value = val;
    (void)write(ufd, &ev, sizeof(ev));
}

static void send_desk_switch(int ufd, bool next_desk) {
    uint16_t key = next_desk ? KEY_RIGHTBRACE : KEY_LEFTBRACE;
    emit(ufd, EV_KEY, KEY_LEFTMETA, 1);
    emit(ufd, EV_KEY, KEY_LEFTCTRL, 1);
    emit(ufd, EV_SYN, SYN_REPORT, 0);
    usleep(4000);
    emit(ufd, EV_KEY, key, 1);
    emit(ufd, EV_SYN, SYN_REPORT, 0);
    usleep(4000);
    emit(ufd, EV_KEY, key, 0);
    emit(ufd, EV_SYN, SYN_REPORT, 0);
    usleep(4000);
    emit(ufd, EV_KEY, KEY_LEFTCTRL, 0);
    emit(ufd, EV_KEY, KEY_LEFTMETA, 0);
    emit(ufd, EV_SYN, SYN_REPORT, 0);
    fprintf(stderr, "desk_swipe_daemon: switched desk (%s)\n", next_desk ? "next" : "prev");
}

struct slot_state {
    bool active;
    int x, y;
};

int main(int argc, char **argv) {
    int target_fingers = 4;
    double thresh_mm = 12.0;
    bool invert = false;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--fingers") && i + 1 < argc) target_fingers = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--thresh-mm") && i + 1 < argc) thresh_mm = atof(argv[++i]);
        else if (!strcmp(argv[i], "--invert")) invert = true;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    char tp_path[128] = {0};
    int res_x = 30, res_y = 30;
    int tfd = wait_for_touchpad(tp_path, sizeof(tp_path), &res_x, &res_y);
    if (tfd < 0) {
        fprintf(stderr, "desk_swipe_daemon: no multitouch touchpad found\n");
        return 1;
    }
    int ufd = create_uinput_kbd();
    if (ufd < 0) {
        close(tfd);
        return 1;
    }

    struct slot_state slots[MAX_SLOTS] = {0};
    int cur_slot = 0;
    bool tracking = false;
    bool fired = false;
    double anchor_x = 0.0, anchor_y = 0.0;

    fprintf(stderr, "desk_swipe_daemon: ready (fingers=%d, thresh=%.1fmm, invert=%d)\n",
            target_fingers, thresh_mm, invert);

    struct input_event ev;
    while (!g_stop) {
        ssize_t n = read(tfd, &ev, sizeof(ev));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == ENODEV) {
                close(tfd);
                memset(slots, 0, sizeof(slots));
                tracking = false;
                fired = false;
                tfd = wait_for_touchpad(tp_path, sizeof(tp_path), &res_x, &res_y);
                if (tfd >= 0) continue;
            }
            break;
        }
        if (n != sizeof(ev)) continue;

        if (ev.type == EV_ABS) {
            if (ev.code == ABS_MT_SLOT) {
                if (ev.value >= 0 && ev.value < MAX_SLOTS) cur_slot = ev.value;
            } else if (ev.code == ABS_MT_TRACKING_ID) {
                slots[cur_slot].active = (ev.value >= 0);
            } else if (ev.code == ABS_MT_POSITION_X) {
                slots[cur_slot].x = ev.value;
            } else if (ev.code == ABS_MT_POSITION_Y) {
                slots[cur_slot].y = ev.value;
            }
        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
            int count = 0;
            double sx = 0.0, sy = 0.0;
            for (int i = 0; i < MAX_SLOTS; i++) {
                if (slots[i].active) {
                    count++;
                    sx += slots[i].x;
                    sy += slots[i].y;
                }
            }
            if (count == target_fingers) {
                double cx = sx / count;
                double cy = sy / count;
                if (!tracking) {
                    tracking = true;
                    fired = false;
                    anchor_x = cx;
                    anchor_y = cy;
                } else if (!fired) {
                    double dx_mm = (cx - anchor_x) / (double)res_x;
                    double dy_mm = (cy - anchor_y) / (double)res_y;
                    if (fabs(dx_mm) >= thresh_mm && fabs(dx_mm) > 1.8 * fabs(dy_mm)) {
                        bool swipe_left = (dx_mm < 0.0);
                        bool next_desk = invert ? !swipe_left : swipe_left;
                        send_desk_switch(ufd, next_desk);
                        fired = true;
                    }
                }
            } else if (count < target_fingers) {
                tracking = false;
                if (count == 0) fired = false;
            }
        }
    }

    ioctl(ufd, UI_DEV_DESTROY);
    close(ufd);
    if (tfd >= 0) close(tfd);
    return 0;
}
