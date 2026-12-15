/*
 * PS4 KBM Auto-Switcher GoldHEN Plugin (PS4 11.02 / OpenOrbis)
 * Loaded in SceShellUI (NPXS20001) so it stays active across all games and Home Screen.
 *
 * Features:
 * 1. First launch of any game (<TITLE_ID>): creates /data/kbm/profiles/<TITLE_ID>.ini
 *    from /data/kbm/aaa/config.ini (without overwriting active /data/kbm/config.ini).
 * 2. Press F10 (both when KBM-PS4 is ON via UDP 47831 and when OFF via libSceKeyboard)
 *    to open the game-profiles menu showing real game names.
 * 3. Selecting a game saves any edits from /data/kbm/config.ini back to the previous
 *    game's .ini before loading the newly chosen game's .ini.
 * 4. Opening the PS4 Home Screen saves the active game profile and loads
 *    /data/kbm/aaa/config.ini; returning to that game restores its profile.
 */

#include <Common.h>
#include <stdbool.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/Keyboard.h>
#include <orbis/Net.h>

#define TARGET_CONFIG_PATH    "/data/kbm/config.ini"
#define BACKUP_CONFIG_PATH    "/data/kbm/config.ini.bak"
#define PROFILES_DIR          "/data/kbm/profiles"
#define NAMES_CACHE_PATH      "/data/kbm/profiles/_names.ini"
#define HOME_CONFIG_PATH      "/data/kbm/aaa/config.ini"
#define HOME_CONFIG_ALT_PATH  "/data/kbm/aaa/config"
#define KBM_STATUS_PATH       "/data/kbm/status"
#define KBM_COMMAND_PATH      "/data/kbm/command"
#define KBM_APP_TITLE_ID      "KBMP00001"

#define KBM_TESTER_PORT       47831
#define KBM_TESTER_MAGIC      0x544d424bu

#define POLL_TICK_MS          40
#define APP_CHECK_INTERVAL_MS (2000)
#define MENU_PAGE_SIZE        5
#define MAX_MENU_ITEMS        64
#define MENU_TIMEOUT_MS       12000
#define MENU_NAV_COOLDOWN_MS  450
#define ENABLE_BACKUP         (1)
#define ENABLE_NOTIFICATIONS  (1)

/* USB HID usage codes (shared by KBM-PS4 UDP tester and OrbisKeyboardData) */
#define HID_KEY_ENTER         0x28
#define HID_KEY_ESC           0x29
#define HID_KEY_1             0x1e
#define HID_KEY_9             0x26
#define HID_KEY_F10           0x43
#define HID_KEY_RIGHT         0x4f
#define HID_KEY_LEFT          0x50
#define HID_KEY_DOWN          0x51
#define HID_KEY_UP            0x52
#define HID_KEY_KP_ENTER      0x58
#define HID_KEY_KP_1          0x59
#define HID_KEY_KP_9          0x61

#ifndef ORBIS_NET_SOL_SOCKET
#define ORBIS_NET_SOL_SOCKET    0xffff
#endif
#ifndef ORBIS_NET_SO_REUSEADDR
#define ORBIS_NET_SO_REUSEADDR  0x0004
#endif
#ifndef ORBIS_NET_SO_REUSEPORT
#define ORBIS_NET_SO_REUSEPORT  0x0200
#endif
#ifndef ORBIS_NET_SO_NBIO
#define ORBIS_NET_SO_NBIO       0x1200
#endif
#ifndef ORBIS_NET_MSG_DONTWAIT
#define ORBIS_NET_MSG_DONTWAIT  0x80
#endif

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint8_t  keys[32];
    uint32_t mouse;
    uint8_t  wheelUp, wheelDown, capturing, touch;
    uint32_t buttons;
    uint8_t  lx, ly, rx, ry, l2, r2, reserved[2];
    int32_t  mx, my;
} KbmTesterPacket;

typedef struct {
    uint8_t  sin_len;
    uint8_t  sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    char     sin_zero[8];
} KbmSockAddrIn;

typedef struct {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t  d_type;
    uint8_t  d_namlen;
    char     d_name[256];
} KbmKernelDirent;

typedef struct {
    char id[16];
    char name[64];
    int  is_home;
} MenuProfileItem;

typedef enum {
    LOADED_NONE = 0,
    LOADED_HOME = 1,
    LOADED_PROFILE = 2
} LoadedMode;

