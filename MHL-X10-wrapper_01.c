#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <getopt.h>
#include <ctype.h>
// #include <systemd/sd-daemon.h>

// ========================== Definitions =====================================

#define DEBOUNCE_us 120000     // Debounce keys, value in uSec, 120'000 = is 120ms

#define INPUT_DEVICE "/dev/input/by-id/usb-X10_Wireless_Technology_Inc_USB_Receiver-event-if00"
#define OUTPUT_DEVICE "MHL_X10_Wrapper"

#define VLC_DBUS_CMD \
"qdbus org.mpris.MediaPlayer2.vlc " \
"/org/mpris/MediaPlayer2 " \
"org.mpris.MediaPlayer2.Player.PlayPause"

#define PRF if(debugFlag) printf("%s\n", __func__)

#define K_RELEASED (0)
#define K_PRESSED  (1)
#define K_REPEATED (2)

#define KEY_DELAY_ms  800
#define KEY_REPEAT_ms 150

// ========================== Code Definitions ================================
void send_key_full(int key);

// ========================== VARIABLES =======================================

char version[] = "Version 1.0";

int debugFlag = 0;
int debounceFlag = 1;
const char *inputDevice = INPUT_DEVICE;
int grabEnabled = 1;
unsigned long debounceUs = DEBOUNCE_us;

int fd_in  = -1;
int fd_out = -1;
struct input_event ev;
volatile sig_atomic_t running = 1;

int usedOutputKeys[] = {
    KEY_F4, KEY_ESC, KEY_SPACE, KEY_ENTER, KEY_PAGEDOWN, KEY_PAGEUP,
    KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN,
    KEY_LEFTSHIFT, KEY_LEFTCTRL, KEY_LEFTALT,
    KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
    KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
    KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
    KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
    KEY_COMMA, KEY_DOT, KEY_MINUS,
    KEY_KPPLUS, KEY_KPMINUS, KEY_KPENTER, KEY_KPCOMMA, KEY_KPSLASH, KEY_KPASTERISK,
    KEY_MUTE, KEY_VOLUMEDOWN, KEY_VOLUMEUP
};
const int numOutKeys = sizeof(usedOutputKeys) / sizeof(usedOutputKeys[0]);

// ========================== CODE ============================================

const char* ev_type_to_string(__u16 type) {
    switch (type) {
        case EV_SYN: return "EV_SYN";
        case EV_KEY: return "EV_KEY";
        case EV_REL: return "EV_REL";
        case EV_ABS: return "EV_ABS";
        case EV_MSC: return "EV_MSC";
        case EV_SW:  return "EV_SW";
        case EV_LED: return "EV_LED";
        case EV_SND: return "EV_SND";
        case EV_REP: return "EV_REP";
        case EV_FF:  return "EV_FF";
        case EV_PWR: return "EV_PWR";
        case EV_FF_STATUS: return "EV_FF_STATUS";
        default: return "UNKNOWN";
    }
}

// For ending the program
void handle_sigterm(int sig)
{
    (void)sig;
    running = 0;
}

void print_usage(const char *prog)
{
    printf(
        "Usage: %s [options]\n\n"
        "Options:\n"
        "  -l              Enable debug logging\n"
        "  -d <usec>       Set debounce time (microseconds), 0=disable, default: %lu\n"
        "  -h, --help      Show this help\n"
        "  -v, --version   Show version\n"
        "  --device=PATH   Input device, default:'%s'\n"
        "  --no-grab       Do not grab input device (disables exclusive use)\n",
        prog, debounceUs, INPUT_DEVICE );
}

// Check if VLC is already running
int vlc_running(void)
{
    return system("/usr/bin/pgrep -x vlc > /dev/null") == 0;
}

// Start VLC
int vlc_start(void)
{
    // return system("/usr/bin/vlc >/dev/null 2>&1 &") == 0;
    return system("systemctl --user start MHL-vlc-starter.service");
}

