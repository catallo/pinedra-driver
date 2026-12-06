# pads.py - N virtual gamepads (uinput) on the MiSTer, 2 to 6, for MiSTer's pads passed on by the core (core 1.6.0:
# pad 0 as before, pads 1 to 5 as events, ring types 5 to 14): the pads appear, then each taps L1 in turn, so that
# MiSTer's main program numbers them 1 to N (it numbers pads by their first use, not by when they appeared; a button
# has to come first, main passes no stick of a pad not yet numbered). Then pad k presses a button of its own (A, B,
# X, Y, L1, R1 for k = 1 to 6) and pushes its left stick right, then its right stick up; pad 1 presses Start last.
# A program then sees "MiSTer gamepad" to "MiSTer gamepad N" (ports/tools/sdl_input_test.c prints which). All stay
# HOLD seconds and leave. On the MiSTer: python3 pads.py [N] [HOLD]
import fcntl, os, struct, sys, time
N = int(sys.argv[1]) if len(sys.argv) > 1 else 2
HOLD = float(sys.argv[2]) if len(sys.argv) > 2 else 5.0
assert 2 <= N <= 6
UI_SET_EVBIT, UI_SET_KEYBIT, UI_SET_ABSBIT = 0x40045564, 0x40045565, 0x40045567
UI_DEV_CREATE, UI_DEV_DESTROY = 0x5501, 0x5502
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
BTN = {0x130: "A (south)", 0x131: "B (east)", 0x133: "X (north)", 0x134: "Y (west)", 0x136: "L1", 0x137: "R1",
       0x13b: "Start"}
OWN = [0x130, 0x131, 0x133, 0x134, 0x136, 0x137]
t0 = time.time()


def say(s):
    print("%5.1f %s" % (time.time() - t0, s), flush=True)


def ev(fd, t, c, v):
    os.write(fd, struct.pack("llHHi", 0, 0, t, c, v))
    os.write(fd, struct.pack("llHHi", 0, 0, EV_SYN, 0, 0))


def pad(name):
    fd = os.open("/dev/uinput", os.O_WRONLY | os.O_NONBLOCK)
    fcntl.ioctl(fd, UI_SET_EVBIT, EV_KEY)
    fcntl.ioctl(fd, UI_SET_EVBIT, EV_ABS)
    for b in range(0x130, 0x13e):
        fcntl.ioctl(fd, UI_SET_KEYBIT, b)
    for a in (0, 1, 3, 4, 16, 17):
        fcntl.ioctl(fd, UI_SET_ABSBIT, a)
    absmax = [0] * 64
    absmin = [0] * 64
    for a in (0, 1, 3, 4):
        absmax[a], absmin[a] = 32767, -32768
    for a in (16, 17):
        absmax[a], absmin[a] = 1, -1
    dev = struct.pack("80sHHHHi", name.encode(), 3, 0x2dc8, 0x310a, 0x114, 0)
    dev += struct.pack("64i", *absmax) + struct.pack("64i", *absmin) + struct.pack("64i", *([0] * 64)) * 2
    os.write(fd, dev)
    fcntl.ioctl(fd, UI_DEV_CREATE)
    return fd


def press(fd, b, who):
    say("%s presses %s" % (who, BTN[b]))
    ev(fd, EV_KEY, b, 1)
    time.sleep(0.25)
    ev(fd, EV_KEY, b, 0)
    time.sleep(0.5)


pads = []
for k in range(N):
    pads.append(pad("Test pad %d" % (k + 1)))
    say("pad %d there" % (k + 1))
    time.sleep(0.7)
time.sleep(1.5)
for k in range(N):
    say("pad %d taps L1 (MiSTer's player %d)" % (k + 1, k + 1))
    ev(pads[k], EV_KEY, 0x136, 1)
    time.sleep(0.15)
    ev(pads[k], EV_KEY, 0x136, 0)
    time.sleep(0.6)
for k in range(N):
    press(pads[k], OWN[k], "pad %d" % (k + 1))
    say("pad %d pushes its left stick right, then its right stick up" % (k + 1))
    ev(pads[k], EV_ABS, 0, 30000)
    time.sleep(0.4)
    ev(pads[k], EV_ABS, 0, 0)
    time.sleep(0.3)
    ev(pads[k], EV_ABS, 4, -30000)
    time.sleep(0.4)
    ev(pads[k], EV_ABS, 4, 0)
    time.sleep(0.5)
press(pads[0], 0x13b, "pad 1")
time.sleep(HOLD)
for fd in reversed(pads):
    fcntl.ioctl(fd, UI_DEV_DESTROY)
    os.close(fd)
say("pads gone")