typedef int (*sceLncUtilGetAppTitleId_t)(int app_id, char *title_id);
typedef int (*sceSystemServiceIsShellUiFg_t)(void);
typedef int32_t (*sceUserServiceGetUser_t)(int32_t *user_id);
typedef int32_t (*sceKeyboardInit_t)(void);
typedef int32_t (*sceKeyboardOpen_t)(int32_t user_id, int32_t type, int32_t index, void *param);
typedef int32_t (*sceKeyboardReadState_t)(int32_t handle, OrbisKeyboardData *data);
typedef int32_t (*sceKeyboardClose_t)(int32_t handle);
typedef int32_t (*sceNetInit_t)(void);
typedef OrbisNetId (*sceNetSocket_t)(const char *name, int32_t family, int32_t type, int proto);
typedef int32_t (*sceNetSetsockopt_t)(OrbisNetId s, int32_t level, int32_t optname, const void *optval, OrbisNetSocklen_t optlen);
typedef int32_t (*sceNetBind_t)(OrbisNetId s, const OrbisNetSockaddr *addr, OrbisNetSocklen_t addrlen);
typedef int32_t (*sceNetRecvfrom_t)(OrbisNetId s, void *buf, size_t len, int32_t flags, OrbisNetSockaddr *from, OrbisNetSocklen_t *fromlen);
typedef int32_t (*sceNetSocketClose_t)(OrbisNetId s);

static volatile int g_running = 1;
static OrbisPthread g_watcher_thread;

/* Dynamic system symbols */
static sceLncUtilGetAppTitleId_t    g_get_app_title_id = NULL;
static sceSystemServiceIsShellUiFg_t g_is_shell_fg = NULL;
static sceUserServiceGetUser_t       g_user_get_fg = NULL;
static sceUserServiceGetUser_t       g_user_get_init = NULL;
static sceKeyboardInit_t             g_kb_init = NULL;
static sceKeyboardOpen_t             g_kb_open = NULL;
static sceKeyboardReadState_t        g_kb_read = NULL;
static sceKeyboardClose_t            g_kb_close = NULL;
static sceNetInit_t                  g_net_init = NULL;
static sceNetSocket_t                g_net_socket = NULL;
static sceNetSetsockopt_t            g_net_setsockopt = NULL;
static sceNetBind_t                  g_net_bind = NULL;
static sceNetRecvfrom_t              g_net_recvfrom = NULL;
static sceNetSocketClose_t           g_net_close = NULL;

/* Input handles */
static int32_t    g_kb_handle = -1;
static int        g_kb_inited = 0;
static OrbisNetId g_udp_sock = -1;
static uint8_t    g_keys_now[256];
static uint8_t    g_keys_prev[256];

/* Active profile & Home/Resume state */
static LoadedMode g_loaded_mode = LOADED_NONE;
static char       g_active_profile[16] = {0};
static int        g_resume_app_id = 0;
static char       g_resume_profile[16] = {0};
static int        g_was_home = -1;
static int        g_last_game_app_id = 0;
static char       g_last_created_tid[16] = {0};

/* F10 menu state */
static MenuProfileItem g_menu_items[MAX_MENU_ITEMS];
static int  g_menu_count = 0;
static int  g_menu_open = 0;
static int  g_menu_cursor = 0;
static int  g_menu_dirty = 0;
static int  g_menu_idle_ms = 0;
static int  g_menu_cooldown_ms = 0;

static uint16_t kbm_htons(uint16_t v) {
    return (uint16_t)((v >> 8) | ((v & 0xffu) << 8));
}

static uint32_t kbm_htonl(uint32_t v) {
    return ((v & 0x000000ffu) << 24) |
           ((v & 0x0000ff00u) << 8)  |
           ((v & 0x00ff0000u) >> 8)  |
           ((v & 0xff000000u) >> 24);
}

static void send_raw_popup(const char *message) {
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = NotificationRequest;
    req.unk3 = 0;
    req.useIconImageUri = 1;
    req.targetId = -1;
    snprintf(req.iconUri, sizeof(req.iconUri), "cxml://psnotification/tex_icon_system");
    snprintf(req.message, sizeof(req.message), "%s", message);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static void send_ps4_notify(const char *message) {
#if ENABLE_NOTIFICATIONS
    send_raw_popup(message);
#else
    (void)message;
#endif
}

static int file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (fp != NULL) {
        fclose(fp);
        return 1;
    }
    return 0;
}

static int copy_file(const char *src, const char *dst) {
    FILE *in_fp = fopen(src, "rb");
    if (in_fp == NULL) return -1;

    FILE *out_fp = fopen(dst, "wb");
    if (out_fp == NULL) {
        fclose(in_fp);
        return -2;
    }

    char buf[4096];
    size_t n;
    int err = 0;
    while ((n = fread(buf, 1, sizeof(buf), in_fp)) > 0) {
        if (fwrite(buf, 1, n, out_fp) != n) {
            err = -3;
            break;
        }
    }

    if (ferror(in_fp)) {
        err = -4;
    }

    fclose(in_fp);
    fclose(out_fp);
    return err;
}

static const char *resolve_home_source_path(void) {
    if (file_exists(HOME_CONFIG_PATH)) return HOME_CONFIG_PATH;
    if (file_exists(HOME_CONFIG_ALT_PATH)) return HOME_CONFIG_ALT_PATH;
    return NULL;
}

static void maybe_backup_original(void) {
#if ENABLE_BACKUP
    if (file_exists(TARGET_CONFIG_PATH) && !file_exists(BACKUP_CONFIG_PATH)) {
        copy_file(TARGET_CONFIG_PATH, BACKUP_CONFIG_PATH);
    }
#endif
}

