/*
 * app_config.c â€” settings.ini + rom.cfg load/save (see app_config.h).
 */
#include "app_config.h"
#include "input_map.h"
#include "game_video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

AppConfig g_app_config;
static int s_default_custom_widescreen, s_default_custom_aspect;
static int s_video_backend_seen;

int app_config_set_video_default(const char *mode)
{
    if (!mode || !strcmp(mode, "off")) {
        s_default_custom_widescreen = 0;
        s_default_custom_aspect = 0;
        return 1;
    }
    int aspect = app_config_aspect_index(mode);
    if (aspect < 0) return 0;
    s_default_custom_widescreen = 1;
    s_default_custom_aspect = aspect;
    return 1;
}

void app_config_defaults(void)
{
    g_app_config.window_scale     = 2;
    g_app_config.fullscreen       = 0;
    g_app_config.linear_filter    = 0;
    g_app_config.internal_scale   = 1;
    g_app_config.integer_scale    = 0;
    g_app_config.widescreen       = 0;
    g_app_config.widescreen_cells = 8;
    g_app_config.custom_widescreen = s_default_custom_widescreen;
    g_app_config.custom_aspect = s_default_custom_aspect;
    g_app_config.presentation_rate = 0;
    g_app_config.video_backend = 0;
    s_video_backend_seen = 0;
    g_app_config.audio_filter_bypass = 0;
    g_app_config.volume           = 100;
    g_app_config.audio_freq       = 48000;
    g_app_config.skip_launcher    = 0;
    g_app_config.rewind_enabled   = 1;
    g_app_config.rewind_depth     = 60;
    g_app_config.rewind_interval  = 6;
    g_app_config.replay_diagnostics = 1;
}

/* ---- tiny ini helpers ---------------------------------------------------- */

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
        *--e = '\0';
    return s;
}

static GenesisButton button_by_name(const char *name)
{
    for (int b = 0; b < GB_COUNT; b++)
        if (strcmp(name, input_button_name((GenesisButton)b)) == 0)
            return (GenesisButton)b;
    return GB_COUNT;   /* not found */
}

/* Parse "button:N" / "axis:N:+" / "axis:N:-" / "none" into a GamepadBind. */
static void parse_pad_bind(const char *v, GamepadBind *out)
{
    out->kind = GP_BIND_NONE; out->code = 0; out->axis_dir = 0;
    if (!strncmp(v, "button:", 7)) {
        out->kind = GP_BIND_BUTTON;
        out->code = atoi(v + 7);
    } else if (!strncmp(v, "axis:", 5)) {
        out->kind = GP_BIND_AXIS;
        out->code = atoi(v + 5);
        const char *sign = strrchr(v, ':');
        out->axis_dir = (sign && sign[1] == '-') ? -1 : +1;
    }
}

static void format_pad_bind(const GamepadBind *b, char *out, size_t n)
{
    if (b->kind == GP_BIND_BUTTON)
        snprintf(out, n, "button:%d", b->code);
    else if (b->kind == GP_BIND_AXIS)
        snprintf(out, n, "axis:%d:%c", b->code, b->axis_dir < 0 ? '-' : '+');
    else
        snprintf(out, n, "none");
}

static const struct { const char *name; GenesisButton b; } k_combo_dest_names[] = {
    {"up",GB_UP},{"down",GB_DOWN},{"left",GB_LEFT},{"right",GB_RIGHT},
    {"a",GB_A},{"b",GB_B},{"c",GB_C},{"start",GB_START},
    {"x",GB_X},{"y",GB_Y},{"z",GB_Z},{"mode",GB_MODE},
};

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) return 0;
    }
    return *a == *b;
}

static GenesisButton button_by_name_ci(const char *name)
{
    for (int b = 0; b < GB_COUNT; b++)
        if (ieq(name, input_button_name((GenesisButton)b))) return (GenesisButton)b;
    return GB_COUNT;
}

/* Parse "<origin> -> a+b+c" (tolerant of spaces, trailing "; comment").
 * Returns 1 and fills *out, or 0 when invalid. */
