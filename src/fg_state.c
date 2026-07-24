#include "fg_state.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <ps5/kernel.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#ifndef CTL_KERN
#error "sys/sysctl.h did not provide CTL_KERN"
#endif

#ifndef SSTOP
#define SSTOP 4 /* FreeBSD proc state: process stopped */
#endif

/*
 * Active-vs-suspended detection.
 *
 * On retail firmware the SceShellCore / LNC lifecycle prints that this code
 * scans for in kern.msgbuf ("SetControllerFocus", "VideoOut: shared",
 * "OnFocusActiveSceneChanged", ...) are not emitted to the kernel message
 * buffer, so the msgbuf path yields no decisive evidence and every query
 * collapses to LOADED_UNKNOWN. The reliable, always-available signal is the
 * eboot process's accumulated CPU time (kinfo_proc.ki_runtime): a foreground
 * title advances it continuously, a backgrounded/suspended title has all of
 * its threads stopped so it stays frozen. We sample ki_runtime across a short
 * window and classify on the delta, keeping the msgbuf path as a
 * higher-confidence override when it does happen to fire.
 */
#define FG_ACTIVITY_WINDOW_US 300000u /* min sampling window */
#define FG_ACTIVITY_CPU_MIN_US 4000u  /* >~1.3% of one core over the window */

struct activity {
    int have;                /* both samples succeeded */
    uint64_t cpu_delta_us;   /* eboot CPU time accrued over the window */
    uint64_t elapsed_us;     /* measured wall time of the window */
    int stat_b;              /* proc state at the second sample */
};

struct proc_offsets {
    uint32_t titleid;
    uint32_t contentid;
};

struct parsed_log {
    uint32_t controller_focus;
    uint32_t game_appid;
    char focus_to[96];
    char lifecycle[32];
    char background_title[16];
    char last_line[256];
    int saw_controller;
    int saw_game_video;
    int saw_focus;
    int saw_lifecycle;
};

static void zcopy(char *dst, size_t dstsz, const char *src)
{
    if (!dst || dstsz == 0)
        return;
    dst[0] = '\0';
    if (!src)
        return;
    snprintf(dst, dstsz, "%s", src);
}

static int starts_titleid(const char *s)
{
    if (!s)
        return 0;
    for (int i = 0; i < 4; i++) {
        if (s[i] < 'A' || s[i] > 'Z')
            return 0;
    }
    for (int i = 4; i < 9; i++) {
        if (s[i] < '0' || s[i] > '9')
            return 0;
    }
    return 1;
}

static int find_titleid_bytes(const uint8_t *buf, size_t len, char out[16])
{
    if (!buf || len < 9 || !out)
        return -1;
    for (size_t i = 0; i + 9 <= len; i++) {
        if (starts_titleid((const char *)buf + i)) {
            memcpy(out, buf + i, 9);
            out[9] = '\0';
            return 0;
        }
    }
    return -1;
}

static int find_contentid_bytes(const uint8_t *buf, size_t len, char *out, size_t outsz)
{
    if (!buf || len < 17 || !out || outsz == 0)
        return -1;
    out[0] = '\0';
    for (size_t i = 0; i + 17 <= len; i++) {
        const uint8_t *s = buf + i;
        int ok = 1;
        for (int j = 0; j < 2; j++)
            ok &= (s[j] >= 'A' && s[j] <= 'Z');
        for (int j = 2; j < 6; j++)
            ok &= (s[j] >= '0' && s[j] <= '9');
        ok &= (s[6] == '-');
        for (int j = 7; j < 11; j++)
            ok &= (s[j] >= 'A' && s[j] <= 'Z');
        for (int j = 11; j < 16; j++)
            ok &= (s[j] >= '0' && s[j] <= '9');
        ok &= (s[16] == '_');
        if (!ok)
            continue;
        size_t k = 0;
        while (i + k < len && s[k] != 0 && k + 1 < outsz) {
            out[k] = (char)s[k];
            k++;
        }
        out[k] = '\0';
        return 0;
    }
    return -1;
}

static void get_proc_offsets(struct proc_offsets *out)
{
    uint32_t fw = kernel_get_fw_version() & 0xffff0000u;
    memset(out, 0, sizeof(*out));
    out->titleid = fw >= 0x8000000u ? 0x470u :
                   fw >= 0x7000000u ? 0x49Au :
                   fw >= 0x6000000u ? 0x498u : 0x470u;
    out->contentid = fw >= 0x12000000u ? 0x504u :
                     fw >= 0x8000000u  ? 0x4F4u :
                     fw >= 0x7000000u  ? 0x4FCu :
                     fw >= 0x6000000u  ? 0x4ECu : 0x4C4u;
}

