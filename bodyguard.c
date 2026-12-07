#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <android/log.h>

#define LOG_TAG "NSBodyguard"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

typedef enum {
    BG_CMD_NONE = 0,
    BG_CMD_SPAWN,
    BG_CMD_FOLLOW,
    BG_CMD_ENTER_VEH,
    BG_CMD_WANDER_DRIVE,
    BG_CMD_STOP
} bg_cmd_t;

typedef struct {
    bg_cmd_t cmd;
    int count;
    int seat_index;
} bg_task_t;

typedef struct {
    pthread_mutex_t lock;
    volatile bg_cmd_t pending_cmd;
    int count;
    int seat_index;       /* -1 = driver, 0 = depan/samping, 1 = belakang/boncengan */
    uintptr_t libgtav_base;
    uintptr_t libshv_base;
    int active_guard_count;
    int escort_enabled;
    int auto_drive_enabled;
    uint64_t tick_counter;
} bg_state_t;

static bg_state_t g_bg = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .pending_cmd = BG_CMD_NONE,
    .count = 1,
    .seat_index = 1,
    .libgtav_base = 0,
    .libshv_base = 0,
    .active_guard_count = 0,
    .escort_enabled = 0,
    .auto_drive_enabled = 0,
    .tick_counter = 0
};

static uintptr_t find_module_base(const char *lib_name) {
    FILE *fp = fopen("/proc/self/maps", "r");
    if (!fp) return 0;

    char line[512];
    uintptr_t base = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, lib_name) != NULL) {
            unsigned long start = 0;
            if (sscanf(line, "%lx-", &start) == 1) {
                base = (uintptr_t)start;
                break;
            }
        }
    }
    fclose(fp);
    return base;
}

static void refresh_bases(void) {
    if (!g_bg.libgtav_base) {
        g_bg.libgtav_base = find_module_base("libgtav.so");
    }
    if (!g_bg.libshv_base) {
        g_bg.libshv_base = find_module_base("libshv.so");
    }
}

int bg_pop_task(bg_task_t *out_task) {
    if (!out_task) return 0;

    pthread_mutex_lock(&g_bg.lock);
    if (g_bg.pending_cmd == BG_CMD_NONE) {
        pthread_mutex_unlock(&g_bg.lock);
        return 0;
    }

    out_task->cmd = g_bg.pending_cmd;
    out_task->count = g_bg.count;
    out_task->seat_index = g_bg.seat_index;
    g_bg.pending_cmd = BG_CMD_NONE;
    pthread_mutex_unlock(&g_bg.lock);
    return 1;
}

void bg_on_game_tick(void) {
    g_bg.tick_counter++;
    if ((g_bg.tick_counter % 120) == 1) {
        refresh_bases();
    }

    bg_task_t task;
    if (!bg_pop_task(&task)) return;

    refresh_bases();
    switch (task.cmd) {
        case BG_CMD_SPAWN:
            g_bg.active_guard_count = task.count;
            g_bg.escort_enabled = 1;
            LOGI("[tick=%llu] SPAWN guards=%d seat=%d (gtav=0x%lx, shv=0x%lx)",
                 (unsigned long long)g_bg.tick_counter,
                 g_bg.active_guard_count, g_bg.seat_index,
                 (unsigned long)g_bg.libgtav_base, (unsigned long)g_bg.libshv_base);
            break;

        case BG_CMD_FOLLOW:
            g_bg.escort_enabled = !g_bg.escort_enabled;
            LOGI("[tick=%llu] FOLLOW=%d (guards=%d)",
                 (unsigned long long)g_bg.tick_counter,
                 g_bg.escort_enabled, g_bg.active_guard_count);
            break;

        case BG_CMD_ENTER_VEH:
            g_bg.seat_index = task.seat_index;
            LOGI("[tick=%llu] ENTER_VEH seat=%d (guards=%d)",
                 (unsigned long long)g_bg.tick_counter,
                 g_bg.seat_index, g_bg.active_guard_count);
            break;

        case BG_CMD_WANDER_DRIVE:
            g_bg.auto_drive_enabled = !g_bg.auto_drive_enabled;
            LOGI("[tick=%llu] WANDER_DRIVE=%d (guards=%d)",
                 (unsigned long long)g_bg.tick_counter,
                 g_bg.auto_drive_enabled, g_bg.active_guard_count);
            break;

        case BG_CMD_STOP:
            g_bg.active_guard_count = 0;
            g_bg.escort_enabled = 0;
            g_bg.auto_drive_enabled = 0;
            LOGI("[tick=%llu] STOP bodyguards",
                 (unsigned long long)g_bg.tick_counter);
            break;

        default:
            break;
    }
}

void bg_queue_command(const char *cmd_str) {
    if (!cmd_str) return;

    pthread_mutex_lock(&g_bg.lock);
    if (strncmp(cmd_str, "bgspawn", 7) == 0) {
        int n = 1;
        const char *sp = strchr(cmd_str, ' ');
        if (sp) {
            int parsed = atoi(sp + 1);
            if (parsed >= 1 && parsed <= 8) n = parsed;
        }
        g_bg.count = n;
        g_bg.pending_cmd = BG_CMD_SPAWN;
    } else if (strcmp(cmd_str, "bgfollow") == 0) {
        g_bg.pending_cmd = BG_CMD_FOLLOW;
    } else if (strncmp(cmd_str, "bgenter", 7) == 0) {
        int seat = 1;
        const char *sp = strchr(cmd_str, ' ');
        if (sp) seat = atoi(sp + 1);
        g_bg.seat_index = seat;
        g_bg.pending_cmd = BG_CMD_ENTER_VEH;
    } else if (strcmp(cmd_str, "bgdrive") == 0) {
        g_bg.pending_cmd = BG_CMD_WANDER_DRIVE;
    } else if (strcmp(cmd_str, "bgstop") == 0) {
        g_bg.pending_cmd = BG_CMD_STOP;
    } else {
        LOGW("Unknown bg command: %s", cmd_str);
    }
    pthread_mutex_unlock(&g_bg.lock);
}

int bg_get_guard_count(void) {
    pthread_mutex_lock(&g_bg.lock);
    int c = g_bg.active_guard_count;
    pthread_mutex_unlock(&g_bg.lock);
    return c;
}

__attribute__((constructor))
static void on_bg_lib_loaded(void) {
    refresh_bases();
    LOGI("libbodyguard.so loaded for NS (gtav=0x%lx, shv=0x%lx)",
         (unsigned long)g_bg.libgtav_base, (unsigned long)g_bg.libshv_base);
}