// Bring VLC to the front and put focus on it (and then toggle fullscreen/window)
int vlc_raise(void)
{
    int result =0;
    int toggle = 0;
    if( system(
        "/usr/bin/qdbus org.mpris.MediaPlayer2.vlc "
        "/org/mpris/MediaPlayer2 "
        "org.mpris.MediaPlayer2.Raise" ) == 0)
    {
        usleep(100000);

        send_key_full(KEY_F);
        /*
        if( toggle )
        {
            result = system("qdbus org.mpris.MediaPlayer2.vlc "
                            "/org/mpris/MediaPlayer2 "
                            "org.freedesktop.DBus.Properties.Set "
                            "org.mpris.MediaPlayer2.Player Fullscreen boolean:true");
        }
        else
        {
            result = system("qdbus org.mpris.MediaPlayer2.vlc "
                            "/org/mpris/MediaPlayer2 "
                            "org.freedesktop.DBus.Properties.Set "
                            "org.mpris.MediaPlayer2.Player Fullscreen boolean:false");
        } */
        toggle ^= 1;
    }
    return result;
}

// - - - - - - - - - - - - - - - - - - - - - -

int dolphin_start(void)
{
    int running = system("pgrep -x dolphin > /dev/null");

    if (running == 0) {
        // Dolphin läuft → Fenster in den Vordergrund
        system("wmctrl -xa dolphin");
    } else {
        // Dolphin läuft nicht → starten
        system("dolphin &");
    }

    return 0;
}

// - - - - - - - - - - - - - - - - - - - - - -

void send_key_half(int key, int state)
{
    struct input_event evnt;

    memset(&evnt, 0, sizeof(evnt));
    evnt.type = EV_KEY;
    evnt.code = key;
    evnt.value = state;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.type = EV_SYN;
    evnt.code = SYN_REPORT;
    write(fd_out, &evnt, sizeof(evnt));
}

void send_key_full(int key)
{
    struct input_event evnt;

    memset(&evnt, 0, sizeof(evnt));
    evnt.type = EV_KEY;
    evnt.code = key;
    evnt.value = K_PRESSED;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.value = K_RELEASED;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.type = EV_SYN;
    evnt.code = SYN_REPORT;
    write(fd_out, &evnt, sizeof(evnt));
}

void send_key_combi(int key1, int key2)
{
    struct input_event evnt;

    memset(&evnt, 0, sizeof(evnt));
    evnt.type = EV_KEY;
    evnt.code = key1;
    evnt.value = K_PRESSED;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.code = key2;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.value = K_RELEASED;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.code = key1;
    write(fd_out, &evnt, sizeof(evnt));

    evnt.type = EV_SYN;
    evnt.code = SYN_REPORT;
    write(fd_out, &evnt, sizeof(evnt));
}

// - - - - - - - - - - - - - - - - - - - - - -