static int is_eboot_comm(const char *comm)
{
    return comm && strncmp(comm, "eboot.bin", 9) == 0
           && (comm[9] == '\0' || comm[9] == ' ');
}

static int find_eboot(struct fg_state_response *out)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t sz = 0;
    uint8_t *buf = NULL;
    struct kinfo_proc *best = NULL;
    int best_pid = 0;

    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz == 0)
        return -1;
    buf = malloc(sz);
    if (!buf)
        return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) != 0) {
        free(buf);
        return -1;
    }

    for (uint8_t *p = buf; p < buf + sz; ) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0)
            break;
        if (is_eboot_comm(ki->ki_comm) && ki->ki_pid > best_pid) {
            best = ki;
            best_pid = ki->ki_pid;
        }
        p += ki->ki_structsize;
    }

    if (!best) {
        free(buf);
        return 0;
    }

    out->pid = (uint32_t)best->ki_pid;
    out->proc_state = best->ki_stat;
    out->runtime_us = best->ki_runtime;
    out->pctcpu = best->ki_pctcpu;
    out->slptime = best->ki_slptime;
    zcopy(out->comm, sizeof(out->comm), best->ki_comm);

    struct proc_offsets off;
    get_proc_offsets(&off);
    intptr_t kproc = kernel_get_proc(best->ki_pid);
    if (kproc) {
        uint8_t proc_buf[0x800];
        memset(proc_buf, 0, sizeof(proc_buf));
        if (kernel_copyout(kproc, proc_buf, sizeof(proc_buf)) == 0) {
            if (find_contentid_bytes(proc_buf + 0x440, 0x200,
                                     out->contentid, sizeof(out->contentid)) != 0
                && off.contentid + sizeof(out->contentid) <= sizeof(proc_buf)) {
                memcpy(out->contentid, proc_buf + off.contentid,
                       sizeof(out->contentid) - 1);
                out->contentid[sizeof(out->contentid) - 1] = '\0';
            }
            if (find_titleid_bytes(proc_buf + 0x440, 0x200, out->titleid) != 0
                && off.titleid + 9 <= sizeof(proc_buf)) {
                memcpy(out->titleid, proc_buf + off.titleid, 9);
                out->titleid[9] = '\0';
            }
        }
    }

    free(buf);
    return 1;
}

/*
 * Human-readable title name.
 *
 * PS5 stores the localized display name in sce_sys/param.json (not param.sfo)
 * under localizedParameters.<lang>.titleName. We read it straight from the
 * console so callers never need an external PPSA->name lookup. Preference
 * order: the app's defaultLanguage, then en-US, then the first titleName found.
 */

/* Decode a JSON string starting at the opening quote into out (NUL-terminated).
 * Returns 0 on success. Handles the common escapes plus BMP \uXXXX. */
static int json_decode_string(const char *p, char *out, size_t outsz)
{
    size_t o = 0;
    if (!p || *p != '"' || outsz == 0)
        return -1;
    p++;
    while (*p && *p != '"' && o + 1 < outsz) {
        if (*p != '\\') {
            out[o++] = *p++;
            continue;
        }
        p++;
        switch (*p) {
        case '\0': out[o] = '\0'; return -1;
        case 'n': out[o++] = '\n'; break;
        case 't': out[o++] = '\t'; break;
        case 'r': out[o++] = '\r'; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case '/': out[o++] = '/'; break;
        case '\\': out[o++] = '\\'; break;
        case '"': out[o++] = '"'; break;
        case 'u': {
            unsigned int cp = 0;
            int ok = 1;
            for (int i = 0; i < 4; i++) {
                char h = p[1 + i];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                else { ok = 0; break; }
            }
            if (!ok) { out[o++] = 'u'; break; }
            p += 4;
            if (cp < 0x80) {
                if (o + 1 < outsz) out[o++] = (char)cp;
            } else if (cp < 0x800) {
                if (o + 2 < outsz) {
                    out[o++] = (char)(0xC0 | (cp >> 6));
                    out[o++] = (char)(0x80 | (cp & 0x3F));
                }
            } else {
                if (o + 3 < outsz) {
                    out[o++] = (char)(0xE0 | (cp >> 12));
                    out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                    out[o++] = (char)(0x80 | (cp & 0x3F));
                }
            }
            break;
        }
        default: out[o++] = *p; break;
        }
        p++;
    }
    out[o] = '\0';
    return o > 0 ? 0 : -1;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    return p;
}