static int parse_combo(const char *val, InputCombo *out)
{
    char buf[160];
    snprintf(buf, sizeof buf, "%s", val);
    char *semi = strchr(buf, ';'); if (semi) *semi = '\0';
    char *arrow = strstr(buf, "->");
    if (!arrow) return 0;
    *arrow = '\0';
    char *src = trim(buf), *dst = trim(arrow + 2);
    InputCombo c; memset(&c, 0, sizeof c);
    char o[64]; size_t n = 0;
    for (const char *p = src; *p && n + 1 < sizeof o; p++) if (*p != ' ' && *p != '\t') o[n++] = *p;
    o[n] = '\0';
    char *end;
    if (!strncmp(o, "pad:button:", 11)) {
        long v = strtol(o + 11, &end, 10);
        if (end == o + 11 || *end || v < 0 || v > 64) return 0;
        c.kind = COMBO_SRC_PAD_BUTTON; c.code = (int)v;
    } else if (!strncmp(o, "pad:axis:", 9)) {
        long v = strtol(o + 9, &end, 10);
        if (end == o + 9 || v < 0 || v > 16 || *end != ':' || (end[1] != '+' && end[1] != '-') || end[2]) return 0;
        c.kind = COMBO_SRC_PAD_AXIS; c.code = (int)v; c.axis_dir = end[1] == '-' ? -1 : 1;
    } else if (!strncmp(o, "key:", 4)) {
        long v = strtol(o + 4, &end, 10);
        if (end == o + 4 || *end || v <= 0 || v > 511) return 0;
        c.kind = COMBO_SRC_KEY; c.code = (int)v;
    } else return 0;
    char *tok = dst;
    while (tok && *tok) {
        char *plus = strchr(tok, '+');
        if (plus) *plus = '\0';
        char *t = trim(tok);
        int found = 0;
        for (unsigned i = 0; i < sizeof k_combo_dest_names / sizeof k_combo_dest_names[0]; i++)
            if (ieq(t, k_combo_dest_names[i].name)) {
                c.dest |= input_button_bit(k_combo_dest_names[i].b); found = 1; break;
            }
        if (!found) return 0;
        tok = plus ? plus + 1 : NULL;
    }
    if (!c.dest) return 0;
    *out = c;
    return 1;
}

static void format_combo(const InputCombo *c, char *out, size_t n)
{
    char src[48], dst[64] = "";
    if (c->kind == COMBO_SRC_PAD_BUTTON) snprintf(src, sizeof src, "pad:button:%d", c->code);
    else if (c->kind == COMBO_SRC_PAD_AXIS)
        snprintf(src, sizeof src, "pad:axis:%d:%c", c->code, c->axis_dir < 0 ? '-' : '+');
    else snprintf(src, sizeof src, "key:%d", c->code);
    for (unsigned i = 0; i < sizeof k_combo_dest_names / sizeof k_combo_dest_names[0]; i++)
        if (c->dest & input_button_bit(k_combo_dest_names[i].b)) {
            size_t l = strlen(dst);
            snprintf(dst + l, sizeof dst - l, "%s%s", l ? "+" : "", k_combo_dest_names[i].name);
        }
    snprintf(out, n, "%s -> %s", src, dst);
}

/* ---- load ---------------------------------------------------------------- */

