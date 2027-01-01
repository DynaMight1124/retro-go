#include <rg_system.h>
#include <esp_partition.h>
#include <esp_ota_ops.h>
#include <esp_image_format.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define TARGET_PARTITION  "app-slot"
#define WRITE_BUF_SIZE    (32 * 1024)
#define FALLBACK_BUF_SIZE (16 * 1024)

typedef struct
{
    int box_x, box_y, box_w, box_h;
    int bar_x, bar_y, bar_w, bar_h;
    int last_fill_w;
    int last_percent;
    rg_color_t bg_color;
    rg_color_t border_color;
    rg_color_t header_color;
    rg_color_t text_color;
    rg_color_t muted_color;
    rg_color_t bar_color;
} progress_ui_t;

static void make_app_fingerprint(const char *path, size_t size, time_t mtime, char *out, size_t out_len)
{
    snprintf(out, out_len, "%s|%u|%lld", path, (unsigned)size, (long long)mtime);
}

static void clear_next_boot_settings(void)
{
    rg_settings_delete(NS_GLOBAL, "NextBootName");
    rg_settings_delete(NS_GLOBAL, "NextBootArgs");
    rg_settings_delete(NS_GLOBAL, "NextBootSlot");
    rg_settings_delete(NS_GLOBAL, "NextBootFlags");
}

static void switch_to_app(const char *partition, const char *name, const char *args, int slot, int flags)
{
    rg_display_sync();
    rg_task_delay(50);
    rg_system_switch_app(partition, name, args, slot, flags);
}

static void format_app_name(const char *path, char *out, size_t out_len)
{
    snprintf(out, out_len, "%s", rg_basename(path));
    size_t len = strlen(out);
    if (len > 4 && strcasecmp(out + len - 4, ".bin") == 0)
        out[len - 4] = '\0';
}

static void progress_ui_init(progress_ui_t *ui, const char *app_file, const char *rom_path)
{
    const rg_display_t *disp = rg_display_get_info();
    int screen_w = disp->screen.width > 0 ? disp->screen.width : 320;
    int screen_h = disp->screen.height > 0 ? disp->screen.height : 240;

    ui->bg_color     = C_NAVY;
    ui->border_color = C_DIM_GRAY;
    ui->header_color = C_WHITE;
    ui->text_color   = C_WHITE;
    ui->muted_color  = C_SILVER;
    ui->bar_color    = C_DODGER_BLUE;

    ui->box_w = RG_MIN(screen_w - 24, 280);
    ui->box_h = 118;
    ui->box_x = (screen_w - ui->box_w) / 2;
    ui->box_y = (screen_h - ui->box_h) / 2;

    ui->bar_x = ui->box_x + 16;
    ui->bar_y = ui->box_y + 68;
    ui->bar_w = ui->box_w - 32;
    ui->bar_h = 14;
    ui->last_fill_w = -1;
    ui->last_percent = -1;

    rg_display_clear(C_BLACK);
    rg_gui_draw_rect(ui->box_x, ui->box_y, ui->box_w, ui->box_h, 2, ui->border_color, ui->bg_color);

    int text_x = ui->box_x + 8;
    int text_w = ui->box_w - 16;

    rg_gui_draw_text(text_x, ui->box_y + 10, text_w, "App Loader",
                     ui->header_color, ui->bg_color, RG_TEXT_ALIGN_CENTER);

    char app_name[80];
    format_app_name(app_file, app_name, sizeof(app_name));

    char line[96];
    snprintf(line, sizeof(line), "%s: %s", rom_path ? "Core" : "App", app_name);
    rg_gui_draw_text(text_x, ui->box_y + 30, text_w, line,
                     ui->text_color, ui->bg_color, RG_TEXT_ALIGN_CENTER);

    if (rom_path && *rom_path)
    {
        snprintf(line, sizeof(line), "%s", rg_basename(rom_path));
        rg_gui_draw_text(text_x, ui->box_y + 46, text_w, line,
                         ui->muted_color, ui->bg_color, RG_TEXT_ALIGN_CENTER);
    }

    rg_gui_draw_rect(ui->bar_x, ui->bar_y, ui->bar_w, ui->bar_h, 1, ui->border_color, C_BLACK);
    rg_gui_draw_text(text_x, ui->box_y + 92, text_w, "Preparing...",
                     ui->muted_color, ui->bg_color, RG_TEXT_ALIGN_CENTER);
}

