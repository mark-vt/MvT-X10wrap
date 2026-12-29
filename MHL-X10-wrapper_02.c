#define _GNU_SOURCE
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
#include <strings.h>
#include <dirent.h>
#include <poll.h>
#include <pwd.h>
#include <grp.h>
#include <sys/types.h>
#include <sys/wait.h>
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
const char *sessionUser = NULL;   // nur relevant, wenn als root gestartet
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
        "  --no-grab       Do not grab input device (disables exclusive use)\n"
        "  --user=NAME     Session user for window control (only if started as root)\n",
        prog, debounceUs, INPUT_DEVICE );
}

// ========================== Window / Process helpers ========================
//
// Einheitliche Schnittstelle, unabhängig davon ob Wayland oder X11:
//
//   is_program_running()            Prozessname in /proc suchen
//   which_program_has_focus()       Fensterklasse des aktiven Fensters
//   start_program()                 Programm in der Benutzersitzung starten
//   bring_to_front_and_give_focus() Fenster nach vorne holen und fokussieren
//
// Backends (wm_init() wählt automatisch):
//   WM_KDE : kdotool (KWin-Scripting per D-Bus; Plasma unter Wayland und X11)
//   WM_X11 : xdotool + wmctrl (reine X11-Sitzung, unter Wayland nur XWayland)
//
// Läuft das Programm als root (System-Dienst), wechseln die Kindprozesse
// vor dem exec zum Benutzer der laufenden Sitzung, damit sie KWin über den
// Session-Bus erreichen. Läuft es schon als normaler Benutzer (User-Dienst),
// passiert nichts dergleichen.

#define RUN_TIMEOUT_ms 1500
#define MAX_ARGS       16

typedef enum { WM_NONE = 0, WM_KDE, WM_X11 } wm_backend_t;

static wm_backend_t wmBackend = WM_NONE;
static int   sessValid = 0;        // 1 = als root gestartet, Kinder wechseln den Benutzer
static uid_t sessUid;
static gid_t sessGid;
static char  sessName[64];
static char  sessHome[256];

// Session-Benutzer bestimmen (nur nötig, wenn wir als root laufen)
static void session_user_init(const char *name)
{
    struct passwd *pw = NULL;

    if (geteuid() != 0) return;

    if (name)
    {
        pw = getpwnam(name);
    }
    else
    {
        // ersten Benutzer mit laufender Sitzung suchen: /run/user/<uid>/bus
        DIR *d = opendir("/run/user");
        struct dirent *e;
        while (d && (e = readdir(d)))
        {
            char path[300];
            unsigned long u;
            if (!isdigit((unsigned char)e->d_name[0])) continue;
            u = strtoul(e->d_name, NULL, 10);
            if (u < 1000) continue;
            snprintf(path, sizeof path, "/run/user/%lu/bus", u);
            if (access(path, F_OK) == 0) { pw = getpwuid((uid_t)u); break; }
        }
        if (d) closedir(d);
    }

    if (!pw)
    {
        fprintf(stderr, "Kein Session-Benutzer gefunden (Option --user=NAME)\n");
        return;
    }
    sessUid = pw->pw_uid;
    sessGid = pw->pw_gid;
    snprintf(sessName, sizeof sessName, "%s", pw->pw_name);
    snprintf(sessHome, sizeof sessHome, "%s", pw->pw_dir);
    sessValid = 1;
}

// Wird im Kindprozess vor exec aufgerufen
static void child_enter_session(void)
{
    char buf[128];

    if (!sessValid) return;
    if (initgroups(sessName, sessGid) < 0 || setgid(sessGid) < 0 || setuid(sessUid) < 0)
        _exit(126);

    snprintf(buf, sizeof buf, "/run/user/%u", (unsigned)sessUid);
    setenv("XDG_RUNTIME_DIR", buf, 1);
    snprintf(buf, sizeof buf, "unix:path=/run/user/%u/bus", (unsigned)sessUid);
    setenv("DBUS_SESSION_BUS_ADDRESS", buf, 1);
    setenv("HOME", sessHome, 1);
    setenv("USER", sessName, 1);
    if (!getenv("WAYLAND_DISPLAY")) setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    if (!getenv("DISPLAY"))         setenv("DISPLAY", ":0", 1);
}

// Programm ohne Shell ausführen. stdout wird (falls out != NULL) in out
// abgelegt, ohne abschließendes Newline. Nach RUN_TIMEOUT_ms wird abgebrochen,
// damit ein hängendes KWin nicht die Tastenverarbeitung blockiert.
// Rückgabe: 0 = Exitcode 0, sonst -1
static int run_cmd(const char *const argv[], char *out, size_t outsz)
{
    int fd[2];
    pid_t pid;
    int st = 0, timedOut = 0;
    size_t len = 0;
    char tmp[64];
    char *buf = out ? out : tmp;
    size_t cap = out ? outsz : sizeof tmp;

    if (out && outsz) out[0] = '\0';
    if (cap == 0) return -1;
    if (pipe2(fd, O_CLOEXEC) < 0) return -1;

    pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return -1; }

    if (pid == 0)
    {
        int dn = open("/dev/null", O_RDWR);
        child_enter_session();
        dup2(dn, STDIN_FILENO);
        dup2(out ? fd[1] : dn, STDOUT_FILENO);
        if (!debugFlag) dup2(dn, STDERR_FILENO);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(fd[1]);
    for (;;)
    {
        struct pollfd p = { fd[0], POLLIN, 0 };
        int pr = poll(&p, 1, RUN_TIMEOUT_ms);
        ssize_t r;

        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) { timedOut = 1; break; }
        r = read(fd[0], buf + len, cap - 1 - len);
        if (r <= 0) break;                       // EOF
        len += (size_t)r;
        if (len >= cap - 1) break;               // Puffer voll
    }
    buf[len] = '\0';
    close(fd[0]);
    if (timedOut) kill(pid, SIGKILL);

    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }

    while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
        buf[--len] = '\0';

    if (timedOut) return -1;
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

