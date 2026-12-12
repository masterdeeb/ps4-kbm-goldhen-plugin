/*
 * PS4 KBM Auto-Switcher GoldHEN Plugin (PS4 11.02 / OpenOrbis)
 * Loaded in SceShellUI (NPXS20001) so it stays active when games launch AND exit.
 *
 * - Game active (<TITLE_ID>): copies /data/kbm/profiles/<TITLE_ID>.ini -> /data/kbm/config.ini
 * - PS4 Home Screen (NPXS20001): copies /data/kbm/aaa/config.ini -> /data/kbm/config.ini
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <orbis/libkernel.h>
#include <orbis/SystemService.h>
#include <Common.h>

#define TARGET_CONFIG_PATH    "/data/kbm/config.ini"
#define BACKUP_CONFIG_PATH    "/data/kbm/config.ini.bak"
#define PROFILES_DIR          "/data/kbm/profiles"
#define HOME_CONFIG_PATH      "/data/kbm/aaa/config.ini"
#define HOME_CONFIG_ALT_PATH  "/data/kbm/aaa/config"
#define HOME_STATE_ID         "NPXS20001"
#define POLL_INTERVAL_US      (2000000)
#define ENABLE_BACKUP         (1)
#define ENABLE_NOTIFICATIONS  (1)

typedef int (*sceLncUtilGetAppTitleId_t)(int app_id, char *title_id);

static volatile int g_running = 1;
static pthread_t g_watcher_thread;
static char g_last_state[16] = {0};
static int32_t g_sys_service_handle = -1;
static sceLncUtilGetAppTitleId_t g_get_app_title_id = NULL;

static void send_ps4_notify(const char *message) {
#if ENABLE_NOTIFICATIONS
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof(req));
    req.type = 0;
    req.unk3 = 0;
    req.useIconImageUri = 1;
    req.targetId = -1;
    snprintf(req.iconUri, sizeof(req.iconUri), "cxml://psnotification/tex_icon_system");
    snprintf(req.message, sizeof(req.message), "%s", message);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
#else
    (void)message;
#endif
}

static int file_exists(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        close(fd);
        return 1;
    }
    return 0;
}

static int copy_file(const char *src, const char *dst) {
    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0) return -1;

    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out_fd < 0) {
        close(in_fd);
        return -2;
    }

    char buf[4096];
    ssize_t n;
    while ((n = read(in_fd, buf, sizeof(buf))) > 0) {
        ssize_t written = 0;
        while (written < n) {
            ssize_t w = write(out_fd, buf + written, (size_t)(n - written));
            if (w <= 0) {
                close(in_fd);
                close(out_fd);
                return -3;
            }
            written += w;
        }
    }

    close(in_fd);
    close(out_fd);
    return (n < 0) ? -4 : 0;
}

static void maybe_backup_original(void) {
#if ENABLE_BACKUP
    if (file_exists(TARGET_CONFIG_PATH) && !file_exists(BACKUP_CONFIG_PATH)) {
        copy_file(TARGET_CONFIG_PATH, BACKUP_CONFIG_PATH);
    }
#endif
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

static void resolve_lnc_symbol(void) {
    if (g_get_app_title_id != NULL) return;
    g_sys_service_handle = sceKernelLoadStartModule(
        "/system/common/lib/libSceSystemService.sprx", 0, NULL, 0, NULL, NULL
    );
    if (g_sys_service_handle >= 0) {
        void *sym = NULL;
        if (sceKernelDlsym(g_sys_service_handle, "sceLncUtilGetAppTitleId", &sym) == 0 && sym != NULL) {
            g_get_app_title_id = (sceLncUtilGetAppTitleId_t)sym;
        }
    }
}

static void apply_profile_for_title(const char *title_id) {
    char profile_path[256];
    snprintf(profile_path, sizeof(profile_path), "%s/%s.ini", PROFILES_DIR, title_id);

    if (!file_exists(profile_path)) {
        return;
    }

    maybe_backup_original();

    if (copy_file(profile_path, TARGET_CONFIG_PATH) == 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "KBM Switched: %s.ini", title_id);
        send_ps4_notify(msg);
    }
}

static void apply_home_profile(void) {
    const char *src = NULL;
    if (file_exists(HOME_CONFIG_PATH)) {
        src = HOME_CONFIG_PATH;
    } else if (file_exists(HOME_CONFIG_ALT_PATH)) {
        src = HOME_CONFIG_ALT_PATH;
    }

    if (src == NULL) {
        return;
    }

    maybe_backup_original();

    if (copy_file(src, TARGET_CONFIG_PATH) == 0) {
        send_ps4_notify("KBM Switched: PS4 Home (aaa)");
    }
}

static void *watcher_loop(void *arg) {
    (void)arg;
    char current_tid[16] = {0};

    resolve_lnc_symbol();

    while (g_running) {
        if (g_get_app_title_id == NULL) {
            resolve_lnc_symbol();
        }

        int app_id = sceSystemServiceGetAppIdOfBigApp();
        if (app_id > 0 && g_get_app_title_id != NULL) {
            memset(current_tid, 0, sizeof(current_tid));
            if (g_get_app_title_id(app_id, current_tid) == 0) {
                current_tid[9] = '\0';
                if (is_valid_game_title_id(current_tid) &&
                    strcmp(current_tid, g_last_state) != 0) {
                    strncpy(g_last_state, current_tid, sizeof(g_last_state) - 1);
                    g_last_state[sizeof(g_last_state) - 1] = '\0';
                    apply_profile_for_title(current_tid);
                }
            }
        } else if (app_id <= 0) {
            if (strcmp(HOME_STATE_ID, g_last_state) != 0) {
                strncpy(g_last_state, HOME_STATE_ID, sizeof(g_last_state) - 1);
                g_last_state[sizeof(g_last_state) - 1] = '\0';
                apply_home_profile();
            }
        }

        usleep(POLL_INTERVAL_US);
    }
    return NULL;
}

__attribute__((visibility("default")))
int32_t module_start(size_t argc, const void *args) {
    (void)argc;
    (void)args;
    g_running = 1;
    pthread_create(&g_watcher_thread, NULL, watcher_loop, NULL);
    send_ps4_notify("KBM Auto-Switcher Active");
    return 0;
}

__attribute__((visibility("default")))
int32_t module_stop(size_t argc, const void *args) {
    (void)argc;
    (void)args;
    g_running = 0;
    pthread_join(g_watcher_thread, NULL);
    return 0;
}