static void progress_ui_update(progress_ui_t *ui, size_t written, size_t total, const char *override_text)
{
    int inner_w = ui->bar_w - 2;
    int inner_h = ui->bar_h - 2;
    int fill_w = total > 0 ? (int)(((int64_t)written * inner_w) / (int64_t)total) : 0;
    int percent = total > 0 ? (int)(((int64_t)written * 100) / (int64_t)total) : 0;

    if (fill_w > inner_w)
        fill_w = inner_w;
    if (percent > 100)
        percent = 100;

    if (!override_text && fill_w == ui->last_fill_w && percent == ui->last_percent)
        return;

    if (fill_w > ui->last_fill_w && fill_w > 0)
    {
        int start_x = ui->last_fill_w > 0 ? ui->last_fill_w : 0;
        int delta_w = fill_w - start_x;
        if (delta_w > 0)
            rg_gui_draw_rect(ui->bar_x + 1 + start_x, ui->bar_y + 1, delta_w, inner_h, 0, C_NONE, ui->bar_color);
        ui->last_fill_w = fill_w;
    }

    if (override_text || percent != ui->last_percent)
    {
        char status[64];
        if (override_text)
        {
            snprintf(status, sizeof(status), "%s", override_text);
        }
        else
        {
            snprintf(status, sizeof(status), "%u / %u KB (%d%%)",
                     (unsigned)(written / 1024), (unsigned)(total / 1024), percent);
        }
        rg_gui_draw_text(ui->box_x + 8, ui->box_y + 92, ui->box_w - 16, status,
                         ui->muted_color, ui->bg_color, RG_TEXT_ALIGN_CENTER);
        ui->last_percent = percent;
    }
}

