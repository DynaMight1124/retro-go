#include "shared.h"

void app_main(void)
{
    rg_app_t *app = rg_system_init(&(const rg_config_t){
        .sampleRate = 31440,
        .frameRate = 60,
        .storageRequired = true,
        .romRequired = true,
    });

    RG_LOGI("configNs=%s", app->configNs);

    if (strcmp(app->configNs, "a26") == 0)
        stella_main();
    else if (strcmp(app->configNs, "a52") == 0 || strcmp(app->configNs, "a800") == 0)
        atari800_main();
    else if (strcmp(app->configNs, "a78") == 0)
        prosystem_main();
    else
    {
        RG_LOGE("Unknown application namespace: %s", app->configNs);
        rg_system_exit();
    }

    RG_PANIC("Never reached");
}
