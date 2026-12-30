/* Desktop media control: MPRIS over a raw D-Bus socket, for media keys and the desktop's media widget */
#include "mpris.h"
#include "engine.h"
#include "input.h"
#include "lyrics.h"
#include "playlist.h"
#include "sound.h"
#include "tags.h"
#include "tempo.h"
#include "track.h"

/* ============================================================================
 * DESKTOP MEDIA CONTROL: MPRIS OVER A RAW D-BUS SOCKET
 * ============================================================================
 * This is what makes the keyboard's media keys work from anywhere and puts the
 * track in the desktop's media widget. D-Bus is one more binary protocol over a
 * Unix socket, spoken here the same way as X11. All of it runs on the window
 * thread. */

#define DBUS_BUF 65536
typedef struct { uint8_t b[DBUS_BUF]; size_t n; int over; } DBuf;

Bus g_bus = { .fd = -1 };

char g_mpris_art[1200];  /* mpris:artUrl of the current track */
int g_mpris_raise;       /* the desktop asked to bring the window up */
double g_seek_to = -1.0; /* seconds, set by Seek / SetPosition */
char g_open_uri_path[1024];

static void db_pad(DBuf *d, size_t a) {
    while (d->n % a) {
        if (d->n >= DBUS_BUF) { d->over = 1; return; }
        d->b[d->n++] = 0;
    }
}
static void db_raw(DBuf *d, const void *p, size_t n) {
    if (n > DBUS_BUF - d->n) { d->over = 1; return; }
    memcpy(d->b + d->n, p, n);
    d->n += n;
}
static void db_u8(DBuf *d, uint8_t v) { db_raw(d, &v, 1); }
static void db_u32(DBuf *d, uint32_t v) { db_pad(d, 4); db_raw(d, &v, 4); }
static void db_i64(DBuf *d, int64_t v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_f64(DBuf *d, double v) { db_pad(d, 8); db_raw(d, &v, 8); }
static void db_str(DBuf *d, const char *s) {
    uint32_t n = (uint32_t)strlen(s);
    db_u32(d, n);
    db_raw(d, s, n + 1);
}
static void db_sig(DBuf *d, const char *s) {
    db_u8(d, (uint8_t)strlen(s));
    db_raw(d, s, strlen(s) + 1);
}
/* An array: begin returns where its length goes; the length excludes the padding
 * in front of the first element */
static size_t db_array_begin(DBuf *d, size_t elem_align, size_t *start) {
    db_u32(d, 0);
    size_t at = d->n - 4;
    db_pad(d, elem_align);
    *start = d->n;
    return at;
}
static void db_array_end(DBuf *d, size_t at, size_t start) {
    if (d->over) return;
    uint32_t len = (uint32_t)(d->n - start);
    memcpy(d->b + at, &len, 4);
}
/* Entries of an a{sv} dictionary, each a string key and a variant */
static void db_key(DBuf *d, const char *key, const char *sig) {
    db_pad(d, 8);
    db_str(d, key);
    db_sig(d, sig);
}
static void db_kv_str(DBuf *d, const char *key, const char *v) { db_key(d, key, "s"); db_str(d, v); }
static void db_kv_obj(DBuf *d, const char *key, const char *v) { db_key(d, key, "o"); db_str(d, v); }
static void db_kv_i64(DBuf *d, const char *key, int64_t v) { db_key(d, key, "x"); db_i64(d, v); }
static void db_kv_i32(DBuf *d, const char *key, int32_t v) { db_key(d, key, "i"); db_u32(d, (uint32_t)v); }
static void db_kv_as1(DBuf *d, const char *key, const char *v) {
    db_key(d, key, "as");
    size_t start, at = db_array_begin(d, 4, &start);
    db_str(d, v);
    db_array_end(d, at, start);
}

void bus_close(void) {
    if (g_bus.fd >= 0) close(g_bus.fd);
    g_bus.fd = -1;
}

/* type: 1 method call, 2 return, 3 error, 4 signal. Unused strings are NULL. */
static uint32_t bus_send(int type, const char *path, const char *iface, const char *member, const char *dest,
                         uint32_t reply_serial, const char *err, const char *sig, const DBuf *body) {
    if (g_bus.fd < 0) return 0;
    static DBuf h;
    h.n = 0;
    h.over = 0;
    uint32_t serial = ++g_bus.serial;
    db_u8(&h, 'l');
    db_u8(&h, (uint8_t)type);
    db_u8(&h, 0);
    db_u8(&h, 1);
    db_u32(&h, body ? (uint32_t)body->n : 0);
    db_u32(&h, serial);
    size_t start, at = db_array_begin(&h, 8, &start);
#define BUS_FIELD_STR(code, sigc, val) do { db_pad(&h, 8); db_u8(&h, code); db_sig(&h, sigc); db_str(&h, val); } while (0)
    if (path) BUS_FIELD_STR(1, "o", path);
    if (iface) BUS_FIELD_STR(2, "s", iface);
    if (member) BUS_FIELD_STR(3, "s", member);
    if (err) BUS_FIELD_STR(4, "s", err);
    if (reply_serial) { db_pad(&h, 8); db_u8(&h, 5); db_sig(&h, "u"); db_u32(&h, reply_serial); }
    if (dest) BUS_FIELD_STR(6, "s", dest);
    if (sig && sig[0]) { db_pad(&h, 8); db_u8(&h, 8); db_sig(&h, "g"); db_sig(&h, sig); }
#undef BUS_FIELD_STR
    db_array_end(&h, at, start);
    db_pad(&h, 8);
    if (h.over || (body && body->over)) return 0;
    for (int part = 0; part < 2; part++) {
        const uint8_t *p = part ? (body ? body->b : NULL) : h.b;
        size_t left = part ? (body ? body->n : 0) : h.n;
        while (left > 0) {
            ssize_t r = send(g_bus.fd, p, left, MSG_NOSIGNAL);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) { bus_close(); return 0; } /* a send timeout too: better no media keys than a stuck window */
            p += r;
            left -= (size_t)r;
        }
    }
    return serial;
}

