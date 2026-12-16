/*
 * SPDX-FileCopyrightText: 2026 Treader contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * 中文：开机选字体。先看 TreaderOS 设置里选的（config.json 的 font："builtin" 是内置，否则卡上路径）；没选过，
 * 用 Treader 设置里选的 TF 卡字体（只读 Treader 的 NVS），再没有就用卡上 fonts/ 里排第一的 TTF；都没有或打不开就
 * 留在内置子集。卡上没有 fonts/ 就建一个，里面放一份说明。
 *
 * English: Font choice at boot. The one picked in TreaderOS's Settings comes first (font in config.json: "builtin"
 * or a card path); when none was ever picked, the TF-card font picked in Treader's settings (reading Treader's NVS
 * only), else the first TTF under fonts/ on the card; stay on the built-in subset when there is none or it fails to
 * open. A card without fonts/ gets one, with a short note inside.
 *
 * 冻结：只读 Treader 的 read_pico 命名空间，绝不写。
 * Frozen: read Treader's read_pico namespace only, never write it.
 */

#include "tos_fonts.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "nvs.h"
#include "tos_net.h"
#include "ttf_font.h"

static const char* TAG = "tos_fonts";

// Treader 设置里存的字体路径；没设或文件不在返回 false。/ The font path saved in Treader's settings; false when unset
// or the file is gone.
typedef struct {
    char* out;
    size_t cap;
    esp_err_t err;
} font_arg_t;

static void font_read(void* p) {
    font_arg_t* a = p;
    nvs_handle_t h;
    a->err = nvs_open("read_pico", NVS_READONLY, &h);
    if (a->err != ESP_OK) return;
    size_t n = a->cap;
    a->err = nvs_get_str(h, "font", a->out, &n);
    nvs_close(h);
}

static bool treader_font(char* out, size_t cap) {
    // 碰 NVS，经 tos_internal_call。/ Touches NVS, so it goes through tos_internal_call.
    font_arg_t a = {out, cap, ESP_FAIL};
    tos_internal_call(font_read, &a);
    const esp_err_t err = a.err;
    struct stat st;
    return err == ESP_OK && !ttf_font_path_is_builtin(out) && stat(out, &st) == 0 && S_ISREG(st.st_mode);
}

// 卡上没有 fonts/ 就建一个，放一份怎么用的说明；共享图片的 pictures/ 也一起建（锁屏壁纸从这里选）。空卡插进来就能用，
// 不用先拷文件。/ Create fonts/ on a card that lacks it, with a note on its use, and the shared pictures/ too (the
// lock wallpaper is picked from there), so a blank card works without copying anything first.
static void fonts_dir(void) {
    struct stat st;
    if (stat("/sdcard/pictures", &st) != 0) mkdir("/sdcard/pictures", 0755);
    if (stat("/sdcard/fonts", &st) == 0) return;
    if (mkdir("/sdcard/fonts", 0755) != 0) return;
    FILE* f = fopen("/sdcard/fonts/README.txt", "wb");
    if (!f) return;
    fputs("把 .ttf 字体放进这个文件夹，在 设置 > 显示 > 系统字体 里选，重启后生效。\r\n"
          "Put .ttf fonts in this folder and pick one in Settings > Display > System font; it applies after a restart.\r\n",
          f);
    fclose(f);
}

// 设置里选的字体：没选过返回 false；选了内置时 path 是 "builtin"。/ The font picked in Settings: false when none was
// ever picked; "builtin" in path when the built-in one was picked.
static bool picked_font(char* out, size_t cap) {
    tos_net_status_t st;
    tos_net_status(&st);
    if (!st.font[0]) return false;
    snprintf(out, cap, "%s", st.font);
    return true;
}

bool tos_fonts_open_card(void) {
    fonts_dir();
    char path[TTF_FONT_PATH_MAX] = "";
    struct stat fst;
    if (picked_font(path, sizeof(path))) {
        if (!strcmp(path, TTF_FONT_BUILTIN)) {
            ESP_LOGI(TAG, "built-in font picked in Settings");
            return false;
        }
        // 选的字体文件不在了：按没选过处理。/ The picked font file is gone: treat it as never picked.
        if (stat(path, &fst) != 0 || !S_ISREG(fst.st_mode)) path[0] = 0;
    }
    if (!path[0] && !treader_font(path, sizeof(path))) {
        path[0] = 0;
        if (ttf_font_scan() > 0) snprintf(path, sizeof(path), "%s", ttf_font_item(0)->path);
    }
    if (!path[0]) {
        ESP_LOGI(TAG, "no TF font; using the built-in subset");
        return false;
    }
    // 打不开时 ttf_font_open 自己退回内置子集；和内置同一家族的字体（比如完整版源样圆体）它有意用内置的，不算失败。
    // ttf_font_open falls back to the built-in subset on failure; a font of the built-in family (the full Resource Han
    // Rounded, say) deliberately uses the built-in one, which is no failure.
    const bool same_family = ttf_font_path_is_builtin_family(path);
    if (ttf_font_open(path) == ESP_OK && (!ttf_font_is_builtin() || same_family)) {
        ESP_LOGI(TAG, "font %s%s", path, same_family ? " (built-in family: using the built-in font)" : "");
        return true;
    }
    ESP_LOGW(TAG, "font %s did not open; using the built-in subset", path);
    return false;
}
