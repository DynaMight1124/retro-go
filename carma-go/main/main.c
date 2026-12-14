#include "rg_system.h"
#include "rg_gui.h"
#include "rg_display.h"
#include "rg_settings.h"
#include "rg_platform.h"
#include "esp_heap_caps.h"
#include "../components/dethrace/src/rg_carma_memory.h"

bool carma_compact_assets;

struct br_device *BR_EXPORT BrDrv1SoftPrimBegin(char *arguments);
struct br_device *BR_EXPORT BrDrv1SoftRendBegin(char *arguments);
struct br_device *BR_EXPORT BrDrv1VirtualFramebufferBegin(char *arguments);
bool carma_set_game_path(const char *rom_path);
int original_main(int argc, char **argv);
void carma_options(rg_gui_option_t *options);
void carma_load_settings(void);
bool carma_save_state(const char *filename);
bool carma_load_state(const char *filename);

static bool carma_reset(bool hard)
{
    rg_app_t *app = rg_system_get_app();
    rg_system_switch_app(NULL, app->configNs, app->bootArgs, app->saveSlot, app->bootFlags & ~RG_BOOT_RESUME);
}

void BR_CALLBACK _BrBeginHook(void)
{
    if (BrDevAddStatic(NULL, BrDrv1SoftPrimBegin, NULL) != BRE_OK
        || BrDevAddStatic(NULL, BrDrv1SoftRendBegin, NULL) != BRE_OK
        || BrDevAddStatic(NULL, BrDrv1VirtualFramebufferBegin, NULL) != BRE_OK)
        RG_PANIC("BRender software driver initialization failed");
}

void BR_CALLBACK _BrEndHook(void)
{
}

static void run_carmageddon(void *arg)
{
    const rg_config_t config = {
        .sampleRate = 22050, // Stereo output rate for the S3 sound engine.
        .storageRequired = true,
        .romRequired = true,
        .frameRate = 25,
        .mallocAlwaysInternal = 1,
        .handlers = {
            .saveState = carma_save_state,
            .loadState = carma_load_state,
            .reset = carma_reset,
            .screenshot = carma_screenshot,
            .event = carma_display_event,
            .options = carma_options,
        },
    };
    rg_app_t *app = rg_system_init(&config);
    // Heap capacity excludes statically reserved PSRAM. Use capacity so
    // switching views and changing races cannot change the asset policy.
    size_t psram_bytes = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    carma_compact_assets = psram_bytes <= 4 * 1024 * 1024;
    RG_LOGI("Asset mode: %s (%u KiB PSRAM heap)", carma_compact_assets ? "compact" : "hybrid",
            (unsigned)(psram_bytes / 1024));
    // Preserve explicit choices, including Retro-Go's usual Fit mode.
    if (!rg_settings_exists(NS_APP, "DispScaling"))
        rg_display_set_scaling(RG_DISPLAY_SCALING_FULL);
    carma_load_settings();
    extern void carma_load_race_frameskip(void);
    carma_load_race_frameskip();
    if (!carma_set_game_path(app->romPath)) {
        rg_gui_alert("Carmageddon", "Select a game file next to the DATA folder containing GENERAL.TXT.");
        rg_system_exit();
    }

    carma_retro_go_platform.init(&gHarness_platform);
    char *argv[] = {"carma-go", "-lomem", "-noreplay", "-nocutscenes", NULL};
    int argc = sizeof(argv) / sizeof(argv[0]) - 1;
    if (Harness_Init(&argc, argv) == 0) {
        RG_LOGI("Starting Dethrace in low-memory mode");
        original_main(argc, argv);
        Harness_Quit();
    }
    gHarness_platform.DestroyWindow();
    rg_system_exit();
}

void app_main(void)
{
    // Race loading and rendering exceed the target's default main-task stack.
    if (!rg_task_create("carma", run_carmageddon, NULL, 16 * 1024, 1,
                        RG_TASK_PRIORITY_1, 0))
        RG_PANIC("Could not create the Carmageddon task");
}