/* Extract the string value of a top-level-ish "key":"value" pair. */
static int json_value_for_key(const char *buf, const char *key, char *out, size_t outsz)
{
    char needle[64];
    const char *k, *c;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    k = strstr(buf, needle);
    if (!k)
        return -1;
    c = skip_ws(k + strlen(needle));
    if (*c != ':')
        return -1;
    c = skip_ws(c + 1);
    return json_decode_string(c, out, outsz);
}

/* Find localizedParameters.<lang>.titleName (lang object matched as "<lang>":{). */
static int json_lang_title(const char *buf, const char *lang, char *out, size_t outsz)
{
    char needle[16];
    const char *k;
    snprintf(needle, sizeof(needle), "\"%s\"", lang);
    for (k = strstr(buf, needle); k; k = strstr(k + 1, needle)) {
        const char *c = skip_ws(k + strlen(needle));
        if (*c != ':')
            continue;
        c = skip_ws(c + 1);
        if (*c != '{')
            continue; /* value key like defaultLanguage, not a locale object */
        const char *tn = strstr(c, "\"titleName\"");
        if (!tn)
            continue;
        tn = skip_ws(tn + strlen("\"titleName\""));
        if (*tn != ':')
            continue;
        tn = skip_ws(tn + 1);
        if (json_decode_string(tn, out, outsz) == 0)
            return 0;
    }
    return -1;
}

static int read_param_json(const char *titleid, char *buf, size_t bufsz)
{
    static const char *fmts[] = {
        "/system_ex/app/%s/sce_sys/param.json",
        "/user/app/%s/sce_sys/param.json",
        "/mnt/sandbox/pfsmnt/%s-app0/sce_sys/param.json",
    };
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); i++) {
        char path[256];
        int fd;
        ssize_t n;
        snprintf(path, sizeof(path), fmts[i], titleid);
        fd = open(path, O_RDONLY);
        if (fd < 0)
            continue;
        n = read(fd, buf, bufsz - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            return 0;
        }
    }
    return -1;
}

static void read_title_name(const char *titleid, char *out, size_t outsz)
{
    char *buf;
    char lang[16];

    if (!out || outsz == 0)
        return;
    out[0] = '\0';
    if (!titleid || !titleid[0])
        return;
    buf = malloc(0x10000);
    if (!buf)
        return;
    if (read_param_json(titleid, buf, 0x10000) == 0) {
        lang[0] = '\0';
        if (json_value_for_key(buf, "defaultLanguage", lang, sizeof(lang)) == 0
            && lang[0] && json_lang_title(buf, lang, out, outsz) == 0) {
            /* got default-language title */
        } else if (json_lang_title(buf, "en-US", out, outsz) == 0) {
            /* got English title */
        } else {
            json_value_for_key(buf, "titleName", out, outsz); /* first available */
        }
    }
    free(buf);
}

static uint64_t monotonic_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

/* Read just ki_runtime (us) and ki_stat for a single pid. Returns 0 on ok. */
static int read_proc_runtime(int pid, uint64_t *runtime_us, int *stat)
{
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    size_t sz = 0;
    uint8_t *buf;
    struct kinfo_proc *ki;
    int rc = -1;

    if (pid <= 0)
        return -1;
    /*
     * Size first, then allocate. The kernel's kinfo_proc (ki_structsize) can
     * be larger than the SDK's sizeof(struct kinfo_proc); a fixed-size buffer
     * would get ENOMEM. This mirrors find_eboot()'s dynamic sizing. The
     * leading fields (ki_pid/ki_stat/ki_runtime) sit at stable offsets, so
     * reading them through the SDK struct is safe regardless of trailing size.
     */
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0 || sz < sizeof(*ki))
        return -1;
    buf = malloc(sz);
    if (!buf)
        return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0) == 0 && sz >= sizeof(*ki)) {
        ki = (struct kinfo_proc *)buf;
        if (ki->ki_pid == pid) {
            if (runtime_us)
                *runtime_us = ki->ki_runtime;
            if (stat)
                *stat = ki->ki_stat;
            rc = 0;
        }
    }
    free(buf);
    return rc;
}

/*
 * Measure how much CPU the eboot process accrues over a short window.
 * runtime_a is the first sample (already taken by find_eboot); t_a_us is the
 * monotonic timestamp captured just after that sample.
 */