int app_config_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    char line[512];
    int section = -1;   /* -1 none, 0 video, 1 audio, 2 launcher, 10 p1, 11 p2 */

    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        if (!*s || *s == ';' || *s == '#') continue;

        if (*s == '[') {
            char *end = strchr(s, ']');
            if (!end) continue;
            *end = '\0';
            char *name = s + 1;
            if      (!strcmp(name, "video"))    section = 0;
            else if (!strcmp(name, "audio"))    section = 1;
            else if (!strcmp(name, "launcher")) section = 2;
            else if (!strcmp(name, "mods.widescreen")) section = 3;
            else if (!strcmp(name, "rewind"))   section = 4;
            else if (!strcmp(name, "mods.diagnostics")) section = 5;
            else if (!strcmp(name, "input")) section = 20;
            else if (!strcmp(name, "input.p1")) section = 10;
            else if (!strcmp(name, "input.p2")) section = 11;
            else if (!strcmp(name, "input.p3")) section = 12;
            else if (!strcmp(name, "input.p4")) section = 13;
            else if (!strcmp(name, "input.p5")) section = 14;
            else if (!strcmp(name, "input.p6")) section = 15;
            else section = -1;
            if (section >= 10 && section < 10 + INPUT_MAX_PLAYERS) {
                /* The file is authoritative for combos/autofire of this player. */
                PlayerInput *pp = &g_input_map.p[section - 10];
                memset(pp->combo, 0, sizeof pp->combo);
                memset(pp->autofire_hz, 0, sizeof pp->autofire_hz);
            }
            continue;
        }

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim(s);
        char *val = trim(eq + 1);

        if (section == 0) {
            if      (!strcmp(key, "window_scale"))     g_app_config.window_scale     = atoi(val);
            else if (!strcmp(key, "fullscreen")) {
                /* Tri-state (launcher vocabulary): 0 off, 1 borderless, 2 exclusive. */
                int fs = atoi(val);
                g_app_config.fullscreen = (fs < 0) ? 0 : (fs > 2) ? 2 : fs;
            }
            else if (!strcmp(key, "linear_filter"))    g_app_config.linear_filter    = atoi(val);
            else if (!strcmp(key, "internal_scale")) {
                int scale=atoi(val);g_app_config.internal_scale=scale>=1&&scale<=64?scale:1;
            }
            else if (!strcmp(key, "integer_scale"))    g_app_config.integer_scale    = atoi(val);
            else if (!strcmp(key, "widescreen"))       g_app_config.widescreen       = atoi(val);
            else if (!strcmp(key, "widescreen_cells")) g_app_config.widescreen_cells = atoi(val);
            else if (!strcmp(key,"presentation_rate")) {
                int rate=atoi(val);
                g_app_config.presentation_rate=rate==120 || rate==144 || rate==-1?rate:0;
            }
            else if (!strcmp(key, "backend")) {
                int bi = app_config_video_backend_index(val);
                if (bi >= 0) {
                    g_app_config.video_backend = bi;
                    s_video_backend_seen = 1;
                }
            }
        } else if (section == 1) {
            if (!strcmp(key, "volume")) g_app_config.volume = atoi(val);
            else if (!strcmp(key,"bypass_filter")) g_app_config.audio_filter_bypass=atoi(val)==1;
            else if (!strcmp(key, "frequency")) {
                int rate = atoi(val);
                g_app_config.audio_freq = rate == 32040 || rate == 32000 ||
                    rate == 44100 || rate == 48000 ? rate : 48000;
            }
        } else if (section == 2) {
            if (!strcmp(key, "skip_launcher")) g_app_config.skip_launcher = atoi(val);
        } else if (section == 3) {
            if (!strcmp(key, "enabled")) g_app_config.custom_widescreen = atoi(val)==1;
            else if (!strcmp(key, "aspect")) {
                int aspect=app_config_aspect_index(val);
                g_app_config.custom_aspect=aspect<0?0:aspect;
            }
        } else if (section == 4) {
            if (!strcmp(key, "enabled")) g_app_config.rewind_enabled = atoi(val) != 0;
            else if (!strcmp(key, "depth")) g_app_config.rewind_depth = atoi(val);
            else if (!strcmp(key, "interval")) g_app_config.rewind_interval = atoi(val);
        } else if (section == 5) {
            if (!strcmp(key,"enabled")) g_app_config.replay_diagnostics=atoi(val)!=0;
        } else if (section == 20) {
            if (!strcmp(key, "pad_hotkeys")) g_input_map.pad_hotkeys = atoi(val) != 0;
        } else if (section >= 10 && section < 10 + INPUT_MAX_PLAYERS) {
            PlayerInput *pi = &g_input_map.p[section - 10];
            if      (!strcmp(key, "device"))   pi->device       = atoi(val);
            else if (!strcmp(key, "pad_type")) pi->pad_type     = atoi(val);
            else if (!strcmp(key, "deadzone")) pi->deadzone_pct = atoi(val);
            else if (!strncmp(key, "key.", 4)) {
                GenesisButton b = button_by_name(key + 4);
                if (b < GB_COUNT) pi->key[b] = atoi(val);
            } else if (!strncmp(key, "pad.", 4)) {
                GenesisButton b = button_by_name(key + 4);
                if (b < GB_COUNT) parse_pad_bind(val, &pi->pad[b]);
            } else if (!strncmp(key, "combo.", 6)) {
                char *e; long k = strtol(key + 6, &e, 10);
                InputCombo c;
                if (*e || k < 1 || k > INPUT_MAX_COMBOS || !parse_combo(val, &c))
                    fprintf(stderr, "[input] ignoring invalid %s = %s (p%d)\n", key, val, section - 9);
                else pi->combo[k - 1] = c;
            } else if (!strncmp(key, "autofire.", 9)) {
                GenesisButton b = button_by_name_ci(key + 9);
                int hz = atoi(val);
                if (b >= GB_COUNT || hz < 0 || hz > 60)
                    fprintf(stderr, "[input] ignoring invalid %s = %s (p%d)\n", key, val, section - 9);
                else pi->autofire_hz[b] = hz;
            }
        }
    }
    fclose(f);
    return 1;
}

/* ---- save ---------------------------------------------------------------- */

static void write_player(FILE *f, int player)
{
    const PlayerInput *pi = &g_input_map.p[player];
    fprintf(f, "[input.p%d]\n", player + 1);
    fprintf(f, "device = %d        ; 0 none, 1 keyboard, 2 gamepad, 3 both\n", pi->device);
    fprintf(f, "pad_type = %d      ; 0 = 3-button, 1 = 6-button\n", pi->pad_type);
    fprintf(f, "deadzone = %d\n", pi->deadzone_pct);
    for (int b = 0; b < GB_COUNT; b++)
        fprintf(f, "key.%s = %d\n", input_button_name((GenesisButton)b), pi->key[b]);
    for (int b = 0; b < GB_COUNT; b++) {
        char buf[32];
        format_pad_bind(&pi->pad[b], buf, sizeof(buf));
        fprintf(f, "pad.%s = %s\n", input_button_name((GenesisButton)b), buf);
    }
    for (int k = 0; k < INPUT_MAX_COMBOS; k++) {
        if (pi->combo[k].kind == COMBO_SRC_NONE || !pi->combo[k].dest) continue;
        char buf[160];
        format_combo(&pi->combo[k], buf, sizeof buf);
        fprintf(f, "combo.%d = %s\n", k + 1, buf);
    }
    for (int b = 0; b < GB_COUNT; b++)
        if (pi->autofire_hz[b] > 0)
            fprintf(f, "autofire.%s = %d\n", input_button_name((GenesisButton)b), pi->autofire_hz[b]);
    fprintf(f, "\n");
}