static void save_active_profile_if_needed(void) {
    if (g_loaded_mode == LOADED_PROFILE && g_active_profile[0] != '\0' && file_exists(TARGET_CONFIG_PATH)) {
        char dst[256];
        snprintf(dst, sizeof(dst), "%s/%s.ini", PROFILES_DIR, g_active_profile);
        copy_file(TARGET_CONFIG_PATH, dst);
    }
}

static int is_valid_game_title_id(const char *tid) {
    if (!tid || strlen(tid) < 9) return 0;
    for (int i = 0; i < 4; i++) {
        if (tid[i] < 'A' || tid[i] > 'Z') return 0;
    }
    for (int i = 4; i < 9; i++) {
        if (tid[i] < '0' || tid[i] > '9') return 0;
    }
    return 1;
}

static void sanitize_title_text(char *s) {
    size_t len = strlen(s);
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == '=') {
            s[i] = ' ';
        } else if (ch < 0x20) {
            s[i] = ' ';
        }
    }
    while (len > 0 && s[len - 1] == ' ') {
        s[--len] = '\0';
    }
}

static int read_title_from_sfo_path(const char *sfo_path, char *out, size_t out_sz) {
    FILE *fp = fopen(sfo_path, "rb");
    if (!fp) return 0;

    uint8_t buf[8192];
    size_t n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);

    if (n < 20) return 0;

    uint32_t magic = 0, key_tbl = 0, data_tbl = 0, count = 0;
    memcpy(&magic, buf + 0, 4);
    memcpy(&key_tbl, buf + 8, 4);
    memcpy(&data_tbl, buf + 12, 4);
    memcpy(&count, buf + 16, 4);

    if (magic != 0x46535000u || key_tbl >= n || data_tbl > n || count == 0 || count > 256) {
        return 0;
    }
    if ((size_t)20 + (size_t)count * 16 > n) {
        return 0;
    }

    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *ent = buf + 20 + i * 16;
        uint16_t k_off = 0;
        uint32_t d_len = 0, d_off = 0;
        memcpy(&k_off, ent + 0, 2);
        memcpy(&d_len, ent + 4, 4);
        memcpy(&d_off, ent + 12, 4);

        size_t k_pos = (size_t)key_tbl + k_off;
        if (k_pos >= n) continue;

        size_t k_max = n - k_pos;
        const char *key = (const char *)(buf + k_pos);
        if (k_max >= 6 && strncmp(key, "TITLE", 5) == 0 && key[5] == '\0') {
            size_t d_pos = (size_t)data_tbl + d_off;
            if (d_pos >= n || d_len == 0) return 0;

            size_t copy_len = d_len;
            if (copy_len > n - d_pos) copy_len = n - d_pos;
            if (copy_len >= out_sz) copy_len = out_sz - 1;

            memcpy(out, buf + d_pos, copy_len);
            out[copy_len] = '\0';
            sanitize_title_text(out);
            return out[0] != '\0';
        }
    }
    return 0;
}

static int read_game_title_from_sfo(const char *tid, char *out, size_t out_sz) {
    char p[256];
    snprintf(p, sizeof(p), "/user/appmeta/%s/param.sfo", tid);
    if (read_title_from_sfo_path(p, out, out_sz)) return 1;

    snprintf(p, sizeof(p), "/system_data/priv/appmeta/%s/param.sfo", tid);
    if (read_title_from_sfo_path(p, out, out_sz)) return 1;

    return 0;
}

static int load_name_from_cache(const char *tid, char *out, size_t out_sz) {
    FILE *fp = fopen(NAMES_CACHE_PATH, "rb");
    if (!fp) return 0;

    char line[160];
    size_t tid_len = strlen(tid);
    int found = 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, tid, tid_len) == 0 && line[tid_len] == '=') {
            const char *val = line + tid_len + 1;
            snprintf(out, out_sz, "%s", val);
            sanitize_title_text(out);
            if (out[0] != '\0') {
                found = 1;
                break;
            }
        }
    }
    fclose(fp);
    return found;
}

static void cache_game_name(const char *tid, const char *name) {
    if (!name || name[0] == '\0' || strcmp(name, tid) == 0) return;

    char existing[64];
    if (load_name_from_cache(tid, existing, sizeof(existing))) return;

    FILE *fp = fopen(NAMES_CACHE_PATH, "ab");
    if (!fp) return;
    fprintf(fp, "%s=%s\n", tid, name);
    fclose(fp);
}

static void resolve_game_name(const char *tid, char *out, size_t out_sz) {
    if (load_name_from_cache(tid, out, out_sz)) return;
    if (read_game_title_from_sfo(tid, out, out_sz)) {
        cache_game_name(tid, out);
        return;
    }
    snprintf(out, out_sz, "%s", tid);
}

