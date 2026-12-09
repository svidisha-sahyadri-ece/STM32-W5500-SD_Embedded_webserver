#include "flash_config.h"
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "ff.h"

static void Flash_ClearFlags(void)
{
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_OPERR | FLASH_FLAG_WRPERR |
                           FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
}

static uint8_t Flash_EraseSector(uint32_t sector)
{
    FLASH_EraseInitTypeDef e = {0};
    uint32_t err = 0;

    HAL_FLASH_Unlock();
    Flash_ClearFlags();

    e.TypeErase    = FLASH_TYPEERASE_SECTORS;
    e.Sector       = sector;
    e.NbSectors    = 1;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&e, &err);
    HAL_FLASH_Lock();

    return (st == HAL_OK && err == 0xFFFFFFFFUL);
}

uint32_t Flash_Checksum(DeviceConfig *cfg)
{
    const uint8_t *p = (const uint8_t *)cfg;
    uint32_t sum = 5381;
    for (uint32_t i = 0; i < offsetof(DeviceConfig, checksum); i++)
        sum = (sum * 33U) + p[i];
    return sum;
}

uint8_t Flash_ReadConfig(DeviceConfig *cfg)
{
    DeviceConfig tmp;
    memcpy(&tmp, (const void *)CONFIG_FLASH_ADDR, sizeof(tmp));

    if (tmp.magic != CONFIG_MAGIC)            return 0;
    if (tmp.checksum != Flash_Checksum(&tmp)) return 0;

    *cfg = tmp;               /* only touched when the config is valid */
    return 1;
}

uint8_t Flash_WriteConfig(DeviceConfig *cfg)
{
    DeviceConfig tmp = *cfg;
    tmp.magic    = CONFIG_MAGIC;
    tmp.checksum = Flash_Checksum(&tmp);

    if (!Flash_EraseSector(CONFIG_SECTOR)) return 0;

    const uint32_t *src  = (const uint32_t *)&tmp;
    uint32_t        addr = CONFIG_FLASH_ADDR;

    HAL_FLASH_Unlock();
    Flash_ClearFlags();
    for (uint32_t i = 0; i < (sizeof(tmp) + 3U) / 4U; i++)
    {
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr, src[i]) != HAL_OK)
        {
            HAL_FLASH_Lock();
            return 0;
        }
        addr += 4U;
    }
    HAL_FLASH_Lock();

    if (memcmp((const void *)CONFIG_FLASH_ADDR, &tmp, sizeof(tmp)) != 0) return 0;

    *cfg = tmp;
    return 1;
}

uint8_t Flash_EraseConfigSector(void)
{
    return Flash_EraseSector(CONFIG_SECTOR);
}

/* ================= Rapid power-cycle log (append-only) ================= */

uint32_t BootLog_GetCounter(void)
{
    volatile const uint32_t *p = (volatile const uint32_t *)BOOTLOG_FLASH_ADDR;
    uint32_t n = 0;

    for (uint32_t i = 0; i < BOOTLOG_SIZE / 4U; i++)
    {
        if (p[i] == 0xFFFFFFFFUL) break;       /* first erased word = end of log */
        if (p[i] == BOOTLOG_MARKER) n++;
    }
    return n;
}

uint8_t BootLog_RegisterBoot(void)
{
    volatile const uint32_t *p = (volatile const uint32_t *)BOOTLOG_FLASH_ADDR;

    for (uint8_t attempt = 0; attempt < 2; attempt++)
    {
        uint32_t idx = 0;
        while (idx < BOOTLOG_SIZE / 4U && p[idx] != 0xFFFFFFFFUL) idx++;

        if (idx >= BOOTLOG_SIZE / 4U)          /* log full: start over */
        {
            if (!Flash_EraseSector(BOOTLOG_SECTOR)) return 0;
            idx = 0;
        }

        HAL_FLASH_Unlock();
        Flash_ClearFlags();
        HAL_StatusTypeDef st = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD,
                                                 BOOTLOG_FLASH_ADDR + idx * 4U,
                                                 BOOTLOG_MARKER);
        HAL_FLASH_Lock();

        if (st == HAL_OK) return 1;

        /* programming failed (sector in a bad state): erase and retry once */
        if (!Flash_EraseSector(BOOTLOG_SECTOR)) return 0;
    }
    return 0;
}

uint8_t BootLog_ClearCounter(void)
{
    volatile const uint32_t *p = (volatile const uint32_t *)BOOTLOG_FLASH_ADDR;
    if (p[0] == 0xFFFFFFFFUL) return 1;        /* already empty, skip the erase */
    return Flash_EraseSector(BOOTLOG_SECTOR);
}

/* ======================= SD-card config storage ========================= */
/*
 * Config file format (plain text, human-readable, easy to edit on a PC):
 *
 *   IP=192.168.1.112
 *   SN=255.255.255.0
 *   GW=192.168.1.1
 *   DNS=8.8.8.8
 *   DHCP=0
 *
 * Written atomically: data goes to CONFIG.TMP first, then renamed to
 * CONFIG.TXT so a power-cut during write cannot corrupt the existing file.
 */