static void sample_activity(int pid, uint64_t runtime_a, uint64_t t_a_us,
                            struct activity *act)
{
    uint64_t now, runtime_b = 0;
    int stat_b = -1;

    memset(act, 0, sizeof(*act));
    act->stat_b = -1;
    if (pid <= 0)
        return;

    /*
     * Ensure at least FG_ACTIVITY_WINDOW_US elapsed since the first sample.
     * The msgbuf read already consumed some of it; sleep the remainder (or the
     * whole window if we have no usable monotonic clock). The classification
     * does NOT depend on the clock working - only on the runtime delta.
     */
    now = monotonic_us();
    if (t_a_us != 0 && now >= t_a_us && now - t_a_us < FG_ACTIVITY_WINDOW_US)
        usleep((useconds_t)(FG_ACTIVITY_WINDOW_US - (now - t_a_us)));
    else if (t_a_us == 0 || now < t_a_us)
        usleep(FG_ACTIVITY_WINDOW_US);

    if (read_proc_runtime(pid, &runtime_b, &stat_b) != 0)
        return;

    now = monotonic_us();
    if (t_a_us != 0 && now > t_a_us)
        act->elapsed_us = now - t_a_us;
    else
        act->elapsed_us = FG_ACTIVITY_WINDOW_US; /* nominal, clock unavailable */
    act->cpu_delta_us = runtime_b > runtime_a ? runtime_b - runtime_a : 0;
    act->stat_b = stat_b;
    act->have = 1;
}

static int read_msgbuf(char **out_buf, size_t *out_len)
{
    size_t sz = 0;
    char *buf;
    int rc;

    *out_buf = NULL;
    *out_len = 0;

    rc = sysctlbyname("kern.msgbuf", NULL, &sz, NULL, 0);
    if (rc != 0 || sz == 0) {
        /* Some kernels do not support sizing first; try a conservative buffer. */
        sz = 262144;
    }
    if (sz > 524288)
        sz = 524288;
    buf = malloc(sz + 1);
    if (!buf)
        return -ENOMEM;
    memset(buf, 0, sz + 1);
    rc = sysctlbyname("kern.msgbuf", buf, &sz, NULL, 0);
    if (rc != 0) {
        int err = errno ? -errno : -1;
        free(buf);
        return err;
    }
    buf[sz] = '\0';
    *out_buf = buf;
    *out_len = sz;
    return 0;
}

static const char *find_substr(const char *hay, const char *needle)
{
    return strstr(hay, needle);
}

