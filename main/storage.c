#include "storage.h"

#include <stdio.h>
#include "driver/sdmmc_host.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "soc/soc_caps.h"

#if CONFIG_RTK_SD_SDMMC_4BIT
#define IS_4BIT 1
#else
#define IS_4BIT 0
#endif

static const char *TAG = "storage";

static bool s_mounted;
static sdmmc_card_t *s_card;

esp_err_t storage_mount(void)
{
    const esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };
    esp_err_t err;

#if CONFIG_RTK_SD_MODE_SDMMC
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
#if SOC_SDMMC_USE_GPIO_MATRIX
    slot.clk = CONFIG_RTK_SD_CLK_GPIO;
    slot.cmd = CONFIG_RTK_SD_CMD_GPIO;
    slot.d0  = CONFIG_RTK_SD_D0_GPIO;
#if CONFIG_RTK_SD_SDMMC_4BIT
    slot.d1 = CONFIG_RTK_SD_D1_GPIO;
    slot.d2 = CONFIG_RTK_SD_D2_GPIO;
    slot.d3 = CONFIG_RTK_SD_D3_GPIO;
#endif
#endif  // otherwise fixed IOMUX pins (classic ESP32 slot 1: CLK 14, CMD 15, D0 2, D1 4, D2 12, D3 13)
    slot.width = IS_4BIT ? 4 : 1;
    // External 10k pull-ups are still recommended; internal ones are weak.
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    err = esp_vfs_fat_sdmmc_mount(STORAGE_MOUNT_POINT, &host, &slot, &mount_cfg, &s_card);
#else
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;
    const spi_bus_config_t bus = {
        .mosi_io_num = CONFIG_RTK_SD_SPI_MOSI_GPIO,
        .miso_io_num = CONFIG_RTK_SD_SPI_MISO_GPIO,
        .sclk_io_num = CONFIG_RTK_SD_SPI_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    err = spi_bus_initialize(SPI3_HOST, &bus, SDSPI_DEFAULT_DMA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI bus init failed: %s", esp_err_to_name(err));
        return err;
    }
    sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev.gpio_cs = CONFIG_RTK_SD_SPI_CS_GPIO;
    dev.host_id = SPI3_HOST;
    err = esp_vfs_fat_sdspi_mount(STORAGE_MOUNT_POINT, &host, &dev, &mount_cfg, &s_card);
#endif

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD card mount failed: %s", esp_err_to_name(err));
        return err;
    }
    sdmmc_card_print_info(stdout, s_card);
    s_mounted = true;
    return ESP_OK;
}

bool storage_is_mounted(void)
{
    return s_mounted;
}
