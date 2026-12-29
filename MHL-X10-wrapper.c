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

#define DEBOUNCE_us 30000     // Debounce keys, value in uSec, 30'000 = is 30ms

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
const char *wmName = NULL;        // Backend erzwingen: kde, sway, hyprland, x11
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
        "  --user=NAME     Session user for window control (only if started as root)\n"
        "  --wm=NAME       Window backend: auto (default), kde, sway, hyprland, x11\n",
        prog, debounceUs, INPUT_DEVICE );
}

// ========================== Window / Process helpers ========================
//
// Einheitliche Schnittstelle, unabhängig vom Display-Server / Compositor:
//
//   is_program_running()            Prozessname in /proc suchen
//   which_program_has_focus()       Fensterklasse (app_id) des aktiven Fensters
//   start_program()                 Programm in der Benutzersitzung starten
//   bring_to_front_and_give_focus() Fenster nach vorne holen und fokussieren
//   has_focus()                     Hilfsfunktion: hat Programm "name" den Fokus?
//
// Backends (wm_init() erkennt automatisch, oder per --wm=NAME):
//   WM_KDE  : kdotool  (KWin-Scripting; Plasma unter Wayland und X11)
//   WM_SWAY : swaymsg  (Sway, IPC-Socket)
//   WM_HYPR : hyprctl  (Hyprland, IPC-Socket)
//   WM_X11  : xdotool + wmctrl (reine X11-Sitzung; unter Wayland nur
//             XWayland-Fenster, daher nur Notlösung)
//
// Nicht unterstützt: GNOME unter Wayland (Mutter bietet ohne Shell-Erweiterung
// keine Schnittstelle dafür).
//
// Läuft das Programm als root (System-Dienst), wechseln die Kindprozesse
// vor dem exec zum Benutzer der laufenden Sitzung und bekommen die nötigen
// Umgebungsvariablen (XDG_RUNTIME_DIR, DBUS_SESSION_BUS_ADDRESS, SWAYSOCK,
// HYPRLAND_INSTANCE_SIGNATURE). Läuft es als normaler Benutzer (User-Dienst),
// werden fehlende Variablen nur ergänzt.
//
// Der Klassenname wird je Compositor unterschiedlich geschrieben
// (z.B. "dolphin" bei KWin, "org.kde.dolphin" bei Sway). Die Funktionen
// zum Raisen suchen deshalb nach einem Namensbestandteil, und has_focus()
// vergleicht ohne Beachtung von Groß-/Kleinschreibung als Teilstring.

#define RUN_TIMEOUT_ms 1500
#define MAX_ARGS       16
#define TREE_MAX       (512 * 1024)     // Puffer für get_tree / clients

typedef enum { WM_NONE = 0, WM_KDE, WM_SWAY, WM_HYPR, WM_X11 } wm_backend_t;

static wm_backend_t wmBackend = WM_NONE;
static int   sessValid  = 0;       // Session-Benutzer bekannt
static int   sessSwitch = 0;       // 1 = als root gestartet, Kinder wechseln den Benutzer
static uid_t sessUid;
static gid_t sessGid;
static char  sessName[64];
static char  sessHome[256];
static char  swaySock[600];        // /run/user/<uid>/sway-ipc.<uid>.<pid>.sock
static char  hyprSig[256];         // Instanz-Signatur von Hyprland

// - - - - - - - - - - - - - - - - - - - - - - Session / Prozess-Start - - - -