static int parse_hex_or_dec(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;
    if (!s || !out)
        return -1;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno != 0 || end == s)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int parse_hex_digits(const char *s, uint32_t *out)
{
    char *end = NULL;
    unsigned long v;
    if (!s || !out)
        return -1;
    errno = 0;
    v = strtoul(s, &end, 16);
    if (errno != 0 || end == s)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static void update_last_line(struct parsed_log *pl, const char *line, size_t len)
{
    size_t n = len;
    if (n >= sizeof(pl->last_line))
        n = sizeof(pl->last_line) - 1;
    memcpy(pl->last_line, line, n);
    pl->last_line[n] = '\0';
}

static void parse_line(const char *line, size_t len, const struct fg_state_response *state,
                       struct parsed_log *pl)
{
    char tmp[512];
    size_t n = len;
    if (n >= sizeof(tmp))
        n = sizeof(tmp) - 1;
    memcpy(tmp, line, n);
    tmp[n] = '\0';

    const char *p;
    if ((p = find_substr(tmp, "VideoOut: shared (pid=0x")) != NULL) {
        uint32_t pid = 0, appid = 0;
        p += strlen("VideoOut: shared (pid=0x");
        if (parse_hex_digits(p, &pid) == 0) {
            const char *a = strstr(p, "appId=0x");
            if (a && parse_hex_digits(a + strlen("appId=0x"), &appid) == 0) {
                if (pid == state->pid && pid != 0) {
                    pl->game_appid = appid;
                    pl->saw_game_video = 1;
                    update_last_line(pl, line, len);
                }
            }
        }
    }

    if ((p = find_substr(tmp, "SetControllerFocus(")) != NULL) {
        p += strlen("SetControllerFocus(");
        if (p[0] != '-') {
            uint32_t focus = 0;
            if (parse_hex_or_dec(p, &focus) == 0) {
                pl->controller_focus = focus;
                pl->saw_controller = 1;
                update_last_line(pl, line, len);
            }
        }
    }

    if ((p = find_substr(tmp, "OnFocusActiveSceneChanged")) != NULL) {
        const char *arrow = strstr(tmp, "-> [");
        if (arrow) {
            arrow += 4;
            const char *end = strchr(arrow, ']');
            size_t copy = end && end > arrow ? (size_t)(end - arrow) : strlen(arrow);
            if (copy >= sizeof(pl->focus_to))
                copy = sizeof(pl->focus_to) - 1;
            memcpy(pl->focus_to, arrow, copy);
            pl->focus_to[copy] = '\0';
            pl->saw_focus = 1;
            update_last_line(pl, line, len);
        }
    }

    if (find_substr(tmp, "resumeApp()") || find_substr(tmp, "sceApplicationResume")
        || (find_substr(tmp, "AppId=") && find_substr(tmp, "resumed"))) {
        zcopy(pl->lifecycle, sizeof(pl->lifecycle), "resume");
        pl->saw_lifecycle = 1;
        update_last_line(pl, line, len);
    }
    if (find_substr(tmp, "suspendApp()") || find_substr(tmp, "sceApplicationSuspend")
        || (find_substr(tmp, "AppId=") && find_substr(tmp, "suspended"))) {
        zcopy(pl->lifecycle, sizeof(pl->lifecycle), "suspend");
        pl->saw_lifecycle = 1;
        update_last_line(pl, line, len);
    }

    if ((p = find_substr(tmp, "/user/app/")) != NULL) {
        p += strlen("/user/app/");
        if (starts_titleid(p)) {
            memcpy(pl->background_title, p, 9);
            pl->background_title[9] = '\0';
        }
    }
}

static void parse_msgbuf(const char *buf, size_t len, const struct fg_state_response *state,
                         struct parsed_log *pl)
{
    memset(pl, 0, sizeof(*pl));
    const char *cur = buf;
    const char *end = buf + len;
    while (cur < end && *cur) {
        const char *nl = memchr(cur, '\n', (size_t)(end - cur));
        size_t line_len = nl ? (size_t)(nl - cur) : strlen(cur);
        if (line_len > 0)
            parse_line(cur, line_len, state, pl);
        if (!nl)
            break;
        cur = nl + 1;
    }
}

static int scene_contains(const char *scene, const char *needle)
{
    return scene && scene[0] && strstr(scene, needle) != NULL;
}

static void classify(struct fg_state_response *out, const struct parsed_log *pl,
                     const struct activity *act)
{
    out->game_appid = pl->game_appid;
    out->controller_focus = pl->controller_focus;
    zcopy(out->focus_to, sizeof(out->focus_to), pl->focus_to);
    zcopy(out->lifecycle, sizeof(out->lifecycle), pl->lifecycle);
    zcopy(out->last_line, sizeof(out->last_line), pl->last_line);

    if (out->pid == 0) {
        out->classification = FG_STATE_CLASS_NOT_LOADED;
        out->confidence = 2;
        zcopy(out->reason, sizeof(out->reason), "no eboot.bin process is loaded");
        return;
    }

    if (pl->saw_game_video && pl->saw_controller && pl->game_appid != 0
        && pl->controller_focus == pl->game_appid) {
        out->classification = FG_STATE_CLASS_ACTIVE_RUNNING;
        out->confidence = 2;
        snprintf(out->reason, sizeof(out->reason),
                 "controller focus 0x%08x matches game appId 0x%08x for pid %u",
                 pl->controller_focus, pl->game_appid, out->pid);
        return;
    }

    if (pl->saw_controller && pl->controller_focus == 0x7) {
        out->classification = FG_STATE_CLASS_SUSPENDED_OR_HOME;
        out->confidence = pl->saw_game_video ? 2 : 1;
        snprintf(out->reason, sizeof(out->reason),
                 "controller focus is Shell/Home 0x00000007 while title %s remains loaded",
                 out->titleid[0] ? out->titleid : "<unknown>");
        return;
    }

    /*
     * CPU-runtime signal. Decisive on firmwares where the Shell/LNC prints
     * above never reach kern.msgbuf: a foreground title keeps accruing CPU
     * time, a backgrounded/suspended one is frozen with all threads stopped.
     */
    if (act && act->have && act->elapsed_us > 0) {
        int stopped = (act->stat_b == SSTOP);
        if (act->cpu_delta_us >= FG_ACTIVITY_CPU_MIN_US && !stopped) {
            out->classification = FG_STATE_CLASS_ACTIVE_RUNNING;
            out->confidence = 2;
            snprintf(out->reason, sizeof(out->reason),
                     "title %s accrued %llu us CPU over %llu us (foreground/running)",
                     out->titleid[0] ? out->titleid : "<unknown>",
                     (unsigned long long)act->cpu_delta_us,
                     (unsigned long long)act->elapsed_us);
            return;
        }
        if (act->cpu_delta_us < FG_ACTIVITY_CPU_MIN_US || stopped) {
            out->classification = FG_STATE_CLASS_SUSPENDED_OR_HOME;
            out->confidence = 2;
            snprintf(out->reason, sizeof(out->reason),
                     "title %s accrued only %llu us CPU over %llu us%s (suspended/backgrounded)",
                     out->titleid[0] ? out->titleid : "<unknown>",
                     (unsigned long long)act->cpu_delta_us,
                     (unsigned long long)act->elapsed_us,
                     stopped ? ", process stopped" : "");
            return;
        }
    }

    if (scene_contains(pl->focus_to, "NPXS40002") || scene_contains(pl->focus_to, "NPXS40003")
        || scene_contains(pl->focus_to, "ReactModalScene") || scene_contains(pl->focus_to, "FocusCapture")) {
        out->classification = FG_STATE_CLASS_SUSPENDED_OR_HOME;
        out->confidence = 1;
        snprintf(out->reason, sizeof(out->reason),
                 "latest ShellUI focus scene is %s while a title is loaded", pl->focus_to);
        return;
    }

    if (scene_contains(pl->focus_to, "AppScreen") || scene_contains(pl->focus_to, "ApplicationScreenScene")) {
        out->classification = FG_STATE_CLASS_ACTIVE_RUNNING;
        out->confidence = 1;
        snprintf(out->reason, sizeof(out->reason),
                 "latest ShellUI focus scene is %s", pl->focus_to);
        return;
    }

    out->classification = FG_STATE_CLASS_LOADED_UNKNOWN;
    out->confidence = 0;
    zcopy(out->reason, sizeof(out->reason),
          "title loaded but neither CPU-runtime sampling nor msgbuf gave decisive evidence");
}

int fg_state_query(struct fg_state_response *out)
{
    char *msg = NULL;
    size_t msg_len = 0;
    struct parsed_log pl;
    struct activity act;
    uint64_t runtime_a = 0, t_a_us = 0;
    int eboot_rc;

    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    out->version = FG_STATE_VERSION;
    out->classification = FG_STATE_CLASS_UNKNOWN;
    out->proc_state = -1;
    out->fw_version = kernel_get_fw_version();

    eboot_rc = find_eboot(out);
    if (eboot_rc < 0) {
        out->classification = FG_STATE_CLASS_UNKNOWN;
        out->confidence = 0;
        zcopy(out->reason, sizeof(out->reason), "sysctl KERN_PROC failed");
        return eboot_rc;
    }

    /* First CPU-time sample, taken as close as possible to the proc scan. */
    runtime_a = out->runtime_us;
    t_a_us = monotonic_us();

    /* Resolve the human-readable title name from the console (no external
     * lookup). Reads a file, which also usefully widens the sampling window. */
    if (out->pid != 0)
        read_title_name(out->titleid, out->titlename, sizeof(out->titlename));

    out->msgbuf_rc = read_msgbuf(&msg, &msg_len);
    out->msgbuf_size = (uint32_t)(msg_len > 0xffffffffu ? 0xffffffffu : msg_len);
    if (out->msgbuf_rc == 0 && msg) {
        out->msgbuf_scanned = out->msgbuf_size;
        parse_msgbuf(msg, msg_len, out, &pl);
        free(msg);
    } else {
        memset(&pl, 0, sizeof(pl));
    }

    /* Second sample closes the window (only when a title is actually loaded). */
    memset(&act, 0, sizeof(act));
    act.stat_b = -1;
    if (out->pid != 0)
        sample_activity((int)out->pid, runtime_a, t_a_us, &act);

    classify(out, &pl, &act);
    return 0;
}

const char *fg_state_class_name(uint32_t classification)
{
    switch (classification) {
    case FG_STATE_CLASS_NOT_LOADED:
        return "not_loaded";
    case FG_STATE_CLASS_LOADED_UNKNOWN:
        return "loaded_unknown";
    case FG_STATE_CLASS_ACTIVE_RUNNING:
        return "active_running";
    case FG_STATE_CLASS_SUSPENDED_OR_HOME:
        return "suspended_or_home";
    default:
        return "unknown";
    }
}