void app_config_reload_preserving_mods(const char *path)
{
    int on=g_app_config.custom_widescreen,aspect=g_app_config.custom_aspect,diagnostics=g_app_config.replay_diagnostics;
    int rate=g_app_config.presentation_rate,bypass=g_app_config.audio_filter_bypass;
    app_config_load(path);
    g_app_config.presentation_rate=rate;g_app_config.audio_filter_bypass=bypass;
    g_app_config.custom_widescreen=on;g_app_config.custom_aspect=aspect;
    g_app_config.replay_diagnostics=diagnostics;
}
/* Writes ONLY the runner-owned sections, fresh, to `path` (merge happens in
 * app_config_save). */
static int write_runner_ini(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;

    fprintf(f, "# segagenesisrecomp launcher settings. Edited by the launcher;\n"
               "# hand-editable. SDL scancodes are numeric (see SDL_scancode.h).\n\n");
    fprintf(f, "[video]\n");
    fprintf(f, "window_scale = %d\n",     g_app_config.window_scale);
    fprintf(f, "fullscreen = %d\n",       g_app_config.fullscreen);
    fprintf(f, "linear_filter = %d\n",    g_app_config.linear_filter);
    fprintf(f, "internal_scale = %d\n",   g_app_config.internal_scale);
    fprintf(f, "integer_scale = %d\n",    g_app_config.integer_scale);
    fprintf(f, "widescreen = %d\n",       g_app_config.widescreen);
    fprintf(f, "widescreen_cells = %d\n", g_app_config.widescreen_cells);
    fprintf(f, "presentation_rate = %d\n", g_app_config.presentation_rate);
    if (s_video_backend_seen || g_app_config.video_backend != 0)
        fprintf(f, "backend = %s\n", app_config_video_backend_name(g_app_config.video_backend));
    fprintf(f, "\n");
    fprintf(f, "[audio]\n");
    fprintf(f, "volume = %d\n",           g_app_config.volume);
    fprintf(f, "frequency = %d\n",      g_app_config.audio_freq);
    fprintf(f, "bypass_filter = %d\n\n", g_app_config.audio_filter_bypass);
    fprintf(f, "[launcher]\n");
    fprintf(f, "skip_launcher = %d\n\n",  g_app_config.skip_launcher);
    fprintf(f, "[rewind]\nenabled = %d\ndepth = %d\ninterval = %d\n\n",
            g_app_config.rewind_enabled, g_app_config.rewind_depth,
            g_app_config.rewind_interval);
    fprintf(f, "[mods.widescreen]\nenabled = %d\naspect = %s\n\n",
            g_app_config.custom_widescreen, app_config_aspect_mode(g_app_config.custom_aspect));
    fprintf(f,"[mods.diagnostics]\nenabled = %d\n\n",g_app_config.replay_diagnostics);

    fprintf(f, "[input]\npad_hotkeys = %d   ; 0 frees pad LB/RB/Back from quicksave/quickload/turbo/overlay\n\n",
            g_input_map.pad_hotkeys ? 1 : 0);
    for (int p = 0; p < INPUT_MAX_PLAYERS; ++p) write_player(f, p);

    int ok=!ferror(f);
    if(fclose(f)!=0)ok=0;
    return ok;
}

/* ---- merge-preserving save ----------------------------------------------
 * settings.ini is shared with the game (e.g. [ec.audio]) and the user's
 * comments. Saving rewrites only runner-owned keys; every other section, line,
 * comment and unknown key is kept verbatim. */
typedef struct { char **v; int n, cap; } IniLines;
typedef struct { char name[64]; IniLines l; } IniSec;   /* name "" = preamble */
typedef struct { IniSec *s; int n, cap; } IniDoc;

static void il_add(IniLines *l, const char *s, size_t len)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->v = (char **)realloc(l->v, (size_t)l->cap * sizeof *l->v);
    }
    char *c = (char *)malloc(len + 1);
    memcpy(c, s, len); c[len] = 0;
    l->v[l->n++] = c;
}

static IniSec *doc_add(IniDoc *d, const char *name)
{
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 16;
        d->s = (IniSec *)realloc(d->s, (size_t)d->cap * sizeof *d->s);
    }
    IniSec *s = &d->s[d->n++];
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name, "%s", name);
    return s;
}

static void doc_free(IniDoc *d)
{
    for (int i = 0; i < d->n; i++) {
        for (int j = 0; j < d->s[i].l.n; j++) free(d->s[i].l.v[j]);
        free(d->s[i].l.v);
    }
    free(d->s);
    memset(d, 0, sizeof *d);
}

/* Section name of a header line ("[name]"), or 0. */
static int header_name(const char *line, char *out, size_t n)
{
    while (*line == ' ' || *line == '\t') line++;
    if (*line != '[') return 0;
    const char *e = strchr(line, ']');
    if (!e) return 0;
    size_t len = (size_t)(e - line - 1);
    if (len >= n) len = n - 1;
    memcpy(out, line + 1, len); out[len] = 0;
    return 1;
}