// Einmal beim Programmstart aufrufen
int wm_init(const char *userName)
{
    char buf[64];
    const char *kde[] = { "kdotool", "--version", NULL };
    const char *x11[] = { "xdotool", "--version", NULL };

    session_user_init(userName);

    if (run_cmd(kde, buf, sizeof buf) == 0)
        wmBackend = WM_KDE;
    else if (run_cmd(x11, buf, sizeof buf) == 0)
        wmBackend = WM_X11;

    if (debugFlag)
        printf("Window backend: %s, session user: %s\n",
               wmBackend == WM_KDE ? "kdotool (KWin)" :
               wmBackend == WM_X11 ? "xdotool/wmctrl (X11)" : "NONE",
               sessValid ? sessName : "(current user)");

    return wmBackend != WM_NONE ? 0 : -1;
}

// 1 = Prozess mit diesem Namen läuft (wie pgrep -x), sonst 0
int is_program_running(const char *name)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    int found = 0;
    size_t nlen = strlen(name);

    if (!d) return 0;
    if (nlen > 15) nlen = 15;           // /proc/<pid>/comm ist auf 15 Zeichen gekürzt

    while (!found && (e = readdir(d)))
    {
        char path[64], comm[64];
        FILE *f;

        if (!isdigit((unsigned char)e->d_name[0])) continue;
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        f = fopen(path, "r");
        if (!f) continue;
        if (fgets(comm, sizeof comm, f))
        {
            comm[strcspn(comm, "\n")] = '\0';
            found = (strlen(comm) == nlen && strncmp(comm, name, nlen) == 0);
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

// Fensterklasse des fokussierten Fensters nach wmclass. 0 = Erfolg, -1 = Fehler.
// Vergleiche am besten mit strcasecmp(), die Schreibweise unterscheidet sich je Backend.
int which_program_has_focus(char *wmclass, size_t n)
{
    const char *kde[] = { "kdotool", "getactivewindow", "getwindowclassname", NULL };
    const char *x11[] = { "xdotool", "getactivewindow", "getwindowclassname", NULL };

    if (wmBackend == WM_KDE)      { if (run_cmd(kde, wmclass, n) < 0) return -1; }
    else if (wmBackend == WM_X11) { if (run_cmd(x11, wmclass, n) < 0) return -1; }
    else return -1;

    return wmclass[0] ? 0 : -1;
}

// Programm starten, z.B. { "vlc", NULL }. Der Start läuft über
// "systemd-run --user", dadurch erbt das Programm die Umgebung der
// Benutzersitzung (WAYLAND_DISPLAY, DISPLAY, ...) und wird nicht als
// Kindprozess dieses Dienstes geführt. 0 = gestartet, -1 = Fehler.
int start_program(const char *const argv[])
{
    const char *full[MAX_ARGS + 6];
    int n = 0, i;

    full[n++] = "systemd-run";
    full[n++] = "--user";
    full[n++] = "--collect";
    full[n++] = "--quiet";
    full[n++] = "--";
    for (i = 0; argv[i] && n < MAX_ARGS + 5; i++)
        full[n++] = argv[i];
    full[n] = NULL;

    return run_cmd(full, NULL, 0);
}

// Erstes Fenster der Klasse wmclass nach vorne holen und fokussieren.
// 0 = Erfolg, -1 = kein Fenster gefunden oder Fehler.
int bring_to_front_and_give_focus(const char *wmclass)
{
    char ids[512];
    char *nl;

    if (wmBackend == WM_KDE)
    {
        const char *s[] = { "kdotool", "search", "--class", wmclass, NULL };
        if (run_cmd(s, ids, sizeof ids) < 0 || !ids[0]) return -1;
        if ((nl = strchr(ids, '\n'))) *nl = '\0';       // erstes Fenster
        const char *a[] = { "kdotool", "windowactivate", ids, NULL };
        return run_cmd(a, NULL, 0);
    }
    if (wmBackend == WM_X11)
    {
        const char *a[] = { "wmctrl", "-x", "-a", wmclass, NULL };
        return run_cmd(a, NULL, 0);
    }
    return -1;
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
    if (!is_program_running("vlc")) {
        const char *cmd[] = { "vlc", NULL };
        if(debugFlag) printf("Starting VLC\n");
        start_program(cmd);
    } else {
        if(debugFlag) printf("Raising VLC\n");
        if (bring_to_front_and_give_focus("vlc") == 0) {
            usleep(150000);
            send_key_full(KEY_F);       // wie bisher: Vollbild umschalten
        }
    }
}
void fkt_VIDEO(void)       { PRF; }
void fkt_DVD(void)         { PRF; }
// - - -
void fkt_TEXT(void)
{
    PRF;
    if (is_program_running("dolphin")) {
        bring_to_front_and_give_focus("dolphin");
    } else {
        const char *cmd[] = { "dolphin", NULL };
        start_program(cmd);
    }
}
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
        { "user",    required_argument, 0, 'U' },
        { 0, 0, 0, 0 }
    };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,  &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    // SIGCHLD nicht ignorieren: run_cmd() braucht waitpid() mit Exit-Status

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

            case 'U':
                sessionUser = optarg;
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

    if (wm_init(sessionUser) < 0)
        fprintf(stderr, "Warnung: kein Fenster-Backend (kdotool bzw. xdotool) gefunden\n");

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