void fkt_POWER(void)       { PRF; send_key_combi(KEY_LEFTALT, KEY_F4); }
// - - -
void fkt_TV( void )
{
    if (!vlc_running()) {
        if(debugFlag) printf("Starting VLC\n");
        vlc_start();
    } else {
        if(debugFlag) printf("Raising VLC\n");
        vlc_raise();
    }
}
void fkt_VIDEO(void)       { PRF; }
void fkt_DVD(void)         { PRF; }
// - - -
void fkt_TEXT(void)        { PRF; dolphin_start(); }
void fkt_AUDIO(void)       { PRF; }
void fkt_RADIO(void)       { PRF; }
// - - -
void fkt_EPG(void)         { PRF; }
void fkt_IMAGES(void)      { PRF; send_key_full(KEY_I); }
void fkt_INFO(void)        { PRF; send_key_combi(KEY_LEFTCTRL,KEY_J);  }
// - - -
void fkt_MENU(void)        { PRF; send_key_combi(KEY_LEFTCTRL  , KEY_L); }
// void fkt_MENU(void)        { PRF; send_key_combi(KEY_LEFTALT  , KEY_UP); }
void fkt_LEFT(void)        { PRF; send_key_full(KEY_LEFT); }
void fkt_UP(void)          { PRF; send_key_full(KEY_UP); }
void fkt_OK(void)          { PRF; send_key_full(KEY_ENTER); }
void fkt_DOWN(void)        { PRF; send_key_full(KEY_DOWN); }
void fkt_RIGHT(void)       { PRF; send_key_full(KEY_RIGHT); }
void fkt_BACK(void)        { PRF; send_key_full(KEY_ESC); }
// - - -
void fkt_VOLUMEUP(void)    { PRF; send_key_full(KEY_VOLUMEUP); }
void fkt_VOLUMEDOWN(void)  { PRF; send_key_full(KEY_VOLUMEDOWN); }
void fkt_MUTE(void)        { PRF; send_key_full(KEY_MUTE); }
void fkt_SELECT(void)      { PRF; send_key_full(KEY_F); }
void fkt_CHANNELUP(void)   { PRF; send_key_full(KEY_N); }
void fkt_CHANNELDOWN(void) { PRF; send_key_full(KEY_P); }
void fkt_LAST(void)        { PRF; }
// - - -
void fkt_RED(void)         { PRF; send_key_full(KEY_B); }
void fkt_GREEN(void)       { PRF; send_key_full(KEY_V); }
void fkt_YELLOW(void)      { PRF; send_key_full(KEY_KPMINUS); }
void fkt_BLUE(void)        { PRF; send_key_full(KEY_KPPLUS); }
// - - -
void fkt_STOP(void)        { PRF; send_key_full(KEY_S); }
void fkt_PAUSE(void)       { PRF; send_key_full(KEY_SPACE); }
void fkt_PLAY(void)        { PRF; send_key_full(KEY_SPACE); }
// - - -
void fkt_PREVIOUS(void)    { PRF; send_key_combi(KEY_LEFTCTRL,KEY_LEFT); }
void fkt_CAMERA(void)      { PRF; send_key_full(KEY_A); }
void fkt_NEXT(void)        { PRF; send_key_combi(KEY_LEFTCTRL,KEY_RIGHT); }
// - - -
void fkt_REWIND(void)      { PRF; send_key_combi(KEY_LEFTALT  , KEY_LEFT); }
void fkt_RECORD(void)      { PRF; send_key_combi(KEY_LEFTSHIFT, KEY_R); }
void fkt_FORWARD(void)     { PRF; send_key_combi(KEY_LEFTALT  , KEY_RIGHT); }
// - - -
void fkt_NUMERIC_0(void)   { PRF; send_key_full(KEY_0); }
void fkt_NUMERIC_1(void)   { PRF; send_key_full(KEY_1); }
void fkt_NUMERIC_2(void)   { PRF; send_key_full(KEY_2); }
void fkt_NUMERIC_3(void)   { PRF; send_key_full(KEY_3); }
void fkt_NUMERIC_4(void)   { PRF; send_key_full(KEY_4); }
void fkt_NUMERIC_5(void)   { PRF; send_key_full(KEY_5); }
void fkt_NUMERIC_6(void)   { PRF; send_key_full(KEY_6); }
void fkt_NUMERIC_7(void)   { PRF; send_key_full(KEY_7); }
void fkt_NUMERIC_8(void)   { PRF; send_key_full(KEY_8); }
void fkt_NUMERIC_9(void)   { PRF; send_key_full(KEY_9); }

// - - - - - - - - - - - - - - - - - - - - - -