static int ci_strcmp(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return (int)ca - (int)cb;
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void scan_menu_profiles(void) {
    g_menu_count = 0;

    int32_t fd = sceKernelOpen(PROFILES_DIR, 0, 0);
    if (fd >= 0) {
        char buf[4096];
        int nread;
        while ((nread = sceKernelGetdents(fd, buf, sizeof(buf))) > 0 && g_menu_count < MAX_MENU_ITEMS - 1) {
            int pos = 0;
            while (pos + 8 <= nread) {
                KbmKernelDirent *d = (KbmKernelDirent *)(buf + pos);
                if (d->d_reclen < 8 || pos + (int)d->d_reclen > nread) break;

                const char *fn = d->d_name;
                size_t len = strlen(fn);
                if (d->d_fileno != 0 && fn[0] != '.' && fn[0] != '_' && len > 4 && strcmp(fn + len - 4, ".ini") == 0) {
                    size_t stem_len = len - 4;
                    if (stem_len < sizeof(g_menu_items[0].id)) {
                        MenuProfileItem *it = &g_menu_items[g_menu_count];
                        memset(it, 0, sizeof(*it));
                        memcpy(it->id, fn, stem_len);
                        it->id[stem_len] = '\0';
                        it->is_home = 0;
                        resolve_game_name(it->id, it->name, sizeof(it->name));
                        g_menu_count++;
                        if (g_menu_count >= MAX_MENU_ITEMS - 1) break;
                    }
                }
                pos += (int)d->d_reclen;
            }
        }
        sceKernelClose(fd);
    }

    for (int i = 0; i < g_menu_count - 1; i++) {
        for (int j = i + 1; j < g_menu_count; j++) {
            if (ci_strcmp(g_menu_items[i].name, g_menu_items[j].name) > 0) {
                MenuProfileItem tmp = g_menu_items[i];
                g_menu_items[i] = g_menu_items[j];
                g_menu_items[j] = tmp;
            }
        }
    }

    if (g_menu_count < MAX_MENU_ITEMS) {
        MenuProfileItem *home = &g_menu_items[g_menu_count++];
        memset(home, 0, sizeof(*home));
        snprintf(home->id, sizeof(home->id), "HOME");
        snprintf(home->name, sizeof(home->name), "PS4 Home (aaa)");
        home->is_home = 1;
    }
}

static void render_menu_popup(void) {
    if (g_menu_count <= 0) {
        send_raw_popup("KBM Profiles (F10)\nNo profiles found in " PROFILES_DIR);
        return;
    }

    if (g_menu_cursor < 0) g_menu_cursor = 0;
    if (g_menu_cursor >= g_menu_count) g_menu_cursor = g_menu_count - 1;

    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
    int page = g_menu_cursor / MENU_PAGE_SIZE;
    int start = page * MENU_PAGE_SIZE;
    int end = start + MENU_PAGE_SIZE;
    if (end > g_menu_count) end = g_menu_count;

    char msg[1000];
    int pos = snprintf(msg, sizeof(msg), "KBM Profiles [%d/%d]\n", page + 1, total_pages);

    for (int i = start; i < end && pos < (int)sizeof(msg) - 120; i++) {
        int slot = (i - start) + 1;
        int is_cur = (i == g_menu_cursor);
        int is_active = 0;
        if (g_menu_items[i].is_home && g_loaded_mode == LOADED_HOME) {
            is_active = 1;
        } else if (!g_menu_items[i].is_home && g_loaded_mode == LOADED_PROFILE &&
                   strcmp(g_menu_items[i].id, g_active_profile) == 0) {
            is_active = 1;
        }

        if (g_menu_items[i].is_home) {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %s\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].name);
        } else if (strcmp(g_menu_items[i].name, g_menu_items[i].id) == 0) {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %s\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].id);
        } else {
            pos += snprintf(msg + pos, sizeof(msg) - (size_t)pos, "%s[%d] %s %.26s (%s)\n",
                            is_cur ? "> " : "  ", slot, is_active ? "*" : " ",
                            g_menu_items[i].name, g_menu_items[i].id);
        }
    }

    snprintf(msg + pos, sizeof(msg) - (size_t)pos, "1-%d: Pick | F10: Page | Esc: Close", end - start);
    send_raw_popup(msg);
}

static void apply_menu_selection(int idx, int in_game_now, int current_app_id) {
    if (idx < 0 || idx >= g_menu_count) return;
    const MenuProfileItem *item = &g_menu_items[idx];

    if (item->is_home) {
        const char *home_src = resolve_home_source_path();
        if (!home_src) {
            send_raw_popup("Missing Home config in " HOME_CONFIG_PATH);
            return;
        }
        save_active_profile_if_needed();
        maybe_backup_original();
        if (copy_file(home_src, TARGET_CONFIG_PATH) == 0) {
            g_loaded_mode = LOADED_HOME;
            g_active_profile[0] = '\0';
            if (in_game_now) {
                g_resume_profile[0] = '\0';
            }
            send_raw_popup("KBM Selected: PS4 Home (aaa)");
        }
        return;
    }

    char src_path[256];
    snprintf(src_path, sizeof(src_path), "%s/%s.ini", PROFILES_DIR, item->id);
    if (!file_exists(src_path)) {
        send_raw_popup("Profile file missing");
        return;
    }

    if (g_loaded_mode != LOADED_PROFILE || strcmp(g_active_profile, item->id) != 0) {
        save_active_profile_if_needed();
    }

    maybe_backup_original();
    if (copy_file(src_path, TARGET_CONFIG_PATH) == 0) {
        g_loaded_mode = LOADED_PROFILE;
        snprintf(g_active_profile, sizeof(g_active_profile), "%s", item->id);
        if (in_game_now && current_app_id > 0) {
            g_resume_app_id = current_app_id;
            snprintf(g_resume_profile, sizeof(g_resume_profile), "%s", item->id);
        }

        char msg[160];
        if (strcmp(item->name, item->id) == 0) {
            snprintf(msg, sizeof(msg), "KBM Selected: %s", item->id);
        } else {
            snprintf(msg, sizeof(msg), "KBM Selected: %.40s (%s)", item->name, item->id);
        }
        send_raw_popup(msg);
    }
}

