/* uinput_test.c - A keyboard, a mouse and a gamepad made with uinput, for testing the input path
 * without hands at the MiSTer: MiSTer's main program takes them like real devices and passes
 * their events to the core. Runs on the MiSTer:
 *
 *     uinput_test STEP ...
 *
 * Steps, in order: key CODE (press and release), down CODE, up CODE (Linux key codes, e.g. 1 Esc,
 * 28 Enter, 103 Up, 108 Down), move DX DY, button left|right|middle (press and release),
 * wheel N, pad a|b|x|y|l|r|select|start (press and release), hat up|down|left|right (press and
 * release), stick X Y (left stick, -127..127, stays), wait MS. The devices appear first and main
 * gets three seconds to take them. The gamepad is a generic 0079:0006 pad, which main maps by
 * default (its button codes as misterclaw's). */
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { KEYBOARD, MOUSE, PAD };

static int make_device(const char *name, int kind)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        perror("/dev/uinput");
        exit(1);
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    if (kind == PAD) {
        ioctl(fd, UI_SET_EVBIT, EV_ABS);
        for (int k = BTN_TRIGGER; k <= BTN_BASE4; k++)
            ioctl(fd, UI_SET_KEYBIT, k);
        for (int a = ABS_X; a <= ABS_Y; a++) {
            struct uinput_abs_setup as;
            memset(&as, 0, sizeof as);
            as.code = a;
            as.absinfo.minimum = 0;
            as.absinfo.maximum = 255;
            as.absinfo.value = 128;
            ioctl(fd, UI_SET_ABSBIT, a);
            ioctl(fd, UI_ABS_SETUP, &as);
        }
        for (int a = ABS_HAT0X; a <= ABS_HAT0Y; a++) {
            struct uinput_abs_setup as;
            memset(&as, 0, sizeof as);
            as.code = a;
            as.absinfo.minimum = -1;
            as.absinfo.maximum = 1;
            ioctl(fd, UI_SET_ABSBIT, a);
            ioctl(fd, UI_ABS_SETUP, &as);
        }
    } else if (kind == MOUSE) {
        ioctl(fd, UI_SET_EVBIT, EV_REL);
        ioctl(fd, UI_SET_RELBIT, REL_X);
        ioctl(fd, UI_SET_RELBIT, REL_Y);
        ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
        ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
        ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
        ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
    } else {
        for (int k = 1; k < 248; k++)
            ioctl(fd, UI_SET_KEYBIT, k);
    }
    struct uinput_setup us;
    memset(&us, 0, sizeof us);
    us.id.bustype = BUS_USB;
    us.id.vendor = kind == PAD ? 0x0079 : 0x1234;
    us.id.product = kind == PAD ? 0x0006 : kind == MOUSE ? 0x5679 : 0x5678;
    snprintf(us.name, sizeof us.name, "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        perror("uinput setup");
        exit(1);
    }
    return fd;
}

static void emit(int fd, int type, int code, int value)
{
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.code = code;
    ev.value = value;
    if (write(fd, &ev, sizeof ev) != sizeof ev)
        perror("write");
}

static void sync_(int fd)
{
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; int code; } pad_buttons[] = {
        { "a", BTN_PINKIE }, { "b", BTN_TOP2 }, { "x", BTN_TOP }, { "y", BTN_THUMB2 }, { "l", BTN_THUMB },
        { "r", BTN_TRIGGER }, { "select", BTN_BASE3 }, { "start", BTN_BASE4 },
    };
    int kbd = make_device("pinedra test keyboard", KEYBOARD);
    int mouse = make_device("pinedra test mouse", MOUSE);
    int pad = make_device("pinedra test pad", PAD);
    usleep(3000 * 1000);
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (!strcmp(s, "key") && i + 1 < argc) {
            int k = atoi(argv[++i]);
            emit(kbd, EV_KEY, k, 1); sync_(kbd);
            usleep(80 * 1000);
            emit(kbd, EV_KEY, k, 0); sync_(kbd);
            usleep(80 * 1000);
        } else if ((!strcmp(s, "down") || !strcmp(s, "up")) && i + 1 < argc) {
            emit(kbd, EV_KEY, atoi(argv[++i]), s[0] == 'd'); sync_(kbd);
        } else if (!strcmp(s, "move") && i + 2 < argc) {
            emit(mouse, EV_REL, REL_X, atoi(argv[i + 1]));
            emit(mouse, EV_REL, REL_Y, atoi(argv[i + 2]));
            sync_(mouse);
            i += 2;
        } else if (!strcmp(s, "button") && i + 1 < argc) {
            const char *b = argv[++i];
            int code = !strcmp(b, "right") ? BTN_RIGHT : !strcmp(b, "middle") ? BTN_MIDDLE : BTN_LEFT;
            emit(mouse, EV_KEY, code, 1); sync_(mouse);
            usleep(80 * 1000);
            emit(mouse, EV_KEY, code, 0); sync_(mouse);
        } else if (!strcmp(s, "wheel") && i + 1 < argc) {
            emit(mouse, EV_REL, REL_WHEEL, atoi(argv[++i])); sync_(mouse);
        } else if (!strcmp(s, "pad") && i + 1 < argc) {
            const char *b = argv[++i];
            int code = -1;
            for (size_t k = 0; k < sizeof pad_buttons / sizeof pad_buttons[0]; k++)
                if (!strcmp(b, pad_buttons[k].name))
                    code = pad_buttons[k].code;
            if (code < 0) {
                fprintf(stderr, "unknown pad button %s\n", b);
                return 2;
            }
            emit(pad, EV_KEY, code, 1); sync_(pad);
            usleep(120 * 1000);
            emit(pad, EV_KEY, code, 0); sync_(pad);
            usleep(80 * 1000);
        } else if (!strcmp(s, "hat") && i + 1 < argc) {
            const char *d = argv[++i];
            int axis = (!strcmp(d, "left") || !strcmp(d, "right")) ? ABS_HAT0X : ABS_HAT0Y;
            int v = (!strcmp(d, "left") || !strcmp(d, "up")) ? -1 : 1;
            emit(pad, EV_ABS, axis, v); sync_(pad);
            usleep(120 * 1000);
            emit(pad, EV_ABS, axis, 0); sync_(pad);
            usleep(80 * 1000);
        } else if (!strcmp(s, "stick") && i + 2 < argc) {
            emit(pad, EV_ABS, ABS_X, 128 + atoi(argv[i + 1]));
            emit(pad, EV_ABS, ABS_Y, 128 + atoi(argv[i + 2]));
            sync_(pad);
            i += 2;
        } else if (!strcmp(s, "wait") && i + 1 < argc) {
            usleep(atoi(argv[++i]) * 1000);
        } else {
            fprintf(stderr, "unknown step %s\n", s);
            return 2;
        }
    }
    usleep(500 * 1000);
    ioctl(kbd, UI_DEV_DESTROY);
    ioctl(mouse, UI_DEV_DESTROY);
    ioctl(pad, UI_DEV_DESTROY);
    return 0;
}