void (*inputKeys[])(void) = {
    [103] = fkt_UP,
    [105] = fkt_LEFT,
    [106] = fkt_RIGHT,
    [108] = fkt_DOWN,
    [113] = fkt_MUTE,
    [114] = fkt_VOLUMEDOWN,
    [115] = fkt_VOLUMEUP,
    [116] = fkt_POWER,
    [119] = fkt_PAUSE,
    [128] = fkt_STOP,
    [139] = fkt_MENU,
    [158] = fkt_BACK,
    [159] = fkt_FORWARD,
    [167] = fkt_RECORD,
    [168] = fkt_REWIND,
    [207] = fkt_PLAY,
    [212] = fkt_CAMERA,
    [352] = fkt_OK,
    [353] = fkt_SELECT,
    [358] = fkt_INFO,
    [365] = fkt_EPG,
    [377] = fkt_TV,
    [385] = fkt_RADIO,
    [388] = fkt_TEXT,
    [389] = fkt_DVD,
    [392] = fkt_AUDIO,
    [393] = fkt_VIDEO,
    [398] = fkt_RED,
    [399] = fkt_GREEN,
    [400] = fkt_YELLOW,
    [401] = fkt_BLUE,
    [402] = fkt_CHANNELUP,
    [403] = fkt_CHANNELDOWN,
    [405] = fkt_LAST,
    [407] = fkt_NEXT,
    [412] = fkt_PREVIOUS,
    [442] = fkt_IMAGES,
    [512] = fkt_NUMERIC_0,
    [513] = fkt_NUMERIC_1,
    [514] = fkt_NUMERIC_2,
    [515] = fkt_NUMERIC_3,
    [516] = fkt_NUMERIC_4,
    [517] = fkt_NUMERIC_5,
    [518] = fkt_NUMERIC_6,
    [519] = fkt_NUMERIC_7,
    [520] = fkt_NUMERIC_8,
    [521] = fkt_NUMERIC_9
};
const unsigned int numInpKeys = sizeof(inputKeys) / sizeof(inputKeys[0]);

// - - - - - - - - - - - - - - - - - - - - - -