void app_main(void)
{
    rg_app_t *app = rg_system_init(&(const rg_config_t){
        .storageRequired = true,
        .isLauncher = false,
    });

    char *filename = NULL;
    char *target_name = NULL;
    char *target_args = NULL;
    FILE *fp = NULL;
    uint8_t *buffer = NULL;
    esp_ota_handle_t update_handle = 0;
    bool ota_started = false;

    if (app->romPath && strlen(app->romPath) > 0)
    {
        filename = strdup(app->romPath);
    }
    else
    {
        filename = rg_gui_file_picker("Select App", RG_BASE_PATH_ROMS "/apps", NULL, true, true);
        if (!filename || !*filename)
        {
            free(filename);
            rg_system_exit();
        }
    }

    rg_display_clear(C_BLACK);

    rg_stat_t st = rg_storage_stat(filename);
    if (!st.exists || !st.is_file || st.size == 0)
    {
        rg_gui_alert("Error", "App binary not found or empty");
        goto cleanup_exit;
    }

    const esp_partition_t *dst_part = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, TARGET_PARTITION);
    if (!dst_part)
    {
        rg_gui_alert("Error", "Could not find '" TARGET_PARTITION "' partition");
        goto cleanup_exit;
    }

    target_name = rg_settings_get_string(NS_GLOBAL, "NextBootName", NULL);
    target_args = rg_settings_get_string(NS_GLOBAL, "NextBootArgs", NULL);
    int target_slot = rg_settings_get_number(NS_GLOBAL, "NextBootSlot", -1);
    int target_flags = rg_settings_get_number(NS_GLOBAL, "NextBootFlags", 0);

    char fingerprint[RG_PATH_MAX + 32];
    make_app_fingerprint(filename, st.size, st.mtime, fingerprint, sizeof(fingerprint));

    char *last_flashed = rg_settings_get_string(NS_GLOBAL, "LastFlashedApp", NULL);
    if (last_flashed && strcmp(fingerprint, last_flashed) == 0)
    {
        if (target_name || target_args)
        {
            free(last_flashed);
            clear_next_boot_settings();
            rg_settings_commit();
            switch_to_app(dst_part->label, target_name, target_args, target_slot, target_flags);
            return;
        }

        char app_name[80];
        format_app_name(filename, app_name, sizeof(app_name));
        char info_line[96];
        snprintf(info_line, sizeof(info_line), "%s (%.2f MB)", app_name, st.size / 1048576.0f);
        const rg_gui_option_t options[] = {
            {0, info_line, NULL, RG_DIALOG_FLAG_MESSAGE, NULL},
            {0, "This app is already loaded.", NULL, RG_DIALOG_FLAG_MESSAGE, NULL},
            {1, "Boot now", NULL, RG_DIALOG_FLAG_NORMAL, NULL},
            {2, "Reflash", NULL, RG_DIALOG_FLAG_NORMAL, NULL},
            RG_DIALOG_END,
        };
        if (rg_gui_dialog("Already Loaded", options, 2) == 1)
        {
            free(last_flashed);
            switch_to_app(dst_part->label, NULL, NULL, 0, 0);
            return;
        }
    }
    free(last_flashed);

    if (st.size > dst_part->size)
    {
        char msg[128];
        snprintf(msg, sizeof(msg), "File (%.2f MB) exceeds\n'%s' partition (%.2f MB)",
                 st.size / 1048576.0f, TARGET_PARTITION, dst_part->size / 1048576.0f);
        rg_gui_alert("File Too Large", msg);
        goto cleanup_exit;
    }

    fp = fopen(filename, "rb");
    if (!fp)
    {
        rg_gui_alert("Error", "Failed to open app file");
        goto cleanup_exit;
    }

    // Validate ESP32 app image magic byte before erasing the existing partition
    uint8_t magic = 0;
    if (fread(&magic, 1, 1, fp) != 1 || magic != ESP_IMAGE_HEADER_MAGIC)
    {
        rg_gui_alert("Invalid File", "Not a valid ESP32 .bin app image");
        goto cleanup_exit;
    }
    fseek(fp, 0, SEEK_SET);

    // Prefer internal RAM for the write buffer to avoid PSRAM cache-bounce overhead during flash writes
    size_t buf_size = WRITE_BUF_SIZE;
    buffer = rg_alloc(buf_size, MEM_FAST | MEM_NOPANIC);
    if (!buffer)
    {
        buf_size = FALLBACK_BUF_SIZE;
        buffer = rg_alloc(buf_size, MEM_FAST | MEM_NOPANIC);
    }
    if (!buffer)
    {
        buf_size = WRITE_BUF_SIZE;
        buffer = rg_alloc(buf_size, MEM_SLOW | MEM_NOPANIC);
    }
    if (!buffer)
    {
        rg_gui_alert("Error", "Failed to allocate write buffer");
        goto cleanup_exit;
    }

    progress_ui_t ui;
    progress_ui_init(&ui, filename, target_args);

    if (esp_ota_begin(dst_part, OTA_WITH_SEQUENTIAL_WRITES, &update_handle) != ESP_OK)
    {
        rg_gui_alert("Error", "OTA Init failed");
        goto cleanup_exit;
    }
    ota_started = true;

    size_t offset = 0;
    size_t remaining = st.size;

    while (remaining > 0)
    {
        size_t chunk_size = RG_MIN(remaining, buf_size);

        if (fread(buffer, 1, chunk_size, fp) != chunk_size)
        {
            rg_gui_alert("Error", "SD card read failed");
            goto cleanup_exit;
        }

        if (esp_ota_write(update_handle, buffer, chunk_size) != ESP_OK)
        {
            rg_gui_alert("Error", "Flash write failed");
            goto cleanup_exit;
        }

        offset += chunk_size;
        remaining -= chunk_size;

        progress_ui_update(&ui, offset, st.size, NULL);
        rg_system_tick(0);
    }

    fclose(fp);
    fp = NULL;
    free(buffer);
    buffer = NULL;

    progress_ui_update(&ui, st.size, st.size, "Verifying...");
    if (esp_ota_end(update_handle) != ESP_OK)
    {
        ota_started = false;
        rg_gui_alert("Error", "App image verification failed");
        goto cleanup_exit;
    }
    ota_started = false;

    progress_ui_update(&ui, st.size, st.size, "Complete! Booting...");

    rg_settings_set_string(NS_GLOBAL, "LastFlashedApp", fingerprint);
    if (target_name || target_args)
    {
        clear_next_boot_settings();
    }
    rg_settings_commit();

    rg_task_delay(150);

    switch_to_app(dst_part->label, target_name, target_args, target_slot, target_flags);
    return;

cleanup_exit:
    if (ota_started)
        esp_ota_abort(update_handle);
    if (fp)
        fclose(fp);
    free(buffer);
    free(target_name);
    free(target_args);
    free(filename);
    rg_system_exit();
}