static void resolve_system_symbols(void) {
    if (g_get_app_title_id == NULL) {
        int32_t sys_mod = (int32_t)sceKernelLoadStartModule(
            "/system/common/lib/libSceSystemService.sprx", 0, NULL, 0, NULL, NULL
        );
        if (sys_mod >= 0) {
            void *sym = NULL;
            if (sceKernelDlsym(sys_mod, "sceLncUtilGetAppTitleId", &sym) == 0 && sym) {
                g_get_app_title_id = (sceLncUtilGetAppTitleId_t)sym;
            }
            sym = NULL;
            if (sceKernelDlsym(sys_mod, "sceSystemServiceIsShellUiFgAndGameBgCpuMode", &sym) == 0 && sym) {
                g_is_shell_fg = (sceSystemServiceIsShellUiFg_t)sym;
            }
        }
    }

    if (g_user_get_init == NULL) {
        int32_t usr_mod = (int32_t)sceKernelLoadStartModule(
            "/system/common/lib/libSceUserService.sprx", 0, NULL, 0, NULL, NULL
        );
        if (usr_mod >= 0) {
            void *sym = NULL;
            if (sceKernelDlsym(usr_mod, "sceUserServiceGetForegroundUser", &sym) == 0 && sym) {
                g_user_get_fg = (sceUserServiceGetUser_t)sym;
            }
            sym = NULL;
            if (sceKernelDlsym(usr_mod, "sceUserServiceGetInitialUser", &sym) == 0 && sym) {
                g_user_get_init = (sceUserServiceGetUser_t)sym;
            }
        }
    }

    if (g_kb_read == NULL) {
        int32_t kb_mod = (int32_t)sceKernelLoadStartModule(
            "/system/common/lib/libSceKeyboard.sprx", 0, NULL, 0, NULL, NULL
        );
        if (kb_mod >= 0) {
            void *sym = NULL;
            if (sceKernelDlsym(kb_mod, "sceKeyboardInit", &sym) == 0 && sym) g_kb_init = (sceKeyboardInit_t)sym;
            sym = NULL;
            if (sceKernelDlsym(kb_mod, "sceKeyboardOpen", &sym) == 0 && sym) g_kb_open = (sceKeyboardOpen_t)sym;
            sym = NULL;
            if (sceKernelDlsym(kb_mod, "sceKeyboardReadState", &sym) == 0 && sym) g_kb_read = (sceKeyboardReadState_t)sym;
            sym = NULL;
            if (sceKernelDlsym(kb_mod, "sceKeyboardClose", &sym) == 0 && sym) g_kb_close = (sceKeyboardClose_t)sym;
        }
    }

    if (g_net_recvfrom == NULL) {
        int32_t net_mod = (int32_t)sceKernelLoadStartModule(
            "/system/common/lib/libSceNet.sprx", 0, NULL, 0, NULL, NULL
        );
        if (net_mod >= 0) {
            void *sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetInit", &sym) == 0 && sym) g_net_init = (sceNetInit_t)sym;
            sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetSocket", &sym) == 0 && sym) g_net_socket = (sceNetSocket_t)sym;
            sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetSetsockopt", &sym) == 0 && sym) g_net_setsockopt = (sceNetSetsockopt_t)sym;
            sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetBind", &sym) == 0 && sym) g_net_bind = (sceNetBind_t)sym;
            sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetRecvfrom", &sym) == 0 && sym) g_net_recvfrom = (sceNetRecvfrom_t)sym;
            sym = NULL;
            if (sceKernelDlsym(net_mod, "sceNetSocketClose", &sym) == 0 && sym) g_net_close = (sceNetSocketClose_t)sym;
        }
    }
}

static void close_udp_listener(void) {
    if (g_udp_sock >= 0 && g_net_close != NULL) {
        g_net_close(g_udp_sock);
    }
    g_udp_sock = -1;
}

static void close_keyboard_handle(void) {
    if (g_kb_handle >= 0 && g_kb_close != NULL) {
        g_kb_close(g_kb_handle);
    }
    g_kb_handle = -1;
}