uint8_t SD_ReadConfig(DeviceConfig *cfg)
{
    FIL f;
    FRESULT fr;
    char line[64];
    UINT br;

    int got_ip = 0, got_sn = 0, got_gw = 0, got_dns = 0;

    if (!cfg) return 0;

    fr = f_open(&f, SD_CONFIG_PATH, FA_READ);
    if (fr != FR_OK) return 0;

    /* Zero the struct so partial reads leave safe defaults. */
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic = CONFIG_MAGIC;

    /* Read line by line (simple manual readline). */
    uint32_t pos = 0;
    uint32_t file_size = f_size(&f);

    while (pos < file_size)
    {
        /* Read one character at a time to find newline boundaries. */
        size_t li = 0;
        while (li < sizeof(line) - 1 && pos < file_size)
        {
            char ch;
            fr = f_read(&f, &ch, 1, &br);
            if (fr != FR_OK || br == 0) break;
            pos++;
            if (ch == '\n') break;
            if (ch == '\r') continue;
            line[li++] = ch;
        }
        line[li] = '\0';
        if (li == 0) continue;

        int a, b, c, d;

        if (sscanf(line, "IP=%d.%d.%d.%d", &a, &b, &c, &d) == 4)
        {
            cfg->ip[0] = (uint8_t)a; cfg->ip[1] = (uint8_t)b;
            cfg->ip[2] = (uint8_t)c; cfg->ip[3] = (uint8_t)d;
            got_ip = 1;
        }
        else if (sscanf(line, "SN=%d.%d.%d.%d", &a, &b, &c, &d) == 4)
        {
            cfg->subnet[0] = (uint8_t)a; cfg->subnet[1] = (uint8_t)b;
            cfg->subnet[2] = (uint8_t)c; cfg->subnet[3] = (uint8_t)d;
            got_sn = 1;
        }
        else if (sscanf(line, "GW=%d.%d.%d.%d", &a, &b, &c, &d) == 4)
        {
            cfg->gateway[0] = (uint8_t)a; cfg->gateway[1] = (uint8_t)b;
            cfg->gateway[2] = (uint8_t)c; cfg->gateway[3] = (uint8_t)d;
            got_gw = 1;
        }
        else if (sscanf(line, "DNS=%d.%d.%d.%d", &a, &b, &c, &d) == 4)
        {
            cfg->dns[0] = (uint8_t)a; cfg->dns[1] = (uint8_t)b;
            cfg->dns[2] = (uint8_t)c; cfg->dns[3] = (uint8_t)d;
            got_dns = 1;
        }
        else if (strncmp(line, "DHCP=", 5) == 0)
        {
            cfg->dhcp_enable = (uint8_t)(line[5] == '1' ? 1 : 0);
        }
        else if (strncmp(line, "BOOT=", 5) == 0)
        {
            cfg->boot_counter = (uint8_t)atoi(line + 5);
        }
        else if (strncmp(line, "REC=", 4) == 0)
        {
            cfg->recovery_mode = (uint8_t)(line[4] == '1' ? 1 : 0);
        }
    }

    f_close(&f);

    /* Only valid if all four fields were present. */
    if (!got_ip || !got_sn || !got_gw || !got_dns)
    {
        printf("SD_ReadConfig: incomplete file (ip=%d sn=%d gw=%d dns=%d)\r\n",
               got_ip, got_sn, got_gw, got_dns);
        return 0;
    }

    printf("SD_ReadConfig: OK  IP=%d.%d.%d.%d  BOOT=%d  REC=%d\r\n",
           cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3],
           cfg->boot_counter, cfg->recovery_mode);

    cfg->checksum = Flash_Checksum(cfg);
    return 1;
}

uint8_t SD_WriteConfig(const DeviceConfig *cfg)
{
    FIL f;
    FRESULT fr;
    UINT bw;
    char buf[160];
    int len;

    if (!cfg) return 0;

    /* Write to a temp file first. */
    fr = f_open(&f, "0:/CONFIG.TMP", FA_WRITE | FA_CREATE_ALWAYS);
    if (fr != FR_OK)
    {
        printf("SD_WriteConfig: f_open TMP failed %d\r\n", fr);
        return 0;
    }

    len = snprintf(buf, sizeof(buf),
                   "IP=%d.%d.%d.%d\r\n"
                   "SN=%d.%d.%d.%d\r\n"
                   "GW=%d.%d.%d.%d\r\n"
                   "DNS=%d.%d.%d.%d\r\n"
                   "DHCP=%d\r\n"
                   "BOOT=%d\r\n"
                   "REC=%d\r\n",
                   cfg->ip[0],      cfg->ip[1],      cfg->ip[2],      cfg->ip[3],
                   cfg->subnet[0],  cfg->subnet[1],  cfg->subnet[2],  cfg->subnet[3],
                   cfg->gateway[0], cfg->gateway[1], cfg->gateway[2], cfg->gateway[3],
                   cfg->dns[0],     cfg->dns[1],     cfg->dns[2],     cfg->dns[3],
                   cfg->dhcp_enable,
                   cfg->boot_counter,
                   cfg->recovery_mode);

    fr = f_write(&f, buf, (UINT)len, &bw);
    f_close(&f);

    if (fr != FR_OK || (int)bw != len)
    {
        printf("SD_WriteConfig: f_write failed %d bw=%u len=%d\r\n", fr, bw, len);
        return 0;
    }

    /* Remove old config, then rename TMP -> CONFIG.TXT */
    f_unlink(SD_CONFIG_PATH);           /* ignore error — may not exist yet */
    fr = f_rename("0:/CONFIG.TMP", SD_CONFIG_PATH);
    if (fr != FR_OK)
    {
        printf("SD_WriteConfig: f_rename failed %d\r\n", fr);
        return 0;
    }

    printf("SD_WriteConfig: OK  IP=%d.%d.%d.%d  BOOT=%d\r\n",
           cfg->ip[0], cfg->ip[1], cfg->ip[2], cfg->ip[3],
           cfg->boot_counter);
    return 1;
}
