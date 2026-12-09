#ifndef FLASH_CONFIG_H
#define FLASH_CONFIG_H

#include "stm32f4xx_hal.h"
#include <stdint.h>

#define CONFIG_MAGIC        0x52444C31UL
#define BOOTLOG_MARKER      0xB007B007UL
#define BOOT_RESET_LIMIT    5

/* STM32F446 with 512 KB flash: sector 6 is the config sector.
   NOTE: SD card is now the primary config storage.
   Flash is kept only as a last-resort fallback if the SD card is absent. */
#define CONFIG_FLASH_ADDR   0x08040000UL      /* sector 6: saved IP   */
#define CONFIG_SECTOR       FLASH_SECTOR_6
#define BOOTLOG_FLASH_ADDR  0x08060000UL      /* sector 7: boot log   */
#define BOOTLOG_SECTOR      FLASH_SECTOR_7
#define BOOTLOG_SIZE        0x20000UL         /* 128 KB sector */

/* SD card config file path (FatFs notation). */
#define SD_CONFIG_PATH      "0:/CONFIG.TXT"

typedef struct
{
    uint32_t magic;
    uint8_t  dhcp_enable;
    uint8_t  boot_counter;     /* unused now, kept for layout */
    uint8_t  recovery_mode;    /* unused now, kept for layout */
    uint8_t  reserved;
    uint8_t  ip[4];
    uint8_t  subnet[4];
    uint8_t  gateway[4];
    uint8_t  dns[4];
    uint32_t checksum;
} DeviceConfig;

/* Flash-backed config (fallback only). */
uint8_t  Flash_ReadConfig(DeviceConfig *cfg);
uint8_t  Flash_WriteConfig(DeviceConfig *cfg);
uint8_t  Flash_EraseConfigSector(void);
uint32_t Flash_Checksum(DeviceConfig *cfg);

/* SD-card-backed config (primary storage). */
uint8_t  SD_ReadConfig(DeviceConfig *cfg);
uint8_t  SD_WriteConfig(const DeviceConfig *cfg);

uint32_t BootLog_GetCounter(void);
uint8_t  BootLog_RegisterBoot(void);
uint8_t  BootLog_ClearCounter(void);

#endif
