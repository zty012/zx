/*
 * SPDX-FileCopyrightText: 2024 zx
 *
 * SPDX-License-Identifier: CC0-1.0
 *
 * SD card driver — SPI mode on SPI3_HOST (separate from LCD's SPI2_HOST).
 */

#include "sd_card.hpp"
#include "sdkconfig.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/sdspi_host.h"
#include "sdmmc_cmd.h"
#include "esp_vfs_fat.h"

static const char *TAG = "sd_card";

static bool          s_sd_mounted = false;
static char          s_sd_info[64] = {};
static sdmmc_card_t *s_card = nullptr;

bool sd_card_mounted(void) { return s_sd_mounted; }
const char *sd_card_info(void) { return s_sd_info; }

void sd_card_init(void)
{
    // Check card detect pin first
    gpio_set_direction((gpio_num_t)CONFIG_ZX_SD_CD_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)CONFIG_ZX_SD_CD_GPIO, GPIO_PULLUP_ONLY);
    int cd_level = gpio_get_level((gpio_num_t)CONFIG_ZX_SD_CD_GPIO);
    if (cd_level != 0)
    {
        snprintf(s_sd_info, sizeof(s_sd_info), "未检测到卡片");
        ESP_LOGW(TAG, "SD card detect: no card (CD=%d)", cd_level);
        return;
    }

    // Init SPI bus for SD card (SPI3_HOST, separate from LCD's SPI2_HOST)
    spi_bus_config_t bus_cfg = {};
    bus_cfg.mosi_io_num   = CONFIG_ZX_SD_MOSI_GPIO;
    bus_cfg.miso_io_num   = CONFIG_ZX_SD_MISO_GPIO;
    bus_cfg.sclk_io_num   = CONFIG_ZX_SD_SCLK_GPIO;
    bus_cfg.quadwp_io_num = -1;
    bus_cfg.quadhd_io_num = -1;
    bus_cfg.max_transfer_sz = 4000;
    esp_err_t ret = spi_bus_initialize(SPI3_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK)
    {
        snprintf(s_sd_info, sizeof(s_sd_info), "SPI总线失败");
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;

    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_cfg.gpio_cs = (gpio_num_t)CONFIG_ZX_SD_CS_GPIO;
    slot_cfg.host_id = SPI3_HOST;

    esp_vfs_fat_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files = 3;
    mount_cfg.allocation_unit_size = 16 * 1024;

    ret = esp_vfs_fat_sdspi_mount("/sdcard", &host, &slot_cfg, &mount_cfg, &s_card);
    if (ret != ESP_OK)
    {
        snprintf(s_sd_info, sizeof(s_sd_info), "挂载失败: %s", esp_err_to_name(ret));
        ESP_LOGE(TAG, "SD mount failed: %s", esp_err_to_name(ret));
        spi_bus_free(SPI3_HOST);
        return;
    }

    s_sd_mounted = true;
    uint32_t mb = (uint64_t)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024);
    snprintf(s_sd_info, sizeof(s_sd_info), "已挂载  %lu MB", (unsigned long)mb);
    ESP_LOGI(TAG, "SD card mounted, capacity: %lu MB", (unsigned long)mb);
}
