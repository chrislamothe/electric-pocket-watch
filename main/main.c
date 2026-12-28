/*
 * Electric Pocket Watch
 *
 * Boards: Waveshare ESP32-S3-Touch-AMOLED-1.75C, -1.75 / -1.75-B, -2.06 (boards/, selected at
 * build time with -D BOARD=...). The screen stays off until BOOT is pressed. BOOT and PWR operate the
 * watch, plus touch in the Settings menu; accelerometer and audio are off for good (main/parked.c).
 *
 * The bring-up/diagnostic firmware is commit 986ce41 (v0.0.8).
 */

#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "bsp/esp-bsp.h"
#include "board.h"
#include "axp.h"
#include "battery.h"
#include "battlog.h"
#include "evlog.h"
#include "crashlog.h"
#include "esp_system.h"
#include "buttons.h"
#include "controller.h"
#include "display.h"
#include "display_dma.h"
#include "lowpower.h"
#include "faces.h"
#include "parked.h"
#include "touch.h"
#include "improv.h"
#include "net.h"
#include "settings.h"
#include "settings_ui.h"
#include "splash.h"
#include "usb_link.h"
#include "version.h"
#include "clock.h"

static const char *TAG = "pocketwatch";

/* Leftovers of the test builds (0.15-0.16): the clock lab's, rail test's and sleep test's NVS
 * namespaces, the 0.15 sleep-learning key, and the 0.16.5 Settings crash (fixed in 0.16.6) whose
 * core dump otherwise prints with every log. Each is checked first, so a clean unit writes nothing. */
static void drop_lab_data(void)
{
    static const char *const NS[] = {"clocklab", "raillab", "sleeplab"};
    for (size_t i = 0; i < sizeof(NS) / sizeof(NS[0]); i++) {
        nvs_iterator_t it = NULL;
        if (nvs_entry_find(NVS_DEFAULT_PART_NAME, NS[i], NVS_TYPE_ANY, &it) != ESP_OK) {
            continue;                                     /* namespace empty or absent */
        }
        nvs_release_iterator(it);
        nvs_handle_t h;
        if (nvs_open(NS[i], NVS_READWRITE, &h) == ESP_OK) {
            nvs_erase_all(h);
            nvs_commit(h);
            nvs_close(h);
            ESP_LOGI(TAG, "removed old test data: %s", NS[i]);
        }
    }
    nvs_handle_t w;
    if (nvs_open("watch", NVS_READWRITE, &w) == ESP_OK) {
        if (nvs_erase_key(w, "slp_ppm10") == ESP_OK) {
            nvs_commit(w);
            ESP_LOGI(TAG, "removed old key: slp_ppm10");
        }
        nvs_close(w);
    }
    crashlog_drop("c9cb0943d");                         /* 0.16.5, 2.06 build: fixed Settings crash */
    crashlog_drop("b4f13541f");                         /* 0.16.5, 1.75C build: the same crash */
    crashlog_drop("a3f921b02");                         /* 0.16.5, 1.75 / 1.75-B build: the same crash */
}

/* Try one sync shortly after boot (saved network, or an open one if allowed); the result shows
 * under Settings > Wi-Fi. Without an RTC chip (1.75C) this is what sets the clock after a
 * power-off; with one it corrects the RTC. Later syncs are scheduled by clock.c. */
static void boot_sync_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(3000));
    net_result_t r = net_sync_time();
    /* NET_BUSY: the install page wanted the radio. Try again unless its Wi-Fi setup synced the clock. */
    for (int i = 0; r == NET_BUSY && i < 10; i++) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        net_status_t st;
        net_get_status(&st);
        r = st.last_sync ? NET_OK : net_sync_time();
    }
    ESP_LOGI(TAG, "boot time sync: %s", net_result_text(r));
    vTaskDelete(NULL);
}

void app_main(void)
{
    improv_start();                             /* USB serial driver first: console goes through it */
    usb_link_init();                            /* and a computer must be able to see the watch */
    ESP_LOGI(TAG, "%s %s for %s (built %s %s)", WATCH_NAME, WATCH_VERSION, BOARD_NAME, __DATE__, __TIME__);
    evlog_add("boot", WATCH_VERSION, esp_reset_reason(), 0);
    crashlog_boot();                            /* after a panic or watchdog: what crashed */
    evlog_dump();                               /* what led up to this boot (survives resets, not power-off) */
    settings_init();
    drop_lab_data();                            /* 0.17.0: test results and stale records, once */
    net_init();
    settings_ui_init();

    ESP_ERROR_CHECK(bsp_i2c_init());
    ESP_LOGI(TAG, "step: display start");
    lv_display_t *disp = display_start();
    if (!disp) {
        ESP_LOGE(TAG, "display start failed: restarting");
        vTaskDelay(pdMS_TO_TICKS(3000));
        esp_restart();
    }
    display_dma_init(disp);                     /* before anything else takes internal RAM */
    splash_show();                              /* name, version, reset reason */

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    board_init(bus);
    parked_init(bus);                           /* accelerometer, audio: off for good */
    touch_init(bus);                            /* asleep except in the Settings menu */
    clock_init(bus);                            /* time source decided before the first log record */
    ESP_LOGI(TAG, "step: PMIC");
    if (!axp_init(bus)) {
        ESP_LOGE(TAG, "PMIC not available");
    } else {
        axp_configure_power_key();
        axp_configure_charger();                /* 25 mA termination: a full charge, every board */
        axp_irq_quiet();                        /* no PMIC interrupt is used: none may hold IRQ low */
        battlog_init();
        battlog_sample("boot");
        controller_check_empty_at_boot();
        battery_init();                         /* its size and percentage: from the log and the last charges */
    }
    buttons_init();

    ESP_LOGI(TAG, "step: faces");
    if (bsp_display_lock(1000) == ESP_OK) {
        faces_init();
        bsp_display_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL lock timeout");
    }
    splash_hide();
    ESP_LOGI(TAG, "step: faces built, heap internal %u psram %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    xTaskCreate(boot_sync_task, "boot_sync", 8192, NULL, 3, NULL);
    controller_run();
}