static int doc_parse(IniDoc *d, const char *text, size_t len)
{
    doc_add(d, "");
    IniSec *cur = &d->s[0];
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(text + pos, '\n', len - pos);
        size_t end = nl ? (size_t)(nl - text) + 1 : len;
        char one[1024], name[64];
        size_t ll = end - pos;
        if (ll >= sizeof one) ll = sizeof one - 1;   /* absurdly long lines are truncated */
        memcpy(one, text + pos, ll); one[ll] = 0;
        if (header_name(one, name, sizeof name)) cur = doc_add(d, name);
        il_add(&cur->l, one, ll);
        pos = end;
    }
    /* Keep verbatim whether the file ended with a newline: add one if absent. */
    return 1;
}

/* Extracts key and value (trailing "; comment" and spaces removed). 0 if not a pair. */
static int line_kv(const char *line, char *key, size_t kn, char *val, size_t vn)
{
    while (*line == ' ' || *line == '\t') line++;
    if (!*line || *line == ';' || *line == '#' || *line == '[' || *line == '\r' || *line == '\n') return 0;
    const char *eq = strchr(line, '=');
    if (!eq) return 0;
    size_t k = (size_t)(eq - line);
    while (k && (line[k - 1] == ' ' || line[k - 1] == '\t')) k--;
    if (k >= kn) k = kn - 1;
    memcpy(key, line, k); key[k] = 0;
    const char *v = eq + 1;
    while (*v == ' ' || *v == '\t') v++;
    size_t l = 0;
    while (v[l] && v[l] != ';' && v[l] != '\r' && v[l] != '\n') l++;
    while (l && (v[l - 1] == ' ' || v[l - 1] == '\t')) l--;
    if (l >= vn) l = vn - 1;
    memcpy(val, v, l); val[l] = 0;
    return 1;
}

static int is_blank(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    return !*s;
}

static IniSec *doc_find(IniDoc *d, const char *name)
{
    for (int i = 1; i < d->n; i++) if (!strcmp(d->s[i].name, name)) return &d->s[i];
    return NULL;
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)(sz > 0 ? sz : 0) + 1);
    size_t got = sz > 0 ? fread(buf, 1, (size_t)sz, f) : 0;
    fclose(f);
    buf[got] = 0; *len = got;
    return buf;
}