int main(int argc, char *argv[]) {
    int i;
    unsigned int event;
    unsigned int event_last = 0;
    unsigned long long int us_now;
    unsigned long long int us_last = 0;
    unsigned long long int us_delta;
    struct uinput_setup usetup;
    int uinput_init_failed;
    int opt;
    int optIndex = 0;
    int rep[2] = {KEY_DELAY_ms, KEY_REPEAT_ms};

    static struct option long_options[] = {
        { "help",    no_argument,       0, 'h' },
        { "version", no_argument,       0, 'v' },
        { "device",  required_argument, 0, 'D' },
        { "no-grab", no_argument,       0, 'g' },
        { 0, 0, 0, 0 }
    };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);

    while ((opt = getopt_long(argc, argv, "ld:hv", long_options, &optIndex)) != -1)
    {
        switch (opt)
        {
            case 'l':
                debugFlag = 1;
                break;

            case 'd':
                debounceUs = strtoul(optarg, NULL, 10);
                debounceFlag = (debounceUs) ? 1 : 0;
                break;

            case 'D':
                inputDevice = optarg;
                break;

            case 'g':
                grabEnabled = 0;
                break;

            case 'v':
                printf("MHL X10 Wrapper %s\n", version);
                return 0;

            case 'h':
            default:
                print_usage(argv[0]);
                return 0;
        }
    }

    if (optind < argc)          // optind comes from getopt.h
    {
        if (isdigit((unsigned char)argv[optind][0]))
        {
            debounceUs = strtoul(argv[optind], NULL, 10);
            debounceFlag = 1;
        }
        else
        {
            fprintf(stderr, "Invalid argument: %s\n", argv[optind]);
            return 1;
        }
    }

    for (i = 0; i < argc; i++)
    {
        printf("%s\n", argv[i]);
    }

    // - - - - - - - - - - - - - - - - - - - - - - -

    /* 1 /dev/uinput öffnen */
    fd_out = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd_out < 0)
    {
        perror("open /dev/uinput");
        return 1;
    }

    /* 2 activate Event-Types */
    ioctl(fd_out, UI_SET_EVBIT, EV_KEY);
    ioctl(fd_out, UI_SET_EVBIT, EV_SYN);

    /* 3 publish/specify/configure keys we want to send */
    for( i=0; i < numOutKeys; i++)
        ioctl(fd_out, UI_SET_KEYBIT, usedOutputKeys[i]);

    /* 4 define our new device */
    memset(&usetup, 0, sizeof(usetup));
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor  = 0x1234;
    usetup.id.product = 0x5678;
    strcpy(usetup.name, OUTPUT_DEVICE);

    /* 5 create our output device */
    ioctl(fd_out, UI_DEV_SETUP, &usetup);
    uinput_init_failed = ioctl(fd_out, UI_DEV_CREATE);
    if(uinput_init_failed < 0)
    {
        perror("UI_DEV_CREATE");
        running = 0;
    }

    // - - - - - - - - - - - - - - - - - - - - - - -

    /* 1. Open my raw input device */
    fd_in = open(inputDevice, O_RDONLY | O_CLOEXEC);
    if (fd_in < 0) {
        perror("open");
        return 1;
    }


    /* 2. exclusive GRAB */
    if (grabEnabled)
    {
        if (ioctl(fd_in, EVIOCGRAB, 1) < 0)
        {
            perror("EVIOCGRAB failed");
            close(fd_in);
            return 1;
        }
    }

    if( ioctl(fd_in, EVIOCSREP, rep) < 0)
    {
        perror("EVIOCSREP failed");
        close(fd_in);
        return 1;
    }


    // sd_notifyf(0, "STATUS=Listening on %s", inputDevice);

    /* 3. Listen to events from this raw input device */
    if(debugFlag) printf("Listening on %s …\n", inputDevice);
    while( running )
    {
        // finish if we cannot read from it
        ssize_t n = read(fd_in, &ev, sizeof(ev));
        if (n < (ssize_t)sizeof(ev))
        {
            perror("read");
            break;
        }

        // We only care about Key-Events, others discarded/ignored
        if( ev.type == EV_KEY )
        {
            event = ev.code;               // get code of key ()

            // if(debugFlag) printf("EVENT → 0x%x (=%u) Val:%u\n", event,event,ev.value);

            // ev.value:  0 = release, 1=press, 2 = repeat
            switch(ev.value)
            {
                case K_PRESSED:
                    if(debugFlag) printf("Key pressed → 0x%x (=%u)\n", event,event);
                    if(debounceFlag)
                    {
                        us_now = ev.time.tv_sec;       // put seconds to variable
                        us_now *= 1000000;             // x 1 million = micro seconds
                        us_now += ev.time.tv_usec;     // add microsecond part
                        us_delta = us_now - us_last;   // delta T to previous event
                        // if same key as last time and inside DEBOUNCE time -> ignore
                        if( (event == event_last) && (us_delta < debounceUs ) )
                        {
                            if(debugFlag) printf("Debounce:0x%x %llu\n", event, us_delta );
                            break;
                        }
                        us_last = us_now;              // remember time for next event for debouncing
                    }

                    if( (event < numInpKeys) && (inputKeys[event] != 0) )
                        inputKeys[event]();

                    event_last = event;
                    break;

                case K_REPEATED:
                    if(debugFlag) printf("Repeat:→ 0x%x (=%u) at %lu.%lu\n",
                            event, event, ev.time.tv_sec, ev.time.tv_usec);
                    /* repeats no to be debounced, but only if same key */
                    if (event == event_last)
                    {
                        // Check for valid Event code and call respective function
                        if( (event < numInpKeys) && (inputKeys[event] != 0) )
                            inputKeys[event]();
                    }
                    break;

                case K_RELEASED:
                    if(debugFlag) printf("Released:→ 0x%x (=%u)\n",
                            event, event);
                    event_last = 0xffffffff;
                    break;

                default:
                    // do nothing with other event values
                    if(debugFlag) printf("Unknown ev.value:→ 0x%x (=%u) = %u\n",
                            event, event, ev.value);
                    break;
            }

            event_last = event;
        }
        else
        {
            if(debugFlag) printf("Unhandled ev.type: 0x%x : %s \n", ev.type, ev_type_to_string(ev.type));
        }

    }

    // - - - - - - - - - - - - - - - - - - - - - -

    if (grabEnabled && fd_in >= 0)
        ioctl(fd_in, EVIOCGRAB, 0);

    if (fd_in >= 0)
        close(fd_in);

    if (fd_out >= 0) {
        ioctl(fd_out, UI_DEV_DESTROY);
        close(fd_out);
    }

    return 0;
}
