#include <linux/uinput.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>

int main(void) {
    int fd_out;
    struct uinput_setup usetup;

    /* 1️⃣ /dev/uinput öffnen */
    fd_out = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd_out < 0) {
        perror("open /dev/uinput");
        return 1;
    }

    /* 2️⃣ Event-Typen aktivieren */
    ioctl(fd_out, UI_SET_EVBIT, EV_KEY);
    ioctl(fd_out, UI_SET_EVBIT, EV_SYN);

    /* 3️⃣ Welche Taste(n) wir senden wollen */
    ioctl(fd_out, UI_SET_KEYBIT, KEY_SPACE);   // Beispiel: Leertaste
    ioctl(fd_out, UI_SET_KEYBIT, KEY_F);

    /* 4️⃣ Virtuelles Gerät definieren */
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor  = 0x1234;
    usetup.id.product = 0x5678;
    strcpy(usetup.name, "Virtual VLC Controller");

    ioctl(fd_out, UI_DEV_SETUP, &usetup);
    ioctl(fd_out, UI_DEV_CREATE);

    sleep(1);  // Kernel Zeit geben

    /* 5️⃣ Taste drücken + loslassen */
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));

    ev.type = EV_KEY;
    ev.code = KEY_SPACE;
    ev.value = 1;
    write(fd_out, &ev, sizeof(ev));

    ev.value = 0;
    write(fd_out, &ev, sizeof(ev));

    ev.type = EV_SYN;
    ev.code = SYN_REPORT;
    write(fd_out, &ev, sizeof(ev));

    sleep(1);

    /* 6️⃣ Gerät entfernen */
    ioctl(fd_out, UI_DEV_DESTROY);
    close(fd_out);

    return 0;
}