static void ensure_udp_listener(void) {
    if (g_udp_sock >= 0) return;
    if (!g_net_socket || !g_net_bind || !g_net_recvfrom) return;
    if (g_net_init) g_net_init();

    OrbisNetId s = g_net_socket("kbm_menu_udp", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_DGRAM, 0);
    if (s < 0) return;

    int32_t one = 1;
    if (g_net_setsockopt) {
        g_net_setsockopt(s, ORBIS_NET_SOL_SOCKET, ORBIS_NET_SO_REUSEADDR, &one, sizeof(one));
        g_net_setsockopt(s, ORBIS_NET_SOL_SOCKET, ORBIS_NET_SO_REUSEPORT, &one, sizeof(one));
        g_net_setsockopt(s, ORBIS_NET_SOL_SOCKET, ORBIS_NET_SO_NBIO, &one, sizeof(one));
    }

    KbmSockAddrIn addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = (uint8_t)sizeof(addr);
    addr.sin_family = ORBIS_NET_AF_INET;
    addr.sin_port = kbm_htons(KBM_TESTER_PORT);
    addr.sin_addr = kbm_htonl(0x7f000001u);

    if (g_net_bind(s, (const OrbisNetSockaddr *)&addr, (OrbisNetSocklen_t)sizeof(addr)) != 0) {
        if (g_net_close) g_net_close(s);
        return;
    }

    g_udp_sock = s;
}

static void send_kbm_tester_heartbeat(void) {
    if (file_exists(KBM_COMMAND_PATH)) return;
    FILE *fp = fopen(KBM_COMMAND_PATH, "wb");
    if (fp != NULL) {
        fwrite("tester\n", 1, 7, fp);
        fclose(fp);
    }
}

static void ensure_keyboard_open(void) {
    if (g_kb_handle >= 0) return;
    if (!g_kb_open || !g_kb_read) return;

    if (!g_kb_inited && g_kb_init) {
        g_kb_init();
        g_kb_inited = 1;
    }

    int32_t uid = 0xff;
    if (g_user_get_fg && g_user_get_fg(&uid) != 0) {
        uid = 0xff;
    }
    if (uid == 0xff && g_user_get_init) {
        g_user_get_init(&uid);
    }

    int32_t h = g_kb_open(uid, 0, 0, NULL);
    if (h < 0 && uid != 0xff) {
        h = g_kb_open(0xff, 0, 0, NULL);
    }
    if (h >= 0) {
        g_kb_handle = h;
    }
}

static int poll_input_state(int kbm_app_fg, int *heartbeat_ms, int *kb_retry_ms) {
    memset(g_keys_now, 0, sizeof(g_keys_now));

    if (file_exists(KBM_STATUS_PATH)) {
        close_keyboard_handle();
        if (kbm_app_fg) {
            close_udp_listener();
            return 0;
        }

        ensure_udp_listener();
        *heartbeat_ms += POLL_TICK_MS;
        if (*heartbeat_ms >= 2000) {
            *heartbeat_ms = 0;
            send_kbm_tester_heartbeat();
        }

        if (g_udp_sock >= 0 && g_net_recvfrom != NULL) {
            KbmTesterPacket pkt;
            int got_pkt = 0;
            OrbisNetSockaddr from;
            OrbisNetSocklen_t flen = sizeof(from);

            while (g_net_recvfrom(g_udp_sock, &pkt, sizeof(pkt), ORBIS_NET_MSG_DONTWAIT, &from, &flen) == (int32_t)sizeof(pkt)) {
                if (pkt.magic == KBM_TESTER_MAGIC) {
                    got_pkt = 1;
                    for (int c = 4; c < 256; c++) {
                        if ((pkt.keys[c >> 3] >> (c & 7)) & 1u) {
                            g_keys_now[c] = 1;
                        }
                    }
                }
                flen = sizeof(from);
            }

            if (got_pkt) {
                return 1;
            }
        }
        return 0;
    }

    close_udp_listener();
    *kb_retry_ms += POLL_TICK_MS;
    if (g_kb_handle < 0 && *kb_retry_ms >= 2000) {
        *kb_retry_ms = 0;
        ensure_keyboard_open();
    }

    if (g_kb_handle >= 0 && g_kb_read != NULL) {
        OrbisKeyboardData kb;
        memset(&kb, 0, sizeof(kb));
        if (g_kb_read(g_kb_handle, &kb) == 0) {
            int count = kb.nkeys;
            if (count > 32) count = 32;
            for (int i = 0; i < count; i++) {
                uint16_t kc = kb.keycodes[i];
                if (kc > 0 && kc < 256) {
                    g_keys_now[kc] = 1;
                }
            }
            return 1;
        } else {
            close_keyboard_handle();
        }
    }
    return 0;
}

static int just_pressed(int hid_code) {
    if (hid_code < 0 || hid_code >= 256) return 0;
    return g_keys_now[hid_code] && !g_keys_prev[hid_code];
}