// Session-Benutzer bestimmen
static void session_user_init(const char *name)
{
    struct passwd *pw = NULL;

    if (geteuid() != 0)
    {
        pw = getpwuid(geteuid());
        sessSwitch = 0;
    }
    else
    {
        sessSwitch = 1;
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

// IPC-Sockets von Sway und Hyprland des Session-Benutzers suchen
static void session_env_scan(void)
{
    char dir[300];
    DIR *d;
    struct dirent *e;
    int k;

    if (!sessValid) return;

    // Sway: /run/user/<uid>/sway-ipc.<uid>.<pid>.sock
    snprintf(dir, sizeof dir, "/run/user/%u", (unsigned)sessUid);
    d = opendir(dir);
    while (d && (e = readdir(d)))
        if (strncmp(e->d_name, "sway-ipc.", 9) == 0)
            snprintf(swaySock, sizeof swaySock, "%s/%s", dir, e->d_name);
    if (d) closedir(d);

    // Hyprland: <base>/<signatur>/ mit base = /run/user/<uid>/hypr (neu) oder /tmp/hypr (alt)
    for (k = 0; k < 2 && !hyprSig[0]; k++)
    {
        if (k == 0) snprintf(dir, sizeof dir, "/run/user/%u/hypr", (unsigned)sessUid);
        else        snprintf(dir, sizeof dir, "/tmp/hypr");
        d = opendir(dir);
        while (d && (e = readdir(d)))
            if (strchr(e->d_name, '_') && !strchr(e->d_name, '.'))
                snprintf(hyprSig, sizeof hyprSig, "%s", e->d_name);
        if (d) closedir(d);
    }
}

// Wird im Kindprozess vor exec aufgerufen
static void child_enter_session(void)
{
    char buf[300];

    if (!sessValid) return;

    if (sessSwitch)
    {
        if (initgroups(sessName, sessGid) < 0 || setgid(sessGid) < 0 || setuid(sessUid) < 0)
            _exit(126);
        setenv("HOME", sessHome, 1);
        setenv("USER", sessName, 1);
    }

    snprintf(buf, sizeof buf, "/run/user/%u", (unsigned)sessUid);
    if (sessSwitch || !getenv("XDG_RUNTIME_DIR"))
        setenv("XDG_RUNTIME_DIR", buf, 1);

    snprintf(buf, sizeof buf, "unix:path=/run/user/%u/bus", (unsigned)sessUid);
    if (sessSwitch || !getenv("DBUS_SESSION_BUS_ADDRESS"))
        setenv("DBUS_SESSION_BUS_ADDRESS", buf, 1);

    if (swaySock[0] && (sessSwitch || !getenv("SWAYSOCK")))
        setenv("SWAYSOCK", swaySock, 1);
    if (hyprSig[0] && (sessSwitch || !getenv("HYPRLAND_INSTANCE_SIGNATURE")))
        setenv("HYPRLAND_INSTANCE_SIGNATURE", hyprSig, 1);

    if (!getenv("DISPLAY"))
        setenv("DISPLAY", ":0", 1);
}

// Programm ohne Shell ausführen. stdout wird (falls out != NULL) in out
// abgelegt, ohne abschließendes Newline. Nach RUN_TIMEOUT_ms ohne Daten wird
// abgebrochen, damit ein hängender Compositor nicht die Tastenverarbeitung
// blockiert. Rückgabe: 0 = Exitcode 0, sonst -1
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
        char path[300], comm[64];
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

// - - - - - - - - - - - - - - - - - - - - - - Mini-JSON (swaymsg / hyprctl) -

// Zeiger hinter den JSON-String, der bei p (auf dem öffnenden ") beginnt
static const char *json_skip_string(const char *p)
{
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : p;
}

// Wert (als Zeiger) des Schlüssels key auf oberster Ebene des Objekts, das bei
// obj ('{') beginnt. NULL, wenn nicht vorhanden.
static const char *json_obj_value(const char *obj, const char *key)
{
    size_t klen = strlen(key);
    int depth = 0;
    const char *p = obj;

    while (*p)
    {
        if (*p == '"')
        {
            const char *e = json_skip_string(p);
            const char *q = e;
            while (isspace((unsigned char)*q)) q++;
            if (depth == 1 && *q == ':' &&
                (size_t)(e - p) == klen + 2 && strncmp(p + 1, key, klen) == 0)
            {
                q++;
                while (isspace((unsigned char)*q)) q++;
                return q;
            }
            p = e;
            continue;
        }
        if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') { if (--depth <= 0) return NULL; }
        p++;
    }
    return NULL;
}

// JSON-String-Wert nach dst kopieren. -1, wenn v kein nichtleerer String ist.
static int json_copy_string(const char *v, char *dst, size_t n)
{
    size_t i = 0;

    if (!v || *v != '"' || n == 0) return -1;
    for (v++; *v && *v != '"' && i + 1 < n; v++)
    {
        if (*v == '\\' && v[1]) v++;
        dst[i++] = *v;
    }
    dst[i] = '\0';
    return i ? 0 : -1;
}

// Nächstes Vorkommen von "key": "wert" (auf beliebiger Tiefe) ab *pp.
// Setzt *pp hinter den Wert. 0 = gefunden.
static int json_next_string(const char **pp, const char *key, char *dst, size_t n)
{
    size_t klen = strlen(key);
    const char *p = *pp;

    while (*p)
    {
        if (*p == '"')
        {
            const char *e = json_skip_string(p);
            const char *q = e;
            while (isspace((unsigned char)*q)) q++;
            if (*q == ':' && (size_t)(e - p) == klen + 2 && strncmp(p + 1, key, klen) == 0)
            {
                q++;
                while (isspace((unsigned char)*q)) q++;
                if (*q == '"' && json_copy_string(q, dst, n) == 0)
                {
                    *pp = json_skip_string(q);
                    return 0;
                }
            }
            p = e;
            continue;
        }
        p++;
    }
    return -1;
}

// Argument darf nicht in Sway-/Hyprland-Kommandos eingeschleust werden
static int unsafe_arg(const char *s)
{
    for (; *s; s++)
        if (*s == '"' || *s == '\\' || *s == '\'' || *s == ';' || *s == ',' ||
            (unsigned char)*s < 0x20)
            return 1;
    return 0;
}

// Befehlszeile für "exec" im Compositor bauen (Argumente einzeln in '...')
static int build_cmdline(const char *const argv[], char *dst, size_t n)
{
    size_t len = 0;
    int i;

    for (i = 0; argv[i]; i++)
    {
        const char *s = argv[i];
        const char *c;
        size_t sl = strlen(s);
        int plain = (sl > 0);

        for (c = s; *c; c++)
        {
            if (*c == '\'' || *c == ',' || *c == ';' || (unsigned char)*c < 0x20)
                return -1;
            if (!isalnum((unsigned char)*c) && !strchr("_./:=@%+-", *c))
                plain = 0;
        }
        if (len + sl + 4 > n) return -1;       // Platz für Leerzeichen, 2 Quotes, NUL
        if (i) dst[len++] = ' ';
        if (!plain) dst[len++] = '\'';
        memcpy(dst + len, s, sl);
        len += sl;
        if (!plain) dst[len++] = '\'';
    }
    dst[len] = '\0';
    return len ? 0 : -1;
}

// - - - - - - - - - - - - - - - - - - - - - - Backend: KDE (kdotool) - - - - -

static int kde_raise(const char *cls)
{
    char ids[512];
    char *nl;
    const char *s[] = { "kdotool", "search", "--class", cls, NULL };

    if (run_cmd(s, ids, sizeof ids) < 0 || !ids[0]) return -1;
    if ((nl = strchr(ids, '\n'))) *nl = '\0';           // erstes Fenster
    {
        const char *a[] = { "kdotool", "windowactivate", ids, NULL };
        return run_cmd(a, NULL, 0);
    }
}

// - - - - - - - - - - - - - - - - - - - - - - Backend: Sway - - - - - - - - -

// Sucht im get_tree-JSON den Knoten mit "focused": true und liefert dessen
// app_id (Wayland) oder window_properties.class (XWayland).
static int sway_focused_class(const char *json, char *dst, size_t n)
{
    const char *p = json;

    while (*p)
    {
        if (*p == '"') { p = json_skip_string(p); continue; }
        if (*p == '{')
        {
            const char *v = json_obj_value(p, "focused");
            if (v && strncmp(v, "true", 4) == 0)
            {
                const char *wp;
                if (json_copy_string(json_obj_value(p, "app_id"), dst, n) == 0)
                    return 0;
                wp = json_obj_value(p, "window_properties");
                if (wp && *wp == '{' &&
                    json_copy_string(json_obj_value(wp, "class"), dst, n) == 0)
                    return 0;
                return -1;
            }
        }
        p++;
    }
    return -1;
}

static int sway_focused(char *dst, size_t n)
{
    const char *a[] = { "swaymsg", "-r", "-t", "get_tree", NULL };
    char *buf = malloc(TREE_MAX);
    int rc = -1;

    if (!buf) return -1;
    if (run_cmd(a, buf, TREE_MAX) == 0)
        rc = sway_focused_class(buf, dst, n);
    free(buf);
    return rc;
}

// swaymsg liefert [{"success": true}] bzw. false; Exitcode allein reicht nicht
static int sway_msg_ok(const char *cmd)
{
    const char *a[] = { "swaymsg", "-r", cmd, NULL };
    char out[512];

    return (run_cmd(a, out, sizeof out) == 0 &&
            strstr(out, "true") && !strstr(out, "false")) ? 0 : -1;
}

static int sway_raise(const char *cls)
{
    static const char *crit[] = { "app_id", "class" };     // Wayland, XWayland
    char cmd[256];
    int i;

    if (unsafe_arg(cls)) return -1;
    for (i = 0; i < 2; i++)
    {
        snprintf(cmd, sizeof cmd, "[%s=\"%s\"] focus", crit[i], cls);
        if (sway_msg_ok(cmd) == 0) return 0;
    }
    return -1;
}

// - - - - - - - - - - - - - - - - - - - - - - Backend: Hyprland - - - - - - -

static int hypr_focused(char *dst, size_t n)
{
    const char *a[] = { "hyprctl", "-j", "activewindow", NULL };
    char buf[8192];
    const char *p = buf;

    if (run_cmd(a, buf, sizeof buf) < 0) return -1;
    return json_next_string(&p, "class", dst, n);
}

static int hypr_raise(const char *cls)
{
    const char *list[] = { "hyprctl", "-j", "clients", NULL };
    char *buf;
    char found[128], arg[192];
    const char *p;
    int ok = 0;

    if (unsafe_arg(cls)) return -1;
    buf = malloc(TREE_MAX);
    if (!buf) return -1;
    if (run_cmd(list, buf, TREE_MAX) == 0)
    {
        p = buf;
        while (!ok && json_next_string(&p, "class", found, sizeof found) == 0)
            ok = (strcasestr(found, cls) != NULL);
    }
    free(buf);
    if (!ok) return -1;                          // hyprctl meldet auch ohne Treffer "ok"

    snprintf(arg, sizeof arg, "class:.*%s.*", cls);
    {
        const char *a[] = { "hyprctl", "dispatch", "focuswindow", arg, NULL };
        return run_cmd(a, NULL, 0);
    }
}

// - - - - - - - - - - - - - - - - - - - - - - Programm starten - - - - - - - -

// Über die Benutzer-Instanz von systemd: das Programm erbt die Umgebung der
// Sitzung (WAYLAND_DISPLAY, DISPLAY, ...) und ist kein Kind dieses Dienstes.
static int start_systemd_run(const char *const argv[])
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

// Sway/Hyprland starten das Programm selbst, mit deren Umgebung. Bei diesen
// Compositoren steht WAYLAND_DISPLAY im systemd-User-Manager oft nicht zur
// Verfügung, daher nicht über systemd-run.
static int start_via_compositor(const char *const argv[])
{
    char line[512];

    if (build_cmdline(argv, line, sizeof line) < 0) return -1;

    if (wmBackend == WM_SWAY)
    {
        const char *a[] = { "swaymsg", "-r", "exec", line, NULL };
        char out[512];
        return (run_cmd(a, out, sizeof out) == 0 &&
                strstr(out, "true") && !strstr(out, "false")) ? 0 : -1;
    }
    else
    {
        const char *a[] = { "hyprctl", "dispatch", "exec", line, NULL };
        return run_cmd(a, NULL, 0);
    }
}

// - - - - - - - - - - - - - - - - - - - - - - Erkennung / Initialisierung - -

static const char *wm_name(void)
{
    switch (wmBackend)
    {
        case WM_KDE:  return "kdotool (KWin)";
        case WM_SWAY: return "swaymsg (Sway)";
        case WM_HYPR: return "hyprctl (Hyprland)";
        case WM_X11:  return "xdotool/wmctrl (X11)";
        default:      return "NONE";
    }
}

// Compositor anhand laufender Prozesse erkennen (funktioniert auch ohne
// XDG_SESSION_TYPE & Co., die ein systemd-Dienst nicht hat). Das jeweilige
// Werkzeug muss außerdem antworten.
static wm_backend_t wm_detect(void)
{
    char buf[256];
    const char *kde[]  = { "kdotool", "--help", NULL };
    const char *sway[] = { "swaymsg", "-r", "-t", "get_version", NULL };
    const char *hypr[] = { "hyprctl", "version", NULL };
    const char *x11[]  = { "xdotool", "--version", NULL };

    if ((is_program_running("kwin_wayland") || is_program_running("kwin_x11")) &&
        run_cmd(kde, buf, sizeof buf) == 0)
        return WM_KDE;

    if (is_program_running("sway") && swaySock[0] &&
        run_cmd(sway, buf, sizeof buf) == 0)
        return WM_SWAY;

    if (is_program_running("Hyprland") && hyprSig[0] &&
        run_cmd(hypr, buf, sizeof buf) == 0)
        return WM_HYPR;

    // erst zuletzt: X11 (auch Xwayland läuft unter vielen Wayland-Compositoren)
    if ((is_program_running("Xorg") || is_program_running("Xwayland")) &&
        run_cmd(x11, buf, sizeof buf) == 0)
        return WM_X11;

    return WM_NONE;
}

// Einmal beim Programmstart aufrufen.
// userName: Session-Benutzer (nur wenn als root gestartet), sonst NULL
// forceWm : "kde", "sway", "hyprland", "x11" oder NULL/"auto"
// Rückgabe: 0 = Backend gefunden
int wm_init(const char *userName, const char *forceWm)
{
    session_user_init(userName);
    session_env_scan();

    if (forceWm && strcmp(forceWm, "auto") != 0)
    {
        if      (!strcmp(forceWm, "kde"))      wmBackend = WM_KDE;
        else if (!strcmp(forceWm, "sway"))     wmBackend = WM_SWAY;
        else if (!strcmp(forceWm, "hyprland")) wmBackend = WM_HYPR;
        else if (!strcmp(forceWm, "x11"))      wmBackend = WM_X11;
        else fprintf(stderr, "Unbekanntes Backend '%s' (kde, sway, hyprland, x11, auto)\n", forceWm);
    }
    else
    {
        wmBackend = wm_detect();
    }

    if (wmBackend == WM_NONE && is_program_running("gnome-shell"))
        fprintf(stderr, "GNOME erkannt: Fensterabfragen von außen sind dort nicht möglich\n");
    if (wmBackend == WM_X11 && !is_program_running("Xorg"))
        fprintf(stderr, "Hinweis: Nur XWayland gefunden, native Wayland-Fenster sind nicht sichtbar\n");

    if (debugFlag)
        printf("Window backend: %s, session user: %s, SWAYSOCK: %s, Hyprland: %s\n",
               wm_name(),
               sessValid ? sessName : "(unknown)",
               swaySock[0] ? swaySock : "-",
               hyprSig[0] ? hyprSig : "-");

    return wmBackend != WM_NONE ? 0 : -1;
}

// - - - - - - - - - - - - - - - - - - - - - - Öffentliche Funktionen - - - - -

// Fensterklasse des fokussierten Fensters nach wmclass. 0 = Erfolg, -1 = Fehler
// (auch: kein Fenster hat den Fokus).
int which_program_has_focus(char *wmclass, size_t n)
{
    int rc = -1;

    if (n == 0) return -1;
    wmclass[0] = '\0';

    switch (wmBackend)
    {
        case WM_KDE:
        {
            const char *a[] = { "kdotool", "getactivewindow", "getwindowclassname", NULL };
            rc = run_cmd(a, wmclass, n);
            break;
        }
        case WM_X11:
        {
            const char *a[] = { "xdotool", "getactivewindow", "getwindowclassname", NULL };
            rc = run_cmd(a, wmclass, n);
            break;
        }
        case WM_SWAY: rc = sway_focused(wmclass, n); break;
        case WM_HYPR: rc = hypr_focused(wmclass, n); break;
        default: break;
    }
    return (rc == 0 && wmclass[0]) ? 0 : -1;
}

// 1 = Das fokussierte Fenster gehört zu "name" (Teilstring, ohne Beachtung
// der Groß-/Kleinschreibung), sonst 0.
int has_focus(const char *name)
{
    char cls[128];

    return which_program_has_focus(cls, sizeof cls) == 0 && strcasestr(cls, name) != NULL;
}

// Programm starten, z.B. { "vlc", NULL }. 0 = gestartet, -1 = Fehler.
int start_program(const char *const argv[])
{
    if (wmBackend == WM_SWAY || wmBackend == WM_HYPR)
        return start_via_compositor(argv);
    return start_systemd_run(argv);
}

// Erstes Fenster, dessen Klasse wmclass enthält, nach vorne holen und
// fokussieren. 0 = Erfolg, -1 = kein Fenster gefunden oder Fehler.
int bring_to_front_and_give_focus(const char *wmclass)
{
    if (!wmclass || !*wmclass) return -1;

    switch (wmBackend)
    {
        case WM_KDE:  return kde_raise(wmclass);
        case WM_SWAY: return sway_raise(wmclass);
        case WM_HYPR: return hypr_raise(wmclass);
        case WM_X11:
        {
            const char *a[] = { "wmctrl", "-x", "-a", wmclass, NULL };
            return run_cmd(a, NULL, 0);
        }
        default: return -1;
    }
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
        { "wm",      required_argument, 0, 'W' },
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

            case 'W':
                wmName = optarg;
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

    if (wm_init(sessionUser, wmName) < 0)
        fprintf(stderr, "Warnung: kein Fenster-Backend gefunden (kdotool, swaymsg, hyprctl bzw. xdotool)\n");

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