/* The track's D-Bus object path, or the spec's "no track" */
static void mpris_track_id(char *out, size_t max) {
    if (g_eng.trk.path[0]) snprintf(out, max, "/org/mpris/MediaPlayer2/track/%u", g_eng.serial);
    else snprintf(out, max, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
}

/* A path as a file:// URL, percent-encoded */
void file_url(const char *path, char *out, size_t max) {
    size_t n = (size_t)snprintf(out, max, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p && n + 4 < max; p++) {
        int safe = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/-_.~", *p);
        if (safe) out[n++] = (char)*p;
        else n += (size_t)snprintf(out + n, max - n, "%%%02X", *p);
    }
    out[n] = '\0';
}

static double mpris_position_us(void) {
    const Track *t = &g_eng.trk;
    if (t->sample_rate <= 0) return 0.0;
    double samples = (double)g_eng.cur_frame * 1152.0 - (double)t->skip_start;
    return (samples > 0) ? samples * 1e6 / t->sample_rate : 0.0;
}

static void mpris_put_metadata(DBuf *d) {
    const Track *t = &g_eng.trk;
    char id[64], text[320], url[3200];
    mpris_track_id(id, sizeof(id));
    db_sig(d, "a{sv}");
    size_t start, at = db_array_begin(d, 8, &start);
    db_kv_obj(d, "mpris:trackid", id);
    if (t->path[0]) {
        if (t->sample_rate > 0)
            db_kv_i64(d, "mpris:length", (int64_t)((double)t->total_samples * 1e6 / t->sample_rate));
        if (t->tags.title[0]) {
            utf8_copy((const uint8_t *)t->tags.title, strlen(t->tags.title), text, sizeof(text));
            db_kv_str(d, "xesam:title", text);
        } else {
            const char *base = strrchr(t->path, '/');
            base = base ? base + 1 : t->path;
            utf8_copy((const uint8_t *)base, strlen(base), text, sizeof(text));
            char *dot = strrchr(text, '.');
            if (dot && dot != text) *dot = '\0';
            db_kv_str(d, "xesam:title", text);
        }
        if (t->tags.artist[0]) {
            utf8_copy((const uint8_t *)t->tags.artist, strlen(t->tags.artist), text, sizeof(text));
            db_kv_as1(d, "xesam:artist", text);
        }
        if (t->tags.album[0]) {
            utf8_copy((const uint8_t *)t->tags.album, strlen(t->tags.album), text, sizeof(text));
            db_kv_str(d, "xesam:album", text);
        }
        if (t->tags.track_no > 0) db_kv_i32(d, "xesam:trackNumber", t->tags.track_no);
        file_url(t->path, url, sizeof(url));
        db_kv_str(d, "xesam:url", url);
        if (g_mpris_art[0]) db_kv_str(d, "mpris:artUrl", g_mpris_art);
        /* The lyrics, line by line without their times; checked to be UTF-8, which
         * the bus insists on and an .lrc file need not be */
        if (g_lyrics.n > 0) {
            static char words[16384];
            size_t n = 0;
            for (int i = 0; i < g_lyrics.n && n + 2 < sizeof(words); i++) {
                utf8_copy((const uint8_t *)g_lyrics.line[i].text, strlen(g_lyrics.line[i].text), words + n, sizeof(words) - n - 1);
                n += strlen(words + n);
                words[n++] = '\n';
            }
            words[n - 1] = '\0';
            db_kv_str(d, "xesam:asText", words);
        }
    }
    db_array_end(d, at, start);
}

/* The value of one property as a variant; 0 when there is no such property */
static int mpris_put_prop(DBuf *d, const char *name) {
#define PROP_B(n, v) if (!strcmp(name, n)) { db_sig(d, "b"); db_u32(d, (v) ? 1 : 0); return 1; }
#define PROP_S(n, v) if (!strcmp(name, n)) { db_sig(d, "s"); db_str(d, v); return 1; }
#define PROP_D(n, v) if (!strcmp(name, n)) { db_sig(d, "d"); db_f64(d, v); return 1; }
    /* org.mpris.MediaPlayer2 */
    PROP_B("CanQuit", 1)
    PROP_B("CanRaise", 1)
    PROP_B("HasTrackList", 0)
    PROP_S("Identity", "MP3 Player")
    PROP_S("DesktopEntry", "mp3_player")
    if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes")) {
        static const char *const MIME[] = { "audio/mpeg", "audio/flac", "audio/x-flac", "audio/wav", "audio/x-wav", "audio/aiff", "audio/x-aiff",
                                             "audio/ogg", "audio/x-vorbis+ogg", "audio/opus", "audio/x-opus+ogg", "audio/mp4", "audio/x-m4a", "audio/x-m4b",
                                             "audio/x-mpegurl", "audio/x-scpls", "application/x-cue" };
        db_sig(d, "as");
        size_t start, at = db_array_begin(d, 4, &start);
        if (name[9] == 'U') db_str(d, "file");
        else for (size_t i = 0; i < sizeof(MIME) / sizeof(MIME[0]); i++) db_str(d, MIME[i]);
        db_array_end(d, at, start);
        return 1;
    }
    /* org.mpris.MediaPlayer2.Player */
    int have = g_eng.trk.path[0] != '\0';
    const char *status = (!have && g_eng.paused) ? "Stopped" : g_eng.paused ? "Paused" : "Playing";
    PROP_S("PlaybackStatus", status)
    PROP_S("LoopStatus", g_repeat == REPEAT_ONE ? "Track" : g_repeat == REPEAT_ALL ? "Playlist" : "None")
    PROP_D("Rate", TEMPO_SPEED[TEMPO_NORMAL + g_eng.speed_step])
    PROP_D("MinimumRate", TEMPO_SPEED[0])
    PROP_D("MaximumRate", TEMPO_SPEED[TEMPO_STEPS - 1])
    PROP_B("Shuffle", g_shuffle)
    PROP_D("Volume", g_muted ? 0.0 : g_volume / 100.0)
    PROP_B("CanGoNext", g_pl.n > 0)
    PROP_B("CanGoPrevious", g_pl.n > 0)
    PROP_B("CanPlay", 1)
    PROP_B("CanPause", 1)
    PROP_B("CanSeek", have)
    PROP_B("CanControl", 1)
    if (!strcmp(name, "Position")) { db_sig(d, "x"); db_i64(d, (int64_t)mpris_position_us()); return 1; }
    if (!strcmp(name, "Metadata")) { mpris_put_metadata(d); return 1; }
#undef PROP_B
#undef PROP_S
#undef PROP_D
    return 0;
}