static void handle_first_launch_profile(const char *tid) {
    if (!is_valid_game_title_id(tid) || strcmp(tid, KBM_APP_TITLE_ID) == 0) return;

    char game_name[64];
    resolve_game_name(tid, game_name, sizeof(game_name));

    char profile_path[256];
    snprintf(profile_path, sizeof(profile_path), "%s/%s.ini", PROFILES_DIR, tid);

    if (!file_exists(profile_path)) {
        const char *home_src = resolve_home_source_path();
        if (home_src != NULL && copy_file(home_src, profile_path) == 0) {
            if (strcmp(g_last_created_tid, tid) != 0) {
                snprintf(g_last_created_tid, sizeof(g_last_created_tid), "%s", tid);
                char msg[160];
                if (strcmp(game_name, tid) == 0) {
                    snprintf(msg, sizeof(msg), "New KBM Profile: %s.ini", tid);
                } else {
                    snprintf(msg, sizeof(msg), "New KBM Profile: %.36s (%s)", game_name, tid);
                }
                send_ps4_notify(msg);
            }
        }
    }
}

static void enter_home_screen(int big_app_id) {
    if (g_loaded_mode == LOADED_PROFILE && g_active_profile[0] != '\0') {
        save_active_profile_if_needed();
        if (big_app_id > 0) {
            g_resume_app_id = big_app_id;
            snprintf(g_resume_profile, sizeof(g_resume_profile), "%s", g_active_profile);
        }
    }

    const char *home_src = resolve_home_source_path();
    if (home_src != NULL) {
        maybe_backup_original();
        if (copy_file(home_src, TARGET_CONFIG_PATH) == 0) {
            if (g_was_home != -1) {
                send_ps4_notify("KBM Switched: PS4 Home (aaa)");
            }
            g_loaded_mode = LOADED_HOME;
            g_active_profile[0] = '\0';
        }
    }
}

static void enter_game_screen(int big_app_id, const char *tid) {
    if (strcmp(tid, KBM_APP_TITLE_ID) == 0) return;

    handle_first_launch_profile(tid);

    if (big_app_id > 0 && big_app_id == g_resume_app_id && g_resume_profile[0] != '\0') {
        char resume_path[256];
        snprintf(resume_path, sizeof(resume_path), "%s/%s.ini", PROFILES_DIR, g_resume_profile);
        if (file_exists(resume_path)) {
            maybe_backup_original();
            if (copy_file(resume_path, TARGET_CONFIG_PATH) == 0) {
                g_loaded_mode = LOADED_PROFILE;
                snprintf(g_active_profile, sizeof(g_active_profile), "%s", g_resume_profile);

                char name[64];
                resolve_game_name(g_resume_profile, name, sizeof(name));
                char msg[160];
                if (strcmp(name, g_resume_profile) == 0) {
                    snprintf(msg, sizeof(msg), "KBM Restored: %s", g_resume_profile);
                } else {
                    snprintf(msg, sizeof(msg), "KBM Restored: %.36s (%s)", name, g_resume_profile);
                }
                send_ps4_notify(msg);
            }
        }
    } else {
        g_resume_app_id = 0;
        g_resume_profile[0] = '\0';
    }
}

