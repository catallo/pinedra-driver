/* evgrab_test.c - Is an input device grabbed by another process (MiSTer's main), and what
 * events does this process get from it?   evgrab_test /dev/input/eventN [SECONDS] */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    int fd = open(argv[1], O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        perror(argv[1]);
        return 1;
    }
    char name[128] = "";
    ioctl(fd, EVIOCGNAME(sizeof name), name);
    int r = ioctl(fd, EVIOCGRAB, 1);
    printf("%s (%s): grab %s\n", argv[1], name, r == 0 ? "ok (nobody else had it)" : strerror(errno));
    if (r == 0)
        ioctl(fd, EVIOCGRAB, 0);
    int secs = argc > 2 ? atoi(argv[2]) : 5, n = 0;
    time_t end = time(NULL) + secs;
    while (time(NULL) < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 200) > 0) {
            struct input_event ev;
            while (read(fd, &ev, sizeof ev) == sizeof ev)
                if (ev.type == EV_KEY || ev.type == EV_REL) {
                    printf("  type %d code %d value %d\n", ev.type, ev.code, ev.value);
                    n++;
                }
        }
    }
    printf("%d key/motion events\n", n);
    return 0;
}