static const char *const MPRIS_ROOT_PROPS[] = { "CanQuit", "CanRaise", "HasTrackList", "Identity", "DesktopEntry", "SupportedUriSchemes", "SupportedMimeTypes", NULL };
static const char *const MPRIS_PLAYER_PROPS[] = {
    "PlaybackStatus", "LoopStatus", "Rate", "MinimumRate", "MaximumRate", "Shuffle", "Volume", "CanGoNext", "CanGoPrevious",
    "CanPlay", "CanPause", "CanSeek", "CanControl", "Position", "Metadata", NULL
};
#define MPRIS_ROOT "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER "org.mpris.MediaPlayer2.Player"
#define DBUS_PROPS "org.freedesktop.DBus.Properties"
#define MPRIS_PATH "/org/mpris/MediaPlayer2"

static const char MPRIS_XML[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n<node>"
    "<interface name=\"org.freedesktop.DBus.Peer\"><method name=\"Ping\"/>"
    "<method name=\"GetMachineId\"><arg type=\"s\" direction=\"out\"/></method></interface>"
    "<interface name=\"org.freedesktop.DBus.Introspectable\"><method name=\"Introspect\"><arg type=\"s\" direction=\"out\"/></method></interface>"
    "<interface name=\"" DBUS_PROPS "\">"
    "<method name=\"Get\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"out\"/></method>"
    "<method name=\"GetAll\"><arg type=\"s\" direction=\"in\"/><arg type=\"a{sv}\" direction=\"out\"/></method>"
    "<method name=\"Set\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/><arg type=\"v\" direction=\"in\"/></method>"
    "<signal name=\"PropertiesChanged\"><arg type=\"s\"/><arg type=\"a{sv}\"/><arg type=\"as\"/></signal></interface>"
    "<interface name=\"" MPRIS_ROOT "\"><method name=\"Raise\"/><method name=\"Quit\"/>"
    "<property name=\"CanQuit\" type=\"b\" access=\"read\"/><property name=\"CanRaise\" type=\"b\" access=\"read\"/>"
    "<property name=\"HasTrackList\" type=\"b\" access=\"read\"/><property name=\"Identity\" type=\"s\" access=\"read\"/>"
    "<property name=\"DesktopEntry\" type=\"s\" access=\"read\"/>"
    "<property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/><property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/></interface>"
    "<interface name=\"" MPRIS_PLAYER "\"><method name=\"Next\"/><method name=\"Previous\"/><method name=\"Pause\"/>"
    "<method name=\"PlayPause\"/><method name=\"Stop\"/><method name=\"Play\"/>"
    "<method name=\"Seek\"><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"SetPosition\"><arg type=\"o\" direction=\"in\"/><arg type=\"x\" direction=\"in\"/></method>"
    "<method name=\"OpenUri\"><arg type=\"s\" direction=\"in\"/></method>"
    "<signal name=\"Seeked\"><arg type=\"x\"/></signal>"
    "<property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/><property name=\"LoopStatus\" type=\"s\" access=\"readwrite\"/>"
    "<property name=\"Rate\" type=\"d\" access=\"readwrite\"/><property name=\"Shuffle\" type=\"b\" access=\"readwrite\"/>"
    "<property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/><property name=\"Volume\" type=\"d\" access=\"readwrite\"/>"
    "<property name=\"Position\" type=\"x\" access=\"read\"/><property name=\"MinimumRate\" type=\"d\" access=\"read\"/>"
    "<property name=\"MaximumRate\" type=\"d\" access=\"read\"/><property name=\"CanGoNext\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/><property name=\"CanPlay\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanPause\" type=\"b\" access=\"read\"/><property name=\"CanSeek\" type=\"b\" access=\"read\"/>"
    "<property name=\"CanControl\" type=\"b\" access=\"read\"/></interface></node>";

/* Reading a message body: every read checks the bounds */
typedef struct { const uint8_t *b; size_t n, pos; int bad; } BusRd;

static void rd_align(BusRd *r, size_t a) {
    r->pos = (r->pos + a - 1) & ~(a - 1);
    if (r->pos > r->n) r->bad = 1;
}
static uint32_t rd_u32(BusRd *r) {
    rd_align(r, 4);
    if (r->bad || r->pos + 4 > r->n) { r->bad = 1; return 0; }
    uint32_t v;
    memcpy(&v, r->b + r->pos, 4);
    r->pos += 4;
    return v;
}
static int64_t rd_i64(BusRd *r) {
    rd_align(r, 8);
    if (r->bad || r->pos + 8 > r->n) { r->bad = 1; return 0; }
    int64_t v;
    memcpy(&v, r->b + r->pos, 8);
    r->pos += 8;
    return v;
}
static double rd_f64(BusRd *r) {
    int64_t v = rd_i64(r);
    double d;
    memcpy(&d, &v, 8);
    return d;
}
static const char *rd_str(BusRd *r) {
    uint32_t len = rd_u32(r);
    if (r->bad || len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += (size_t)len + 1;
    return s;
}
static const char *rd_sig(BusRd *r) {
    if (r->pos >= r->n) { r->bad = 1; return ""; }
    size_t len = r->b[r->pos++];
    if (len >= r->n - r->pos || r->b[r->pos + len]) { r->bad = 1; return ""; }
    const char *s = (const char *)r->b + r->pos;
    r->pos += len + 1;
    return s;
}

static int prop_in_list(const char *const *list, const char *name) {
    for (; *list; list++) if (!strcmp(*list, name)) return 1;
    return 0;
}

static void mpris_method(const char *iface, const char *member, const char *sig, const char *sender, uint32_t serial, int no_reply, BusRd *r) {
    (void)iface;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    const char *out_sig = NULL, *err = NULL;
    if (!strcmp(member, "Ping")) {
        /* org.freedesktop.DBus.Peer */
    } else if (!strcmp(member, "GetMachineId")) {
        char id[64] = "00000000000000000000000000000000";
        FILE *f = fopen("/etc/machine-id", "r");
        if (f) { if (!fgets(id, sizeof(id), f)) id[0] = '\0'; fclose(f); }
        id[strcspn(id, "\r\n")] = '\0';
        db_str(&body, id);
        out_sig = "s";
    } else if (!strcmp(member, "Introspect")) {
        db_str(&body, MPRIS_XML);
        out_sig = "s";
    } else if (!strcmp(member, "Get") && !strcmp(sig, "ss")) {
        const char *which = rd_str(r);
        const char *name = rd_str(r);
        int ok_iface = !which[0] ||
            (!strcmp(which, MPRIS_ROOT) && prop_in_list(MPRIS_ROOT_PROPS, name)) ||
            (!strcmp(which, MPRIS_PLAYER) && prop_in_list(MPRIS_PLAYER_PROPS, name));
        if (r->bad || !ok_iface || !mpris_put_prop(&body, name)) err = "org.freedesktop.DBus.Error.UnknownProperty";
        else out_sig = "v";
    } else if (!strcmp(member, "GetAll") && !strcmp(sig, "s")) {
        const char *which = rd_str(r);
        size_t start, at = db_array_begin(&body, 8, &start);
        if (!which[0] || !strcmp(which, MPRIS_ROOT)) {
            for (const char *const *p = MPRIS_ROOT_PROPS; *p; p++) {
                db_pad(&body, 8);
                db_str(&body, *p);
                mpris_put_prop(&body, *p);
            }
        }
        if (!which[0] || !strcmp(which, MPRIS_PLAYER)) {
            for (const char *const *p = MPRIS_PLAYER_PROPS; *p; p++) {
                db_pad(&body, 8);
                db_str(&body, *p);
                mpris_put_prop(&body, *p);
            }
        }
        db_array_end(&body, at, start);
        out_sig = "a{sv}";
    } else if (!strcmp(member, "Set") && !strcmp(sig, "ssv")) {
        const char *which = rd_str(r);
        const char *name = rd_str(r), *vs = rd_sig(r);
        if (which[0] && strcmp(which, MPRIS_PLAYER) && strcmp(which, MPRIS_ROOT)) {
            err = "org.freedesktop.DBus.Error.UnknownProperty";
        } else if (!strcmp(name, "Volume")) {
            if (strcmp(vs, "d")) err = "org.freedesktop.DBus.Error.InvalidArgs";
            else {
                double v = rd_f64(r);
                if (!r->bad && isfinite(v)) {
                    g_volume = (v <= 0.0) ? 0 : (v >= 1.0) ? 100 : (int)(v * 100.0 + 0.5);
                    g_muted = 0;
                }
            }
        } else if (!strcmp(name, "LoopStatus")) {
            if (strcmp(vs, "s")) err = "org.freedesktop.DBus.Error.InvalidArgs";
            else {
                const char *v = rd_str(r);
                if (r->bad) err = "org.freedesktop.DBus.Error.InvalidArgs";
                else if (!strcmp(v, "Track")) g_repeat = REPEAT_ONE;
                else if (!strcmp(v, "Playlist")) g_repeat = REPEAT_ALL;
                else if (!strcmp(v, "None")) g_repeat = REPEAT_OFF;
                else err = "org.freedesktop.DBus.Error.InvalidArgs";
            }
        } else if (!strcmp(name, "Shuffle")) {
            if (strcmp(vs, "b")) err = "org.freedesktop.DBus.Error.InvalidArgs";
            else {
                uint32_t v = rd_u32(r);
                if (!r->bad) g_shuffle = v != 0;
            }
        } else if (!strcmp(name, "Rate")) {
            if (strcmp(vs, "d")) err = "org.freedesktop.DBus.Error.InvalidArgs";
            else {
                /* the nearest speed offered; 0 means pause, as the specification has it */
                double v = rd_f64(r);
                if (r->bad || !isfinite(v) || v < 0.0) err = "org.freedesktop.DBus.Error.InvalidArgs";
                else if (v == 0.0) input_push(66); /* idempotent Pause */
                else {
                    int best = 0;
                    for (int i = 1; i < TEMPO_STEPS; i++)
                        if (fabs(log(TEMPO_SPEED[i] / v)) < fabs(log(TEMPO_SPEED[best] / v))) best = i;
                    g_eng.speed_step = best - TEMPO_NORMAL;
                }
            }
        } else if (prop_in_list(MPRIS_ROOT_PROPS, name) || prop_in_list(MPRIS_PLAYER_PROPS, name)) {
            err = "org.freedesktop.DBus.Error.PropertyReadOnly";
        } else {
            err = "org.freedesktop.DBus.Error.UnknownProperty";
        }
    } else if (!strcmp(member, "Raise")) { g_mpris_raise = 1;
    } else if (!strcmp(member, "Quit")) { input_push(5);
    } else if (!strcmp(member, "Next")) { input_push(41);
    } else if (!strcmp(member, "Previous")) { input_push(40);
    } else if (!strcmp(member, "PlayPause")) { input_push(1);
    } else if (!strcmp(member, "Play")) { input_push(65);
    } else if (!strcmp(member, "Pause")) { input_push(66);
    } else if (!strcmp(member, "Stop")) { input_push(67);
    } else if (!strcmp(member, "Seek") && !strcmp(sig, "x")) {
        int64_t off = rd_i64(r);
        const Track *t = &g_eng.trk;
        if (!r->bad && t->path[0] && t->sample_rate > 0) {
            double to = (mpris_position_us() + (double)off) / 1e6, len = (double)t->total_samples / t->sample_rate;
            if (to >= len) input_push(41); /* the spec: past the end acts like Next */
            else g_seek_to = (to < 0.0) ? 0.0 : to;
        }
    } else if (!strcmp(member, "SetPosition") && !strcmp(sig, "ox")) {
        const char *id = rd_str(r);
        int64_t pos = rd_i64(r);
        char mine[64];
        mpris_track_id(mine, sizeof(mine));
        const Track *t = &g_eng.trk;
        if (!r->bad && !strcmp(id, mine) && pos >= 0 && t->path[0] && t->sample_rate > 0 &&
            (double)pos / 1e6 < (double)t->total_samples / t->sample_rate)
            g_seek_to = (double)pos / 1e6;
    } else if (!strcmp(member, "OpenUri") && !strcmp(sig, "s")) {
        const char *uri = rd_str(r);
        char tmp[1024];
        if (r->bad || !url_to_path(uri, strlen(uri), tmp, sizeof(tmp)))
            err = "org.freedesktop.DBus.Error.InvalidArgs";
        else
            snprintf(g_open_uri_path, sizeof(g_open_uri_path), "%s", tmp);
    } else {
        err = "org.freedesktop.DBus.Error.UnknownMethod";
    }
    if (no_reply) return;
    if (err) bus_send(3, NULL, NULL, NULL, sender, serial, err, NULL, NULL);
    else bus_send(2, NULL, NULL, NULL, sender, serial, NULL, out_sig, out_sig ? &body : NULL);
}

/* One whole incoming message */
static void bus_dispatch(const uint8_t *m, size_t len, size_t fields_len, size_t body_off) {
    int type = m[1], flags = m[2];
    uint32_t serial;
    memcpy(&serial, m + 8, 4);
    const char *path = "", *iface = "", *member = "", *sender = "", *sig = "";
    uint32_t reply_serial = 0;
    BusRd f = { m, 16 + fields_len, 16, 0 };
    while (!f.bad && f.pos < f.n) {
        rd_align(&f, 8);
        if (f.bad || f.pos + 2 > f.n) break;
        int code = m[f.pos++];
        const char *vs = rd_sig(&f);
        if (f.bad || !vs[0] || vs[1]) return;
        if (vs[0] == 's' || vs[0] == 'o') {
            const char *s = rd_str(&f);
            if (code == 1) path = s;
            else if (code == 2) iface = s;
            else if (code == 3) member = s;
            else if (code == 7) sender = s;
        } else if (vs[0] == 'g') {
            const char *s = rd_sig(&f);
            if (code == 8) sig = s;
        } else if (vs[0] == 'u') {
            uint32_t v = rd_u32(&f);
            if (code == 5) reply_serial = v;
        } else {
            return;
        }
    }
    if (f.bad) return;
    BusRd body = { m + body_off, len - body_off, 0, 0 };
    if (type == 2 || type == 3) {
        g_bus.got_reply_serial = reply_serial;
        g_bus.got_reply_value = (type == 2 && !strcmp(sig, "u")) ? rd_u32(&body) : 0;
    } else if (type == 1 && member[0] && sender[0]) {
        /* Only the player's own object, plus the bus's standard pings on any path */
        size_t plen = strlen(path);
        if (!strcmp(iface, "org.freedesktop.DBus.Peer") || !strcmp(path, MPRIS_PATH)) {
            mpris_method(iface, member, sig, sender, serial, flags & 1, &body);
        } else if (!strcmp(member, "Introspect") && !(flags & 1) && path[0] == '/' &&
                   !strncmp(path, MPRIS_PATH, plen) && (plen == 1 || MPRIS_PATH[plen] == '/')) {
            /* A path on the way down to the player: name the next step */
            const char *next = &MPRIS_PATH[plen == 1 ? 1 : plen + 1];
            static DBuf xml;
            char text[160];
            snprintf(text, sizeof(text), "<node><node name=\"%.*s\"/></node>", (int)strcspn(next, "/"), next);
            xml.n = 0;
            xml.over = 0;
            db_str(&xml, text);
            bus_send(2, NULL, NULL, NULL, sender, serial, NULL, "s", &xml);
        } else if (!(flags & 1))
            bus_send(3, NULL, NULL, NULL, sender, serial, "org.freedesktop.DBus.Error.UnknownObject", NULL, NULL);
    }
}

/* Take in whatever the socket has, and act on every whole message */
void bus_poll(void) {
    while (g_bus.fd >= 0) {
        ssize_t r = recv(g_bus.fd, g_bus.in + g_bus.in_len, sizeof(g_bus.in) - g_bus.in_len, MSG_DONTWAIT);
        if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { bus_close(); return; }
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        g_bus.in_len += (size_t)r;
        size_t at = 0;
        for (;;) {
            size_t have = g_bus.in_len - at;
            if (g_bus.skip) { /* the tail of a message too big to keep */
                size_t drop = have < g_bus.skip ? have : g_bus.skip;
                at += drop;
                g_bus.skip -= drop;
                if (g_bus.skip) break;
                continue;
            }
            if (have < 16) break;
            const uint8_t *m = g_bus.in + at;
            if (m[0] != 'l') { bus_close(); return; } /* a big-endian peer: nothing here speaks that */
            uint32_t body_len, fields_len;
            memcpy(&body_len, m + 4, 4);
            memcpy(&fields_len, m + 12, 4);
            if (fields_len > (1u << 26) || body_len > (1u << 26)) { bus_close(); return; }
            size_t body_off = (16 + (size_t)fields_len + 7) & ~(size_t)7, total = body_off + (size_t)body_len;
            if (total > sizeof(g_bus.in)) { g_bus.skip = total; continue; }
            if (have < total) break;
            bus_dispatch(m, total, fields_len, body_off);
            if (g_bus.fd < 0) return;
            at += total;
        }
        memmove(g_bus.in, g_bus.in + at, g_bus.in_len - at);
        g_bus.in_len -= at;
    }
}

/* Wait (briefly) for the reply to one of the handshake's calls; its u32, or 0 */
static uint32_t bus_wait_reply(uint32_t serial) {
    double give_up = now_seconds() + 1.0;
    g_bus.got_reply_serial = 0;
    while (g_bus.fd >= 0 && g_bus.got_reply_serial != serial && now_seconds() < give_up) {
        struct pollfd p = { g_bus.fd, POLLIN, 0 };
        if (poll(&p, 1, 100) > 0) bus_poll();
    }
    return (g_bus.got_reply_serial == serial) ? g_bus.got_reply_value : 0;
}

static int bus_send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t r = send(fd, p, len, MSG_NOSIGNAL);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

/* Join the session bus and take the player's name. Without a bus the player simply
 * has no media keys: nothing else depends on it. */
void mpris_init(void) {
    const char *addr = getenv("DBUS_SESSION_BUS_ADDRESS"), *runtime = getenv("XDG_RUNTIME_DIR");
    if (addr && !addr[0]) addr = NULL;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    socklen_t sa_len = 0;
    const char *found = addr ? strstr(addr, "unix:") : NULL;
    const char *end_addr = found ? strchr(found, ';') : NULL;
    const char *key = NULL, *abs_key = NULL;
    if (found) {
        const char *p = found + 5;
        while (*p && (!end_addr || p < end_addr)) {
            if (!strncmp(p, "abstract=", 9)) { abs_key = p + 9; break; }
            if (!strncmp(p, "path=", 5))     { key = p + 5; break; }
            const char *comma = strchr(p, ',');
            if (!comma || (end_addr && comma >= end_addr)) break;
            p = comma + 1;
        }
    }
    if (abs_key) {
        size_t n = strcspn(abs_key, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path + 1, abs_key, n); /* the leading NUL marks an abstract socket */
        sa_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
    } else if (key) {
        size_t n = strcspn(key, ",;");
        if (n + 1 >= sizeof(sa.sun_path)) return;
        memcpy(sa.sun_path, key, n);
        sa_len = (socklen_t)sizeof(sa);
    } else if (runtime && runtime[0] && !addr) {
        if (strlen(runtime) + 5 >= sizeof(sa.sun_path)) return;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/bus", runtime);
        sa_len = (socklen_t)sizeof(sa);
    } else {
        return;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    if (connect(fd, (struct sockaddr *)&sa, sa_len) < 0) { close(fd); return; }
    /* Never let the bus hold the window up for long */
    struct timeval tv = { 0, 100000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    /* Authenticate as ourselves: AUTH EXTERNAL with the uid, spelled in hex digits of its decimal text */
    char uid[24], hex[64], line[128];
    snprintf(uid, sizeof(uid), "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++) snprintf(hex + i * 2, 3, "%02x", (unsigned char)uid[i]);
    int n = snprintf(line, sizeof(line), "AUTH EXTERNAL %s\r\n", hex);
    char ok[128];
    size_t got = 0;
    if (!bus_send_all(fd, "", 1) || !bus_send_all(fd, line, (size_t)n)) { close(fd); return; }
    while (got + 1 < sizeof(ok)) {
        ssize_t r = recv(fd, ok + got, sizeof(ok) - 1 - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { close(fd); return; }
        got += (size_t)r;
        if (got >= 2 && ok[got - 1] == '\n') break;
    }
    ok[got] = '\0';
    if (strncmp(ok, "OK ", 3) || !bus_send_all(fd, "BEGIN\r\n", 7)) { close(fd); return; }
    g_bus.fd = fd;

    #define BUS_DEST "org.freedesktop.DBus"
    uint32_t s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "Hello", BUS_DEST, 0, NULL, NULL, NULL);
    bus_wait_reply(s);
    if (g_bus.got_reply_serial != s) { bus_close(); return; }
    /* A second player running takes an instance name, as the spec says */
    static DBuf body;
    int owned = 0;
    for (int attempt = 0; attempt < 2 && g_bus.fd >= 0; attempt++) {
        char name[96];
        if (attempt) snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player.instance%d", (int)getpid());
        else         snprintf(name, sizeof(name), MPRIS_ROOT ".mp3_player");
        body.n = 0;
        body.over = 0;
        db_str(&body, name);
        db_u32(&body, 4); /* DBUS_NAME_FLAG_DO_NOT_QUEUE */
        s = bus_send(1, "/org/freedesktop/DBus", BUS_DEST, "RequestName", BUS_DEST, 0, NULL, "su", &body);
        if (bus_wait_reply(s) == 1) { owned = 1; break; } /* the primary owner now */
    }
    if (!owned) bus_close();
}

/* Tell the desktop what has changed since last time */
void mpris_sync(void) {
    if (g_bus.fd < 0) return;
    int paused = g_eng.paused, vol = g_muted ? 0 : g_volume;
    unsigned track = g_eng.serial;
    int fresh = !g_bus.synced;
    int ch_status = fresh || paused != g_bus.last_paused, ch_vol = fresh || vol != g_bus.last_volume;
    int ch_loop = fresh || g_repeat != g_bus.last_repeat, ch_shuffle = fresh || g_shuffle != g_bus.last_shuffle;
    int ch_track = fresh || track != g_bus.last_track, ch_n = fresh || g_pl.n != g_bus.last_n;
    int ch_rate = fresh || g_eng.speed_step != g_bus.last_speed;
    if (!(ch_status || ch_vol || ch_loop || ch_shuffle || ch_track || ch_n || ch_rate)) return;
    g_bus.last_speed = g_eng.speed_step;
    g_bus.synced = 1;
    g_bus.last_paused = paused;
    g_bus.last_volume = vol;
    g_bus.last_repeat = g_repeat;
    g_bus.last_shuffle = g_shuffle;
    g_bus.last_track = track;
    g_bus.last_n = g_pl.n;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_str(&body, MPRIS_PLAYER);
    size_t start, at = db_array_begin(&body, 8, &start);
#define CHANGED(flag, name) if (flag) { db_pad(&body, 8); db_str(&body, name); mpris_put_prop(&body, name); }
    CHANGED(ch_status, "PlaybackStatus")
    CHANGED(ch_vol, "Volume")
    CHANGED(ch_loop, "LoopStatus")
    CHANGED(ch_shuffle, "Shuffle")
    CHANGED(ch_track, "Metadata")
    CHANGED(ch_track, "CanSeek")
    CHANGED(ch_n, "CanGoNext")
    CHANGED(ch_n, "CanGoPrevious")
    CHANGED(ch_rate, "Rate")
#undef CHANGED
    db_array_end(&body, at, start);
    size_t s2, a2 = db_array_begin(&body, 4, &s2); /* no properties merely invalidated */
    db_array_end(&body, a2, s2);
    bus_send(4, MPRIS_PATH, DBUS_PROPS, "PropertiesChanged", NULL, 0, NULL, "sa{sv}as", &body);
}

/* The position jumped: position itself is not signalled except by this */
void mpris_seeked(void) {
    if (g_bus.fd < 0) return;
    static DBuf body;
    body.n = 0;
    body.over = 0;
    db_i64(&body, (int64_t)mpris_position_us());
    bus_send(4, MPRIS_PATH, MPRIS_PLAYER, "Seeked", NULL, 0, NULL, "x", &body);
}