static void emit_line(FILE *f, const char *line)
{
    size_t l = strlen(line);
    fwrite(line, 1, l, f);
    if (!l || line[l - 1] != '\n') fputc('\n', f);
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static int replace_file(const char *tmp, const char *dst)
{ return MoveFileExA(tmp, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 1 : 0; }
#else
static int replace_file(const char *tmp, const char *dst) { return rename(tmp, dst) == 0; }
#endif

int app_config_save(const char *path)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    char gen[1100];
    snprintf(gen, sizeof gen, "%s.gen", path);
    if (!write_runner_ini(gen)) return 0;

    size_t glen = 0, olen = 0;
    char *gtext = slurp(gen, &glen);
    char *otext = slurp(path, &olen);
    remove(gen);
    if (!gtext) { free(otext); return 0; }

    IniDoc g = {0}, o = {0};
    doc_parse(&g, gtext, glen);
    if (otext) doc_parse(&o, otext, olen);
    free(gtext); free(otext);

    FILE *f = fopen(tmp, "wb");
    if (!f) { doc_free(&g); doc_free(&o); return 0; }

    /* Preamble: the user's if the file existed, else the runner's header. */
    IniSec *pre = o.n ? &o.s[0] : &g.s[0];
    for (int j = 0; j < pre->l.n; j++) emit_line(f, pre->l.v[j]);

    unsigned char *used = (unsigned char *)calloc((size_t)(g.n + 1), 1);
    for (int i = 1; i < o.n; i++) {
        IniSec *os = &o.s[i];
        IniSec *gs = doc_find(&g, os->name);
        int gi = gs ? (int)(gs - g.s) : 0;
        if (!gs || used[gi]) {   /* not ours (or duplicate section): verbatim */
            for (int j = 0; j < os->l.n; j++) emit_line(f, os->l.v[j]);
            continue;
        }
        used[gi] = 1;
        int is_player = !strncmp(os->name, "input.p", 7);
        unsigned char *seen = (unsigned char *)calloc((size_t)(gs->l.n + 1), 1);
        /* Pass 1: decide which existing lines survive (and in what form). */
        char **out = (char **)calloc((size_t)os->l.n + 1, sizeof *out);
        int outn = 0;
        for (int j = 0; j < os->l.n; j++) {
            char k[96], v[256], gk[96], gv[256];
            const char *line = os->l.v[j];
            if (j == 0 || !line_kv(line, k, sizeof k, v, sizeof v)) { out[outn++] = (char *)line; continue; }
            int match = -1;
            for (int m = 1; m < gs->l.n; m++)
                if (line_kv(gs->l.v[m], gk, sizeof gk, gv, sizeof gv) && !strcmp(gk, k)) { match = m; break; }
            if (match >= 0) {
                if (seen[match]) continue;          /* duplicate runner key: drop */
                seen[match] = 1;
                line_kv(gs->l.v[match], gk, sizeof gk, gv, sizeof gv);
                out[outn++] = !strcmp(v, gv) ? (char *)line : gs->l.v[match];
            } else if (is_player && (!strncmp(k, "combo.", 6) || !strncmp(k, "autofire.", 9))) {
                continue;                           /* runner key no longer set */
            } else out[outn++] = (char *)line;      /* unknown key / comment: keep */
        }
        /* Missing runner keys go after the last non-blank line of the section. */
        int last = outn;
        while (last > 1 && is_blank(out[last - 1])) last--;
        for (int j = 0; j < last; j++) emit_line(f, out[j]);
        for (int m = 1; m < gs->l.n; m++) {
            char gk[96], gv[256];
            if (!seen[m] && line_kv(gs->l.v[m], gk, sizeof gk, gv, sizeof gv)) emit_line(f, gs->l.v[m]);
        }
        for (int j = last; j < outn; j++) emit_line(f, out[j]);
        free(out); free(seen);
    }
    /* Runner sections absent from the existing file go at the end. */
    for (int i = 1; i < g.n; i++) {
        if (used[i]) continue;
        if (o.n > 1) fputc('\n', f);
        for (int j = 0; j < g.s[i].l.n; j++) emit_line(f, g.s[i].l.v[j]);
    }
    free(used);
    doc_free(&g); doc_free(&o);

    int ok = !ferror(f);
    if (fclose(f) != 0) ok = 0;
    if (ok) ok = replace_file(tmp, path);
    if (!ok) remove(tmp);
    return ok;
}

static const char *const custom_aspects[]={"fit","16:9","21:9","32:9"};
const char *app_config_aspect_mode(int aspect)
{
    return custom_aspects[aspect>=0 && aspect<4?aspect:0];
}
int app_config_aspect_index(const char *mode)
{
    if(!mode)return -1;
    if(!strcmp(mode,"adaptive"))return 0;
    for(int i=0;i<4;++i)if(!strcmp(mode,custom_aspects[i]))return i;
    return -1;
}
int app_config_presentation_index(int rate)
{ return rate==120?1:rate==144?2:rate==-1?3:0; }
int app_config_presentation_rate(int index)
{ static const int rates[]={0,120,144,-1};return index>=0 && index<4?rates[index]:0; }
static const char *const k_video_backends[] = {
    "auto", "d3d12", "vulkan", "metal", "opengl", "software"
};
int app_config_video_backend_index(const char *name)
{
    if (!name || !*name) return -1;
    if (ieq(name, "direct3d12")) return 1;
    if (ieq(name, "gl")) return 4;
    for (int i = 0; i < 6; ++i)
        if (ieq(name, k_video_backends[i])) return i;
    return -1;
}
const char *app_config_video_backend_name(int index)
{
    return (index >= 0 && index < 6) ? k_video_backends[index] : k_video_backends[0];
}
void app_config_apply_video(const GameVideo *video)
{
    if(video && video->presentation_configure)
        video->presentation_configure(g_app_config.presentation_rate!=0);
    if(video && video->configure)video->configure(g_app_config.custom_widescreen?
        app_config_aspect_mode(g_app_config.custom_aspect):"off");
}

#if RECOMP_LAUNCHER
#include "recomp_launcher.h"
/* Same built-in feature-provider contract as Super Metroid/F-Zero. It is
 * offered only when the game supplies a custom renderer; no external archive
 * or game-specific addresses belong in the shared settings bridge. */
static char s_mod_settings[600],s_mod_error[128];
static int s_mod_video_available,s_mod_interp_available;
static int interpolation_identity(const char *p,const char *f)
{ return p && f && !strcmp(p,"high-refresh") && !strcmp(f,"interpolation"); }
static int audio_identity(const char *p,const char *f)
{ return p && f && !strcmp(p,"audio-output") && !strcmp(f,"unfiltered"); }
static const char *const presentation_choices[]={"off","120","144","display"};
static const char *const presentation_labels[]={"Off (original rate)","120 Hz","144 Hz","Display refresh rate"};
static int diagnostic_identity(const char *package,const char *feature) {
    return package && feature && !strcmp(package,"playtest-diagnostics") && !strcmp(feature,"replay");
}
static int video_mod_identity(const char *package,const char *feature)
{
    return package && feature && !strcmp(package,"custom-widescreen") && !strcmp(feature,"widescreen");
}
static int video_mod_count(void *ctx) { (void)ctx;return 2+s_mod_video_available+s_mod_interp_available; }
#define MOD_COPY(dst,src) snprintf(dst,sizeof(dst),"%s",src)
static int video_mod_package(void *ctx,int i,RecompLauncherCModPackage *out)
{
    (void)ctx;if(!out || i<0 || i>=video_mod_count(ctx))return 0;
    memset(out,0,sizeof(*out));
    if(i==1+s_mod_video_available+s_mod_interp_available) {
        MOD_COPY(out->id,"audio-output");MOD_COPY(out->name,"Audio");MOD_COPY(out->version,"1");
        MOD_COPY(out->description,"Native sound output options.");out->enabled=g_app_config.audio_filter_bypass;return 1;
    }
    if(s_mod_interp_available && i==1+s_mod_video_available) {
        MOD_COPY(out->id,"high-refresh");MOD_COPY(out->name,"High refresh rate");MOD_COPY(out->version,"1");
        MOD_COPY(out->description,"Interpolate camera and actors between original game ticks. Adds one tick of visual latency; game and audio speed stay unchanged.");
        out->enabled=g_app_config.presentation_rate!=0;out->option_count=1;return 1;
    }
    if(i==s_mod_video_available) {
        MOD_COPY(out->id,"playtest-diagnostics");MOD_COPY(out->name,"Playtest Diagnostics");MOD_COPY(out->version,"1");
        MOD_COPY(out->author,"GenesisRecomp contributors");MOD_COPY(out->license,"PolyForm Noncommercial 1.0.0");
        MOD_COPY(out->description,"Automatically record replayable bug reports in logs. Attach the replay and its sidecars when reporting a problem.");
        out->enabled=g_app_config.replay_diagnostics;return 1;
    }
    MOD_COPY(out->id,"custom-widescreen");MOD_COPY(out->name,"Widescreen");MOD_COPY(out->version,"1");
    MOD_COPY(out->author,"GenesisRecomp contributors");
    MOD_COPY(out->description,"Custom scene renderer with expanded scenery, objects and screen-anchored HUD.");
    MOD_COPY(out->license,"PolyForm Noncommercial 1.0.0");
    out->enabled=g_app_config.custom_widescreen;out->option_count=1;return 1;
}
static int video_mod_feature(void *ctx,int i,RecompLauncherCModFeature *out)
{
    (void)ctx;if(!out || i<0 || i>=video_mod_count(ctx))return 0;
    memset(out,0,sizeof(*out));
    if(i==1+s_mod_video_available+s_mod_interp_available) {
        MOD_COPY(out->id,"unfiltered");MOD_COPY(out->package_id,"audio-output");MOD_COPY(out->package_name,"Audio");
        MOD_COPY(out->name,"Unfiltered audio");MOD_COPY(out->group,"Audio");
        MOD_COPY(out->description,"Bypass native hardware low-pass filters. A separate enhanced FM path retains its own sound.");
        out->enabled=g_app_config.audio_filter_bypass;return 1;
    }
    if(s_mod_interp_available && i==1+s_mod_video_available) {
        MOD_COPY(out->id,"interpolation");MOD_COPY(out->package_id,"high-refresh");MOD_COPY(out->package_name,"High refresh rate");
        MOD_COPY(out->name,"High refresh rate");MOD_COPY(out->group,"Presentation");
        MOD_COPY(out->description,"Smooth camera and actors at 120 Hz, 144 Hz or the display refresh. Original simulation and audio rate; one tick of visual latency. Unsupported scenes repeat their completed image.");
        out->enabled=g_app_config.presentation_rate!=0;out->option_count=1;return 1;
    }
    if(i==s_mod_video_available) {
        MOD_COPY(out->id,"replay");MOD_COPY(out->package_id,"playtest-diagnostics");
        MOD_COPY(out->package_name,"Playtest Diagnostics");MOD_COPY(out->package_version,"1");
        MOD_COPY(out->name,"Replayable feedback");MOD_COPY(out->group,"Diagnostics");
        MOD_COPY(out->author,"GenesisRecomp contributors");
        MOD_COPY(out->description,"Default on. Records controller inputs, settings, mods and state checks for offline reproduction. Zip the game's feedback replay and all sidecars from logs after a problem.");
        MOD_COPY(out->status,g_app_config.replay_diagnostics?"Recording on next launch":"Disabled");
        out->enabled=g_app_config.replay_diagnostics;return 1;
    }
    MOD_COPY(out->id,"widescreen");MOD_COPY(out->package_id,"custom-widescreen");
    MOD_COPY(out->package_name,"Widescreen");MOD_COPY(out->package_version,"1");
    MOD_COPY(out->name,"Widescreen");MOD_COPY(out->group,"Presentation");
    MOD_COPY(out->author,"GenesisRecomp contributors");
    MOD_COPY(out->description,"Use the custom scene renderer. Adaptive follows the entire window without a 32:9 cap. Disabled restores native rendering.");
    out->enabled=g_app_config.custom_widescreen;out->option_count=1;
    MOD_COPY(out->status,out->enabled?"Enabled (experimental)":"Disabled (native renderer)");return 1;
}
static int video_mod_option(void *ctx,const char *package,const char *feature,int i,RecompLauncherCModOption *out)
{
    (void)ctx;
    if(out && i==0 && s_mod_interp_available && interpolation_identity(package,feature)) {
        memset(out,0,sizeof(*out));out->type=RECOMP_MOD_OPTION_CHOICE;out->step=1;out->choice_count=4;
        MOD_COPY(out->id,"rate");MOD_COPY(out->label,"Presentation rate");
        MOD_COPY(out->value,presentation_choices[app_config_presentation_index(g_app_config.presentation_rate)]);
        MOD_COPY(out->default_value,"off");return 1;
    }
    if(!out || i!=0 || !video_mod_identity(package,feature))return 0;
    memset(out,0,sizeof(*out));out->type=RECOMP_MOD_OPTION_CHOICE;out->step=1;out->choice_count=4;
    MOD_COPY(out->id,"aspect");MOD_COPY(out->label,"Aspect ratio");
    MOD_COPY(out->description,"Fixed 16:9, 21:9, 32:9, or Adaptive to fit the window. Pixels are not stretched.");
    MOD_COPY(out->value,app_config_aspect_mode(g_app_config.custom_aspect));MOD_COPY(out->default_value,"fit");return 1;
}
static int video_mod_choice(void *ctx,const char *package,const char *feature,const char *option,int i,RecompLauncherCModChoice *out)
{
    (void)ctx;
    if(out && option && !strcmp(option,"rate") && i>=0 && i<4 && s_mod_interp_available && interpolation_identity(package,feature)) {
        memset(out,0,sizeof(*out));MOD_COPY(out->value,presentation_choices[i]);MOD_COPY(out->label,presentation_labels[i]);return 1;
    }
    if(!out || !option || strcmp(option,"aspect") || i<0 || i>=4 || !video_mod_identity(package,feature))return 0;
    memset(out,0,sizeof(*out));MOD_COPY(out->value,custom_aspects[i]);
    MOD_COPY(out->label,i==3?"32:9 (experimental)":i?custom_aspects[i]:"Adaptive (fit window)");return 1;
}
static int video_mod_enable(void *ctx,const char *package,const char *feature,int on)
{
    if(audio_identity(package,feature)) {g_app_config.audio_filter_bypass=on!=0;return 1;}
    if(s_mod_interp_available && interpolation_identity(package,feature)) {
        g_app_config.presentation_rate=on?(g_app_config.presentation_rate?g_app_config.presentation_rate:120):0;return 1;
    }
    if(diagnostic_identity(package,feature)) {g_app_config.replay_diagnostics=on!=0;return 1;}
    (void)ctx;if(!video_mod_identity(package,feature))return 0;
    g_app_config.custom_widescreen=on!=0;return 1;
}
static int video_mod_set(void *ctx,const char *package,const char *feature,const char *option,const char *value)
{
    (void)ctx;
    if(s_mod_interp_available && interpolation_identity(package,feature) && option && !strcmp(option,"rate") && value) {
        for(int n=0;n<4;++n)if(!strcmp(value,presentation_choices[n])) {g_app_config.presentation_rate=app_config_presentation_rate(n);return 1;}
        return 0;
    }
    int aspect=app_config_aspect_index(value);
    if(!video_mod_identity(package,feature) || !option || strcmp(option,"aspect") || aspect<0)return 0;
    g_app_config.custom_aspect=aspect;return 1;
}
static int video_mod_commit(void *ctx,const char *image)
{
    (void)ctx;(void)image;s_mod_error[0]=0;
    /* Keep any controller rebindings the launcher already persisted. */
    app_config_reload_preserving_mods(s_mod_settings);
    if(app_config_save(s_mod_settings))return 1;
    MOD_COPY(s_mod_error,"Unable to save widescreen settings.ini");return 0;
}
static const char *video_mod_error(void *ctx) { (void)ctx;return s_mod_error; }
const RecompLauncherCModProvider *app_config_video_mods(const GameVideo *video,const char *path)
{
    static RecompLauncherCModProvider provider;
    s_mod_video_available=game_video_has_viewport(video);
    s_mod_interp_available=video && video->interpolate && video->presentation_capture && video->presentation_configure;
    snprintf(s_mod_settings,sizeof s_mod_settings,"%s",path?path:"");s_mod_error[0]=0;
    memset(&provider,0,sizeof provider);
    provider.package_count=video_mod_count;provider.package_get=video_mod_package;
    provider.feature_count=video_mod_count;provider.feature_get=video_mod_feature;
    provider.feature_option_get=video_mod_option;provider.feature_choice_get=video_mod_choice;
    provider.feature_enable=video_mod_enable;provider.feature_set_option=video_mod_set;
    provider.commit=video_mod_commit;provider.last_error=video_mod_error;
    provider.archive_extension=".genmod";provider.archive_description="GenesisRecomp mod package";
    return &provider;
}
#undef MOD_COPY
#endif

/* ---- rom.cfg ------------------------------------------------------------- */

int rom_cfg_read(const char *path, char *out, size_t out_len)
{
    if (!out || out_len == 0) return 0;
    out[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fgets(out, (int)out_len, f)) {
        char *s = trim(out);
        if (s != out) memmove(out, s, strlen(s) + 1);
    }
    fclose(f);
    return out[0] ? 1 : 0;
}

void rom_cfg_write(const char *path, const char *rom_path)
{
    if (!rom_path || !*rom_path) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "%s\n", rom_path);
    fclose(f);
}
