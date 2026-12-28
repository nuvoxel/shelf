// NuVoxel Shelf controller, and the Scan station's: a NuVoxel Panel (screen, network,
// pairing, updates: the sources in ../panel/main) whose machine is a chain of bay boards.
// A shelf has up to 24 of them, a Scan station one. See ../../README.md.
#include "bsp.h"
#include "console.h"
#include "crash.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "eth.h"
#include "fiq_report.h"
#include "gateway.h"
#include "halo.h"
#include "logbuf.h"
#include "machine_adapter.h"
#include "machine_choice.h"
#include "mdns_lite.h"
#include "netcfg.h"
#include "nvs_flash.h"
#include "ota.h"
#include "panel_id.h"
#include "panel_model.h"
#include "panel_wifi.h"
#include "prefs.h"
#include "shelf.h"
#include "shelf_ui.h"
#include "spoolman.h"
#include "update.h"
#include "webapi.h"
#include <string.h>

const machine_adapter_t g_machine_adapter = {
    .id = "shelf", .display_name = "Shelf", .fiq_protocol = "", .consumable = PM_CONSUMABLE_FILAMENT, .start = shelf_start,
};

static void on_net(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip_info.ip));
        panel_model_set_eth(true, ip);
        mdns_lite_announce();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) mdns_lite_announce();
    else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) panel_model_set_eth(false, NULL);
}

static void set_hostname(void)
{
    char host[40];
    netcfg_hostname_override(host, sizeof(host));
    if (!host[0]) {
        uint8_t mac[6];
        esp_efuse_mac_get_default(mac);
        snprintf(host, sizeof(host), "nuvoxel-shelf-%02x%02x", mac[4], mac[5]);
    }
    panel_model_t *m = panel_model_lock();
    strlcpy(m->hostname, host, sizeof(m->hostname));
    panel_model_unlock();
    eth_set_hostname(host);
    panel_wifi_set_hostname(host);
    mdns_lite_set_hostname(host);
}

void shelf_net(shelf_net_t *o)
{
    static panel_model_t m;                       // only the screen's task calls this
    panel_model_snapshot(&m);
    strlcpy(o->ip, m.eth_up ? m.my_ip : m.wifi_up ? m.wifi_ip : "", sizeof(o->ip));
    strlcpy(o->code, m.fiq_code, sizeof(o->code));
    o->cloud = fiq_report_connected();
}

void app_main(void)
{
    logbuf_init();
    crash_init();
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_net, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_net, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_DISCONNECTED, on_net, NULL));

    panel_model_init(g_machine_adapter.id, g_machine_adapter.consumable);
    netcfg_init();
    prefs_init();
    mc_init();
    mdns_lite_start();
    panel_id_init();
    set_hostname();
    ota_init(&g_machine_adapter);
    ota_health_start();
    update_start();

    bsp_io_ldo_start();
    halo_init();
    prefs_t p;
    prefs_get(&p);
    halo_set_brightness(p.halo);

    g_machine_adapter.start();                    // before the screen, which shows it
    lv_display_t *d = bsp_display_start();
    (void)d;
    if (lvgl_port_lock(0)) {
        bsp_apply_orientation(p.flipped ? 2 : 0);
        shelf_ui_start();
        lvgl_port_unlock();
    }
    bsp_set_backlight(p.brightness);
    ota_note_ui_up();
    leds_start();

    eth_start();
    panel_wifi_start();
    webapi_start(&g_machine_adapter);
    fiq_report_start(g_machine_adapter.fiq_protocol);
    spoolman_start();                             // as every Relay and Panel does
    gateway_start();
    console_start();
    shelf_api_start();
    ESP_LOGI("main", "NuVoxel Shelf up");
}