static void *watcher_loop(void *arg) {
    (void)arg;

    sceKernelMkdir(PROFILES_DIR, 0777);
    resolve_system_symbols();

    int app_timer_ms = APP_CHECK_INTERVAL_MS;
    int heartbeat_ms = 2000;
    int kb_retry_ms = 2000;
    int current_app_id = 0;
    char current_tid[16] = {0};
    int is_home = 1;
    int kbm_app_fg = 0;

    while (g_running) {
        app_timer_ms += POLL_TICK_MS;
        if (app_timer_ms >= APP_CHECK_INTERVAL_MS) {
            app_timer_ms = 0;
            resolve_system_symbols();

            current_app_id = sceSystemServiceGetAppIdOfBigApp();
            memset(current_tid, 0, sizeof(current_tid));
            if (current_app_id > 0 && g_get_app_title_id != NULL) {
                if (g_get_app_title_id(current_app_id, current_tid) == 0) {
                    current_tid[9] = '\0';
                } else {
                    current_tid[0] = '\0';
                }
            }

            int shell_fg = (g_is_shell_fg != NULL && g_is_shell_fg() > 0) ? 1 : 0;
            is_home = (current_app_id <= 0 || shell_fg) ? 1 : 0;
            kbm_app_fg = (!is_home && strcmp(current_tid, KBM_APP_TITLE_ID) == 0) ? 1 : 0;

            if (current_app_id <= 0) {
                g_resume_app_id = 0;
                g_resume_profile[0] = '\0';
                g_last_game_app_id = 0;
            }

            if (is_home) {
                if (g_was_home != 1) {
                    enter_home_screen(g_last_game_app_id > 0 ? g_last_game_app_id : current_app_id);
                }
                g_was_home = 1;
            } else {
                if (current_app_id > 0 && strcmp(current_tid, KBM_APP_TITLE_ID) != 0) {
                    g_last_game_app_id = current_app_id;
                }
                if (g_was_home != 0) {
                    enter_game_screen(current_app_id, current_tid);
                } else if (is_valid_game_title_id(current_tid)) {
                    handle_first_launch_profile(current_tid);
                }
                g_was_home = 0;
            }
        }

        if (poll_input_state(kbm_app_fg, &heartbeat_ms, &kb_retry_ms)) {
            if (just_pressed(HID_KEY_F10)) {
                if (!g_menu_open) {
                    scan_menu_profiles();
                    g_menu_open = 1;
                    g_menu_cursor = 0;
                    for (int i = 0; i < g_menu_count; i++) {
                        if (g_loaded_mode == LOADED_PROFILE && !g_menu_items[i].is_home &&
                            strcmp(g_menu_items[i].id, g_active_profile) == 0) {
                            g_menu_cursor = i;
                            break;
                        }
                    }
                    g_menu_idle_ms = 0;
                    g_menu_cooldown_ms = 0;
                    g_menu_dirty = 0;
                    render_menu_popup();
                } else {
                    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
                    if (total_pages > 1) {
                        int page = (g_menu_cursor / MENU_PAGE_SIZE + 1) % total_pages;
                        g_menu_cursor = page * MENU_PAGE_SIZE;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 0;
                        render_menu_popup();
                    } else {
                        g_menu_open = 0;
                        send_raw_popup("KBM Menu Closed");
                    }
                }
            } else if (g_menu_open) {
                if (just_pressed(HID_KEY_ESC)) {
                    g_menu_open = 0;
                    g_menu_dirty = 0;
                    send_raw_popup("KBM Menu Closed");
                } else if (just_pressed(HID_KEY_ENTER) || just_pressed(HID_KEY_KP_ENTER)) {
                    int sel = g_menu_cursor;
                    g_menu_open = 0;
                    g_menu_dirty = 0;
                    apply_menu_selection(sel, !is_home, current_app_id);
                } else if (just_pressed(HID_KEY_DOWN)) {
                    if (g_menu_count > 0) {
                        g_menu_cursor = (g_menu_cursor + 1) % g_menu_count;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else if (just_pressed(HID_KEY_UP)) {
                    if (g_menu_count > 0) {
                        g_menu_cursor = (g_menu_cursor - 1 + g_menu_count) % g_menu_count;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else if (just_pressed(HID_KEY_RIGHT) || just_pressed(HID_KEY_LEFT)) {
                    int total_pages = (g_menu_count + MENU_PAGE_SIZE - 1) / MENU_PAGE_SIZE;
                    if (total_pages > 1) {
                        int page = g_menu_cursor / MENU_PAGE_SIZE;
                        page = just_pressed(HID_KEY_RIGHT)
                            ? (page + 1) % total_pages
                            : (page - 1 + total_pages) % total_pages;
                        g_menu_cursor = page * MENU_PAGE_SIZE;
                        g_menu_idle_ms = 0;
                        g_menu_dirty = 1;
                    }
                } else {
                    int picked_slot = -1;
                    for (int k = 0; k < MENU_PAGE_SIZE; k++) {
                        if (just_pressed(HID_KEY_1 + k) || just_pressed(HID_KEY_KP_1 + k)) {
                            picked_slot = k;
                            break;
                        }
                    }
                    if (picked_slot >= 0) {
                        int page = g_menu_cursor / MENU_PAGE_SIZE;
                        int idx = page * MENU_PAGE_SIZE + picked_slot;
                        if (idx < g_menu_count) {
                            g_menu_open = 0;
                            g_menu_dirty = 0;
                            apply_menu_selection(idx, !is_home, current_app_id);
                        }
                    }
                }
            }

            memcpy(g_keys_prev, g_keys_now, sizeof(g_keys_prev));
        }

        if (g_menu_open) {
            if (g_menu_cooldown_ms > 0) {
                g_menu_cooldown_ms -= POLL_TICK_MS;
                if (g_menu_cooldown_ms < 0) g_menu_cooldown_ms = 0;
            }
            if (g_menu_dirty && g_menu_cooldown_ms == 0) {
                g_menu_dirty = 0;
                g_menu_cooldown_ms = MENU_NAV_COOLDOWN_MS;
                render_menu_popup();
            }
            g_menu_idle_ms += POLL_TICK_MS;
            if (g_menu_idle_ms >= MENU_TIMEOUT_MS) {
                g_menu_open = 0;
                g_menu_dirty = 0;
            }
        }

        sceKernelUsleep(POLL_TICK_MS * 1000);
    }

    close_udp_listener();
    close_keyboard_handle();
    return NULL;
}

__attribute__((visibility("default")))
int module_start(size_t argc, const void *args) {
    (void)argc;
    (void)args;
    g_running = 1;
    if (scePthreadCreate(&g_watcher_thread, NULL, watcher_loop, NULL, "kbm_watcher") == 0) {
        scePthreadDetach(g_watcher_thread);
    }
    send_ps4_notify("KBM Auto-Switcher Active (Press F10)");
    return 0;
}

__attribute__((visibility("default")))
int module_stop(size_t argc, const void *args) {
    (void)argc;
    (void)args;
    save_active_profile_if_needed();
    g_running = 0;
    sceKernelUsleep(200000);
    return 0;
}
