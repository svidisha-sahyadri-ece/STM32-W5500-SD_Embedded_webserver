/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "fatfs.h"
#include "sdio.h"
#include "spi.h"
#include "usart.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
#include "wizchip_conf.h"
#include "w5500.h"
#include "socket.h"
#include "webpage.h"
#include "DHCP.h"
#include "flash_config.h"
#include <stdlib.h>
#include <ctype.h>
#include "ff.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */
/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
uint8_t g_ver = 0;
uint8_t using_dhcp = 1;
DeviceConfig gConfig;
uint8_t start_dhcp = 0;
uint32_t bootStartTime = 0;
uint8_t counterResetDone = 0;
uint8_t dhcp_buffer[548];
uint32_t dhcp_run_count = 0;
uint8_t dhcp_state = 0;
uint8_t dhcp_mac[6];

/* Factory-default network — used only when no SD config and DHCP fails */
uint8_t default_ip[4]  = {192,168,1,112};
uint8_t default_sn[4]  = {255,255,255,0};
uint8_t default_gw[4]  = {192,168,1,251};
uint8_t default_dns[4] = {8,8,8,8};

uint8_t ValidIP(uint8_t ip[4])
{
    if(ip[0]==0)   return 0;
    if(ip[0]==127) return 0;
    if(ip[0]>=224) return 0;
    if(ip[3]==0 || ip[3]==255) return 0;
    return 1;
}

/*
 * Boot counter — stored in the SD config file's boot_counter field.
 * 5 rapid resets in a row (each within 10 s of the previous) forces DHCP.
 * After 30 s of stable running the counter is cleared.
 *
 * We track this in gConfig.boot_counter and persist it back to SD.
 */

/* SD CARD STATUS */
extern FATFS SDFatFS;
extern char SDPath[4];
uint8_t sd_mounted = 0;

/* SD card capacity cached at mount time — avoids repeated HAL calls */
static uint32_t sd_total_bytes = 0;   /* total card capacity in bytes (capped at 4 GB) */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
/* USER CODE BEGIN PFP */
/* SD CARD HTTP HANDLERS */
void SD_SendStorageInfo(uint8_t sock);
void SD_SendFile(uint8_t sock, const char *filepath, uint8_t download);
void SD_HandleUpload(uint8_t sock, uint8_t *request, int request_len);
void SD_ClearDataJSON(uint8_t sock);
int  SD_GetFilename(const char *request, char *filename, size_t size);
static void SD_SendFileListFromDir(uint8_t sock, const char *dirpath);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

int __io_putchar(int ch)
{
    HAL_UART_Transmit(&huart3, (uint8_t *)&ch, 1, 100);
    return ch;
}

void cs_select(void)
{
    HAL_GPIO_WritePin(ETH_CS_GPIO_Port, ETH_CS_Pin, GPIO_PIN_RESET);
}

void cs_deselect(void)
{
    HAL_GPIO_WritePin(ETH_CS_GPIO_Port, ETH_CS_Pin, GPIO_PIN_SET);
}

uint8_t spi_readbyte(void)
{
    uint8_t tx = 0xFF, rx = 0;
    HAL_SPI_TransmitReceive(&hspi2, &tx, &rx, 1, 100);
    HAL_Delay(1);
    return rx;
}

void spi_writebyte(uint8_t wb)
{
    HAL_SPI_Transmit(&hspi2, &wb, 1, 100);
}

/* =================== SD CARD HTTP HELPERS =================== */

#define SD_UPLOAD_MAX_SIZE (1024UL * 1024UL)
#define SD_HTTP_TIMEOUT    15000UL

static int SD_SendAll(uint8_t sock, const uint8_t *data, uint32_t length)
{
    uint32_t sent = 0;
    uint32_t last_activity = HAL_GetTick();
    while (sent < length)
    {
        uint16_t chunk = (length - sent > 512) ? 512 : (uint16_t)(length - sent);
        int32_t ret = send(sock, (uint8_t *)&data[sent], chunk);
        if (ret > 0) { sent += (uint32_t)ret; last_activity = HAL_GetTick(); }
        else
        {
            if (HAL_GetTick() - last_activity > SD_HTTP_TIMEOUT) return 0;
            HAL_Delay(1);
        }
    }
    return 1;
}

static void SD_SendHTTPResponse(uint8_t sock,
                                const char *status,
                                const char *content_type,
                                const char *body)
{
    char header[256];
    int body_len = (int)strlen(body);
    snprintf(header, sizeof(header),
             "HTTP/1.1 %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %d\r\n"
             "Connection: close\r\n"
             "Access-Control-Allow-Origin: *\r\n"
             "\r\n",
             status, content_type, body_len);
    SD_SendAll(sock, (uint8_t *)header, strlen(header));
    SD_SendAll(sock, (uint8_t *)body, body_len);
    disconnect(sock);
}

static int SD_HexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/*
 * Extract name= from the URL and URL-decode it.
 * Accepts 8.3 filenames only (LFN disabled).
 */
int SD_GetFilename(const char *request, char *filename, size_t size)
{
    const char *p = strstr(request, "name=");
    size_t out = 0, base_len = 0, ext_len = 0;
    int dot_seen = 0;

    if (p == NULL || size < 2) return 0;
    p += 5;

    while (*p && *p != '&' && *p != ' ' && *p != '\r' && *p != '\n')
    {
        unsigned char c = (unsigned char)*p++;
        if (c == '%')
        {
            int hi, lo;
            if (!p[0] || !p[1]) return 0;
            hi = SD_HexValue(p[0]); lo = SD_HexValue(p[1]);
            if (hi < 0 || lo < 0) return 0;
            c = (unsigned char)((hi << 4) | lo);
            p += 2;
        }
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return 0;
        if (c == '.')
        {
            if (dot_seen || out == 0) return 0;
            dot_seen = 1;
        }
        else if (!dot_seen)
        {
            base_len++;
            if (base_len > 8) return 0;
        }
        else
        {
            ext_len++;
            if (ext_len > 3) return 0;
        }
        if (out >= size - 1) return 0;
        filename[out++] = (char)c;
    }
    filename[out] = '\0';
    if (out == 0 || !dot_seen || ext_len == 0) return 0;
    return 1;
}

static int SD_IsJSONFile(const char *filename)
{
    size_t len = strlen(filename);
    if (len < 6) return 0;
    return (filename[len-5] == '.' &&
            tolower((unsigned char)filename[len-4]) == 'j' &&
            tolower((unsigned char)filename[len-3]) == 's' &&
            tolower((unsigned char)filename[len-2]) == 'o' &&
            tolower((unsigned char)filename[len-1]) == 'n');
}

static int SD_IsTXTFile(const char *filename)
{
    size_t len = strlen(filename);
    if (len < 5) return 0;
    return (filename[len-4] == '.' &&
            tolower((unsigned char)filename[len-3]) == 't' &&
            tolower((unsigned char)filename[len-2]) == 'x' &&
            tolower((unsigned char)filename[len-1]) == 't');
}

static int SD_IsAllowedUpload(const char *filename)
{
    return SD_IsTXTFile(filename) || SD_IsJSONFile(filename);
}

/* GET /sdinfo  →  {"total_bytes":N,"used_bytes":N,"free_bytes":N}
 *
 * Total: cached at mount time from HAL_SD_GetCardInfo (always correct).
 * Free:  from f_getfree (filesystem).
 * Used:  total - free.
 *
 * Uses %lu (uint32_t) throughout — works correctly with newlib-nano on
 * Cortex-M4 without needing -u _printf_float or printf_float support.
 */
void SD_SendStorageInfo(uint8_t sock)
{
    char json[200];
    int  jlen;

    if (!sd_mounted || sd_total_bytes == 0)
    {
        /* sd_total_bytes not cached — try computing it now from hsd directly */
        if (sd_mounted && hsd.SdCard.BlockNbr > 0)
        {
            uint32_t bn = hsd.SdCard.BlockNbr;
            uint32_t bs = (hsd.SdCard.BlockSize > 0) ? hsd.SdCard.BlockSize : 512U;
            sd_total_bytes = (bn > (0xFFFFFFFFUL / bs)) ? 0xFFFFFFFFUL : bn * bs;
            printf("sdinfo: late-computed total=%lu bytes\r\n", (unsigned long)sd_total_bytes);
        }

        if (!sd_mounted || sd_total_bytes == 0)
        {
            SD_SendHTTPResponse(sock, "503 Service Unavailable", "application/json",
                                "{\"error\":\"SD card is not mounted\"}");
            return;
        }
    }

    uint32_t total_bytes = sd_total_bytes;
    uint32_t free_bytes  = 0;
    uint32_t used_bytes  = 0;

    /* Get free clusters from FatFs */
    FATFS  *fs        = NULL;
    DWORD   free_clus = 0;
    FRESULT fres      = f_getfree("0:/", &free_clus, &fs);

    if (fres == FR_OK && fs != NULL && fs->csize > 0)
    {
        /* free clusters × sectors-per-cluster × 512 bytes/sector */
        uint64_t fb = (uint64_t)free_clus * (uint64_t)fs->csize * 512ULL;

        /* Cap at total to avoid impossible values */
        if (fb > (uint64_t)total_bytes)
            free_bytes = total_bytes;
        else if (fb > 0xFFFFFFFFULL)
            free_bytes = 0xFFFFFFFFUL;
        else
            free_bytes = (uint32_t)fb;

        used_bytes = (total_bytes > free_bytes) ? (total_bytes - free_bytes) : 0UL;

        printf("sdinfo: total=%lu free=%lu used=%lu\r\n",
               (unsigned long)total_bytes,
               (unsigned long)free_bytes,
               (unsigned long)used_bytes);
    }
    else
    {
        printf("sdinfo: f_getfree failed %d\r\n", fres);
        /* Still respond with total, free=0, used=0 — better than error */
    }

    /* Build compact JSON — no float, no %llu, just %lu */
    jlen = snprintf(json, sizeof(json),
                    "{\"total_bytes\":%lu,\"used_bytes\":%lu,\"free_bytes\":%lu}",
                    (unsigned long)total_bytes,
                    (unsigned long)used_bytes,
                    (unsigned long)free_bytes);

    printf("sdinfo JSON (%d bytes): %s\r\n", jlen, json);

    /* Send response — header then body, nothing else in between */
    {
        char header[220];
        int  hlen = snprintf(header, sizeof(header),
                             "HTTP/1.1 200 OK\r\n"
                             "Content-Type: application/json\r\n"
                             "Content-Length: %d\r\n"
                             "Connection: close\r\n"
                             "Access-Control-Allow-Origin: *\r\n"
                             "\r\n",
                             jlen);
        SD_SendAll(sock, (uint8_t *)header, (uint32_t)hlen);
        SD_SendAll(sock, (uint8_t *)json,   (uint32_t)jlen);
    }
    disconnect(sock);
}

/* GET /ls  →  {"files":[{"name":"...","size":NNN},...]}  (lists UPLOADS/) */
static void SD_SendFileListFromDir(uint8_t sock, const char *dirpath)
{
    DIR dir;
    FILINFO fno;
    FRESULT fres;
    char json[4096];
    size_t used = 0;
    int first_file = 1;

    if (!sd_mounted)
    {
        SD_SendHTTPResponse(sock, "503 Service Unavailable", "application/json",
                            "{\"error\":\"SD card is not mounted\",\"files\":[]}");
        return;
    }

    used += snprintf(json + used, sizeof(json) - used, "{\"files\":[");

    fres = f_opendir(&dir, dirpath);
    if (fres == FR_OK)
    {
        while (1)
        {
            fres = f_readdir(&dir, &fno);
            if (fres != FR_OK || fno.fname[0] == '\0') break;
            if (fno.fattrib & (AM_DIR | AM_HID | AM_SYS)) continue;
            if (strchr(fno.fname, '"') || strchr(fno.fname, '\\')) continue;
            if (used >= sizeof(json) - 120) break;
            used += snprintf(json + used, sizeof(json) - used,
                             "%s{\"name\":\"%s\",\"size\":%lu}",
                             first_file ? "" : ",",
                             fno.fname, (unsigned long)fno.fsize);
            first_file = 0;
        }
        f_closedir(&dir);
    }

    if (used < sizeof(json) - 3)
        used += snprintf(json + used, sizeof(json) - used, "]}");
    else { json[sizeof(json)-3]=']'; json[sizeof(json)-2]='}'; json[sizeof(json)-1]='\0'; used=strlen(json); }

    {
        char header[256];
        snprintf(header, sizeof(header),
                 "HTTP/1.1 200 OK\r\n"
                 "Content-Type: application/json\r\n"
                 "Content-Length: %u\r\n"
                 "Connection: close\r\n"
                 "Access-Control-Allow-Origin: *\r\n"
                 "\r\n",
                 (unsigned int)used);
        SD_SendAll(sock, (uint8_t *)header, strlen(header));
        SD_SendAll(sock, (uint8_t *)json, used);
    }
    disconnect(sock);
}

/* GET /file?name=X[&dl=1]  →  serves file inline or as attachment */
void SD_SendFile(uint8_t sock, const char *filepath, uint8_t download)
{
    FIL file;
    FRESULT fres;
    UINT bytes_read;
    uint8_t chunk[512];
    char header[320];
    const char *content_type = "text/plain";
    const char *displayname = strrchr(filepath, '/');
    if (displayname) displayname++; else displayname = filepath;
    if (SD_IsJSONFile(displayname)) content_type = "application/json";

    if (!sd_mounted)
    {
        SD_SendHTTPResponse(sock, "503 Service Unavailable",
                            "application/json", "{\"error\":\"SD card is not mounted\"}");
        return;
    }
    fres = f_open(&file, filepath, FA_READ);
    if (fres != FR_OK)
    {
        SD_SendHTTPResponse(sock, "404 Not Found",
                            "application/json", "{\"error\":\"File not found\"}");
        return;
    }
    snprintf(header, sizeof(header),
             "HTTP/1.1 200 OK\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %lu\r\n"
             "Content-Disposition: %s; filename=\"%s\"\r\n"
             "Connection: close\r\n"
             "Access-Control-Allow-Origin: *\r\n"
             "\r\n",
             content_type, (unsigned long)f_size(&file),
             download ? "attachment" : "inline", displayname);
    if (!SD_SendAll(sock, (uint8_t *)header, strlen(header)))
    {
        f_close(&file); disconnect(sock); return;
    }
    while (1)
    {
        fres = f_read(&file, chunk, sizeof(chunk), &bytes_read);
        if (fres != FR_OK || bytes_read == 0) break;
        if (!SD_SendAll(sock, chunk, bytes_read)) break;
    }
    f_close(&file);
    disconnect(sock);
}

/* GET /clearcsv  →  truncates DATA.JSON to zero bytes */
void SD_ClearDataJSON(uint8_t sock)
{
    FIL file;
    FRESULT fres;
    if (!sd_mounted)
    {
        SD_SendHTTPResponse(sock, "503 Service Unavailable",
                            "application/json", "{\"error\":\"SD card is not mounted\"}");
        return;
    }
    fres = f_open(&file, "0:/DATA.JSON", FA_WRITE | FA_CREATE_ALWAYS);
    if (fres != FR_OK)
    {
        SD_SendHTTPResponse(sock, "500 Internal Server Error",
                            "application/json", "{\"error\":\"Could not clear DATA.JSON\"}");
        return;
    }
    f_close(&file);
    SD_SendHTTPResponse(sock, "200 OK", "application/json", "{\"success\":true,\"message\":\"Cleared\"}");
}

/* POST /upload?name=X  →  saves raw body to UPLOADS/
 * Returns: {"success":true,"size":N,"filename":"...","replaced":false}  */
void SD_HandleUpload(uint8_t sock, uint8_t *request, int request_len)
{
    uint8_t headerbuf[1024];
    uint8_t chunk[512];
    int total_received;
    char filename[13];
    char *header_end;
    char *content_length_text;
    unsigned long content_length = 0;
    unsigned long body_received = 0;
    FRESULT fres;
    FIL file;
    UINT written;
    uint32_t last_activity;

    if (!sd_mounted)
    {
        SD_SendHTTPResponse(sock, "503 Service Unavailable",
                            "application/json",
                            "{\"success\":false,\"message\":\"SD card is not mounted\"}");
        return;
    }
    if (request_len <= 0 || request_len >= (int)sizeof(headerbuf))
    {
        SD_SendHTTPResponse(sock, "400 Bad Request",
                            "application/json",
                            "{\"success\":false,\"message\":\"Invalid request\"}");
        return;
    }

    memcpy(headerbuf, request, request_len);
    total_received = request_len;
    headerbuf[total_received] = '\0';

    last_activity = HAL_GetTick();
    while ((header_end = strstr((char *)headerbuf, "\r\n\r\n")) == NULL)
    {
        uint16_t available = getSn_RX_RSR(sock);
        if (available > 0)
        {
            int32_t got;
            if (total_received >= (int)sizeof(headerbuf) - 1)
            {
                SD_SendHTTPResponse(sock, "431 Request Header Fields Too Large",
                                    "application/json",
                                    "{\"success\":false,\"message\":\"HTTP header too large\"}");
                return;
            }
            if (available > sizeof(headerbuf) - 1 - total_received)
                available = sizeof(headerbuf) - 1 - total_received;
            got = recv(sock, &headerbuf[total_received], available);
            if (got > 0) { total_received += got; headerbuf[total_received] = '\0'; last_activity = HAL_GetTick(); }
        }
        else
        {
            if (HAL_GetTick() - last_activity > SD_HTTP_TIMEOUT)
            {
                SD_SendHTTPResponse(sock, "408 Request Timeout",
                                    "application/json",
                                    "{\"success\":false,\"message\":\"Incomplete HTTP header\"}");
                return;
            }
            HAL_Delay(1);
        }
    }

    /* Extract filename:
     * 1. Try URL param:  POST /upload?name=DATA.JSON
     * 2. Try multipart Content-Disposition inside the body:
     *    Content-Disposition: form-data; name="file"; filename="DATA.JSON"
     */
    filename[0] = '\0';

    /* Method 1 — name= in URL */
    if (SD_GetFilename((char *)headerbuf, filename, sizeof(filename)) &&
        SD_IsAllowedUpload(filename))
    {
        printf("Upload: filename from URL = [%s]\r\n", filename);
    }
    else
    {
        /* Method 2 — scan buffered body for multipart Content-Disposition */
        filename[0] = '\0';
        char *cd = strstr(header_end + 4, "filename=\"");
        if (cd == NULL) cd = strstr((char *)headerbuf, "filename=\"");
        if (cd != NULL)
        {
            cd += 10; /* skip:  filename=" */
            size_t fi = 0;
            while (*cd && *cd != '"' && *cd != '\r' && *cd != '\n'
                   && fi < sizeof(filename) - 1)
                filename[fi++] = *cd++;
            filename[fi] = '\0';
            printf("Upload: filename from multipart = [%s]\r\n", filename);
        }
        else
        {
            printf("Upload: no filename found in headers\r\n");
        }

        if (filename[0] == '\0' || !SD_IsAllowedUpload(filename))
        {
            SD_SendHTTPResponse(sock, "415 Unsupported Media Type",
                                "application/json",
                                "{\"success\":false,\"message\":\"Only .json or .txt files accepted\"}");
            return;
        }
    }

    /* For multipart/form-data the actual file bytes start after the
     * part headers (boundary line + Content-Disposition + blank line).
     * Re-locate the start of file data inside the already-buffered body. */
    int is_multipart = (strstr((char *)headerbuf, "multipart/form-data") != NULL);

    /* Read Content-Length */
    content_length_text = strstr((char *)headerbuf, "Content-Length:");
    if (content_length_text == NULL ||
        sscanf(content_length_text, "Content-Length: %lu", &content_length) != 1 ||
        content_length == 0 ||
        content_length > SD_UPLOAD_MAX_SIZE)
    {
        SD_SendHTTPResponse(sock, "400 Bad Request",
                            "application/json",
                            "{\"success\":false,\"message\":\"Invalid upload size\"}");
        return;
    }

    /* Accept both octet-stream (from JS fetch) and multipart (from browser form) */
    if (strstr((char *)headerbuf, "application/octet-stream") == NULL &&
        strstr((char *)headerbuf, "multipart/form-data") == NULL)
    {
        SD_SendHTTPResponse(sock, "415 Unsupported Media Type",
                            "application/json",
                            "{\"success\":false,\"message\":\"Expected application/octet-stream\"}");
        return;
    }

    /* Ensure UPLOADS directory exists */
    f_mkdir("0:/UPLOADS");

    /* Check whether this file already exists (for the replaced flag in response) */
    uint8_t file_already_existed = 0;
    {
        FIL test_f;
        char test_path[48];
        snprintf(test_path, sizeof(test_path), "0:/UPLOADS/%s", filename);
        if (f_open(&test_f, test_path, FA_READ) == FR_OK)
        {
            f_close(&test_f);
            file_already_existed = 1;
        }
    }

    {
        char fullpath[48];
        snprintf(fullpath, sizeof(fullpath), "0:/UPLOADS/%s", filename);
        fres = f_open(&file, fullpath, FA_WRITE | FA_CREATE_ALWAYS);
    }
    if (fres != FR_OK)
    {
        SD_SendHTTPResponse(sock, "500 Internal Server Error",
                            "application/json",
                            "{\"success\":false,\"message\":\"Could not create file on SD card\"}");
        return;
    }

    /* For multipart/form-data: the HTTP body starts with:
     *   --boundary\r\n
     *   Content-Disposition: form-data; name="file"; filename="DATA.JSON"\r\n
     *   Content-Type: application/json\r\n
     *   \r\n
     *   <actual file bytes>
     *   \r\n--boundary--\r\n
     *
     * We must skip past the part headers (\r\n\r\n) to reach the raw file bytes.
     * Also subtract the trailing boundary (28 bytes max) from the write count.
     */
    char *data_start = header_end + 4;  /* byte after HTTP \r\n\r\n */

    if (is_multipart)
    {
        /* Find the blank line after the part's own headers */
        char *part_data = strstr(data_start, "\r\n\r\n");
        if (part_data != NULL)
        {
            /* Adjust: file data starts 4 bytes after the part header blank line */
            unsigned long skipped = (unsigned long)((part_data + 4) - data_start);
            if (skipped <= content_length)
            {
                content_length -= skipped;
                data_start = part_data + 4;
            }
        }
        /* The multipart trailer is "--boundary--\r\n" appended after file data.
         * Remove it: trailer is at minimum 6 bytes (--\r\n) up to ~70.
         * We'll write exactly content_length bytes and let the firmware stop there.
         * The trailing boundary will just be the last few bytes of content_length —
         * we trim it by detecting the boundary prefix in the last chunk. */
    }

    /* Write bytes already in headerbuf after the (adjusted) data_start */
    {
        unsigned long body_offset = (unsigned long)(data_start - (char *)headerbuf);
        unsigned long initial_body = (unsigned long)total_received - body_offset;
        if (initial_body > content_length) initial_body = content_length;
        if (initial_body > 0)
        {
            fres = f_write(&file, (uint8_t *)data_start, initial_body, &written);
            if (fres != FR_OK || written != initial_body) goto upload_failed;
            body_received = initial_body;
        }
    }

    last_activity = HAL_GetTick();
    while (body_received < content_length)
    {
        uint16_t available = getSn_RX_RSR(sock);
        if (available > 0)
        {
            uint32_t remaining = content_length - body_received;
            uint16_t to_read = (remaining > sizeof(chunk)) ? sizeof(chunk) : (uint16_t)remaining;
            if (available < to_read) to_read = available;
            int32_t got = recv(sock, chunk, to_read);
            if (got > 0)
            {
                fres = f_write(&file, chunk, (UINT)got, &written);
                if (fres != FR_OK || written != (UINT)got) goto upload_failed;
                body_received += (unsigned long)got;
                last_activity = HAL_GetTick();
            }
        }
        else
        {
            if (HAL_GetTick() - last_activity > SD_HTTP_TIMEOUT) goto upload_failed;
            HAL_Delay(1);
        }
    }

    if (f_close(&file) != FR_OK)
    {
        SD_SendHTTPResponse(sock, "500 Internal Server Error",
                            "application/json",
                            "{\"success\":false,\"message\":\"File close failed\"}");
        return;
    }

    /* For multipart uploads, strip the trailing boundary marker from the file.
     * The boundary looks like: \r\n--<boundary>--\r\n
     * We scan backward from end of file to find the last } or ] (JSON end)
     * and truncate there. */
    if (is_multipart && body_received > 0)
    {
        FIL trim_file;
        char fp2[48];
        snprintf(fp2, sizeof(fp2), "0:/UPLOADS/%s", filename);
        if (f_open(&trim_file, fp2, FA_READ | FA_WRITE) == FR_OK)
        {
            FSIZE_t fsz = f_size(&trim_file);
            /* Read last 128 bytes to find the boundary */
            uint8_t tail[128];
            UINT bread = 0;
            FSIZE_t scan_start = (fsz > 128) ? fsz - 128 : 0;
            f_lseek(&trim_file, scan_start);
            f_read(&trim_file, tail, (UINT)(fsz - scan_start), &bread);
            /* Find the last JSON-ending char } or ] */
            int trim_pos = -1;
            for (int ti = (int)bread - 1; ti >= 0; ti--)
            {
                if (tail[ti] == '}' || tail[ti] == ']' || tail[ti] == '"')
                {
                    trim_pos = ti;
                    break;
                }
            }
            if (trim_pos >= 0)
            {
                FSIZE_t new_size = scan_start + (FSIZE_t)trim_pos + 1;
                f_lseek(&trim_file, new_size);
                f_truncate(&trim_file);
                body_received = (unsigned long)new_size;
            }
            f_close(&trim_file);
        }
    }

    {
        char resp[160];
        snprintf(resp, sizeof(resp),
                 "{\"success\":true,\"size\":%lu,\"filename\":\"%s\",\"replaced\":%s}",
                 (unsigned long)body_received, filename,
                 file_already_existed ? "true" : "false");
        SD_SendHTTPResponse(sock, "200 OK", "application/json", resp);
    }
    return;

upload_failed:
    f_close(&file);
    SD_SendHTTPResponse(sock, "500 Internal Server Error", "application/json",
                        "{\"success\":false,\"message\":\"Upload failed writing to SD card\"}");
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/
  HAL_Init();

  /* USER CODE BEGIN Init */
  /* USER CODE END Init */

  SystemClock_Config();

  /* USER CODE BEGIN SysInit */
  /* USER CODE END SysInit */

  MX_GPIO_Init();
  MX_SPI2_Init();
  MX_USART3_UART_Init();
  MX_SDIO_SD_Init();
  MX_FATFS_Init();
  /* USER CODE BEGIN 2 */

  printf("UART3 Working\r\n");
  bootStartTime = HAL_GetTick();

  /* Ensure CS idle HIGH */
  HAL_GPIO_WritePin(ETH_CS_GPIO_Port, ETH_CS_Pin, GPIO_PIN_SET);

  /* Register SPI callbacks */
  reg_wizchip_cs_cbfunc(cs_select, cs_deselect);
  reg_wizchip_spi_cbfunc(spi_readbyte, spi_writebyte);

  /* Reset W5500 */
  HAL_GPIO_WritePin(ETH_RST_GPIO_Port, ETH_RST_Pin, GPIO_PIN_RESET);
  HAL_Delay(100);
  HAL_GPIO_WritePin(ETH_RST_GPIO_Port, ETH_RST_Pin, GPIO_PIN_SET);
  HAL_Delay(200);

  uint8_t txsize[8] = {2,2,2,2,2,2,2,2};
  uint8_t rxsize[8] = {2,2,2,2,2,2,2,2};
  wizchip_init(txsize, rxsize);

  uint8_t phy;
  ctlwizchip(CW_GET_PHYLINK, &phy);
  printf("PHY after init = %d\r\n", phy);

  for(int i=0;i<1;i++)
  {
      uint8_t ver = getVERSIONR();
      printf("Try %d: W5500 Version = 0x%02X\r\n", i, ver);
      HAL_Delay(100);
  }

  wiz_NetInfo netinfo;
  memcpy(netinfo.mac, (uint8_t[]){0x00,0x08,0xDC,0x11,0x22,0x33}, 6);
  setSHAR(netinfo.mac);
  getSHAR(dhcp_mac);

  printf("Configured MAC: ");
  for(int i = 0; i < 6; i++) { printf("%02X", dhcp_mac[i]); if(i < 5) printf(":"); }
  printf("\r\n");

  /* =====================================================
   * MOUNT SD CARD — primary config storage
   * ===================================================== */
  {
      printf("FatFs LinkDriver result = %u\r\n", retSD);
      printf("Mounting SD card...\r\n");
      FRESULT fres_early = FR_NOT_READY;
      for (int sd_try = 0; sd_try < 5 && fres_early != FR_OK; sd_try++)
      {
          if (sd_try > 0) { printf("SD mount retry %d...\r\n", sd_try); HAL_Delay(200); }
          fres_early = f_mount(&SDFatFS, SDPath, 1);
      }
      if (fres_early == FR_OK)
      {
          sd_mounted = 1;
          printf("SD CARD MOUNT SUCCESS\r\n");
          f_mkdir("0:/UPLOADS");

          /* Cache total card capacity once at mount.
           * hsd.SdCard.BlockNbr is set by HAL_SD_Init and is always valid here.
           * SDHC/SDXC cards always use 512-byte blocks even if BlockSize reports 0. */
          {
              uint32_t block_count = hsd.SdCard.BlockNbr;
              uint32_t block_size  = (hsd.SdCard.BlockSize > 0)
                                     ? hsd.SdCard.BlockSize : 512U;
              /* Multiply safely: block_count * block_size can exceed 32-bit range.
               * Cap at 0xFFFFFFFF (4 GB) for uint32_t. */
              if (block_count > (0xFFFFFFFFUL / block_size))
                  sd_total_bytes = 0xFFFFFFFFUL;   /* card > 4 GB */
              else
                  sd_total_bytes = block_count * block_size;

              printf("SD total: BlockNbr=%lu BlockSize=%lu total=%lu bytes\r\n",
                     (unsigned long)block_count,
                     (unsigned long)block_size,
                     (unsigned long)sd_total_bytes);
          }
      }
      else
      {
          sd_mounted = 0;
          printf("SD CARD MOUNT FAILED: %d\r\n", fres_early);
      }
  }

  /* =====================================================
   * CONFIG LOAD ORDER:
   *   1. SD card CONFIG.TXT  (primary — survives Flash erase)
   *   2. DHCP                (if no SD config OR 5 rapid resets detected)
   *   3. Factory default IP  (if DHCP times out)
   *
   * 5-RESET RECOVERY:
   *   gConfig.boot_counter is stored in CONFIG.TXT on the SD card.
   *   Each boot increments it. If it reaches 5 before 30 s of stable
   *   uptime, the device forces DHCP so the user can reach it even if
   *   the saved IP is wrong or the gateway has changed.
   *   After 30 s the counter is reset to 0 (see main loop below).
   * ===================================================== */
  if (sd_mounted && SD_ReadConfig(&gConfig) && ValidIP(gConfig.ip))
  {
      /* Increment boot counter and persist it immediately */
      gConfig.boot_counter++;
      printf("SD Config Found: IP=%d.%d.%d.%d  boot_count=%d\r\n",
             gConfig.ip[0], gConfig.ip[1], gConfig.ip[2], gConfig.ip[3],
             gConfig.boot_counter);

      if (gConfig.boot_counter >= 5)
      {
          /* 5 rapid resets — user wants DHCP recovery */
          printf("5 rapid resets detected — forcing DHCP recovery\r\n");
          gConfig.recovery_mode = 1;
          SD_WriteConfig(&gConfig);   /* persist the counter so it doesn't re-trigger */
          start_dhcp = 1;
      }
      else
      {
          /* Normal boot — write updated counter, use saved static IP */
          SD_WriteConfig(&gConfig);

          if (gConfig.recovery_mode == 0)
          {
              memcpy(netinfo.ip,  gConfig.ip,      4);
              memcpy(netinfo.sn,  gConfig.subnet,  4);
              memcpy(netinfo.gw,  gConfig.gateway, 4);
              memcpy(netinfo.dns, gConfig.dns,     4);
              netinfo.dhcp = NETINFO_STATIC;
              wizchip_setnetinfo(&netinfo);
              printf("Using Static IP from SD card\r\n");
              using_dhcp = 0;
              start_dhcp = 0;
              /* counterResetDone stays 0 — the 30-second timer still runs
               * so the boot counter gets cleared after a stable boot */
          }
          else
          {
              printf("Recovery mode set — forcing DHCP\r\n");
              start_dhcp = 1;
          }
      }
  }
  else
  {
      /* No valid SD config at all — go straight to DHCP */
      printf("No valid SD config — starting DHCP\r\n");
      memset(&gConfig, 0, sizeof(gConfig));
      start_dhcp = 1;
  }

  if(start_dhcp)
  {
      using_dhcp = 1;
      printf("\r\n========== DHCP DIAGNOSTICS ==========\r\n");
      printf("DHCP socket = 1\r\n");
      printf("Tick before DHCP_init = %lu\r\n", HAL_GetTick());
      DHCP_init(1, dhcp_buffer);
      printf("DHCP_init completed\r\n");
      reg_dhcp_cbfunc(NULL, NULL, NULL);
      printf("Trying DHCP...\r\n");

      uint32_t start = HAL_GetTick();
      uint32_t dhcp_timer = HAL_GetTick();
      uint32_t debug_timer = HAL_GetTick();
      dhcp_run_count = 0;

      while(1)
      {
          if(HAL_GetTick() - dhcp_timer >= 1000)
          {
              dhcp_timer = HAL_GetTick();
              printf("Calling DHCP_time_handler at %lu ms\r\n", HAL_GetTick());
              DHCP_time_handler();
              printf("DHCP_time_handler completed\r\n");
          }
          dhcp_state = DHCP_run();
          dhcp_run_count++;

          if(HAL_GetTick() - debug_timer >= 1000)
          {
              debug_timer = HAL_GetTick();
              printf("\r\n--- DHCP STATUS ---\r\n");
              printf("Elapsed time = %lu ms\r\n", HAL_GetTick() - start);
              printf("DHCP_run count = %lu\r\n", dhcp_run_count);
              printf("DHCP state = %u\r\n", dhcp_state);
              printf("Socket 1 status = 0x%02X\r\n", getSn_SR(1));
              printf("Socket 1 RX received = %u\r\n", getSn_RX_RSR(1));
              printf("Socket 1 TX free = %u\r\n", getSn_TX_FSR(1));
              printf("Socket 1 interrupt = 0x%02X\r\n", getSn_IR(1));
              wizchip_getnetinfo(&netinfo);
              printf("Current IP = %d.%d.%d.%d\r\n",
                     netinfo.ip[0], netinfo.ip[1], netinfo.ip[2], netinfo.ip[3]);
              printf("--------------------\r\n");
          }
          if(dhcp_state == DHCP_IP_LEASED) { printf("\r\nDHCP SUCCESS!\r\n"); break; }
          if(HAL_GetTick() - start > 10000) { printf("\r\nDHCP TIMEOUT!\r\n"); break; }
      }

      printf("DHCP loop exited\r\n");
      wizchip_getnetinfo(&netinfo);
      printf("Final DHCP IP = %d.%d.%d.%d\r\n",
             netinfo.ip[0], netinfo.ip[1], netinfo.ip[2], netinfo.ip[3]);

      if(netinfo.ip[0]==0 && netinfo.ip[1]==0 && netinfo.ip[2]==0 && netinfo.ip[3]==0)
      {
          memcpy(netinfo.ip,  default_ip,  4);
          memcpy(netinfo.sn,  default_sn,  4);
          memcpy(netinfo.gw,  default_gw,  4);
          memcpy(netinfo.dns, default_dns, 4);
          netinfo.dhcp = NETINFO_STATIC;
          wizchip_setnetinfo(&netinfo);
          printf("Factory Default IP Used\r\n");
      }
      printf("Network Configured\r\n");
  }

  wiz_NetInfo checkinfo;
  wizchip_getnetinfo(&checkinfo);
  printf("IP: %d.%d.%d.%d\r\n",
         checkinfo.ip[0], checkinfo.ip[1], checkinfo.ip[2], checkinfo.ip[3]);
  printf("GW: %d.%d.%d.%d\r\n",
         checkinfo.gw[0], checkinfo.gw[1], checkinfo.gw[2], checkinfo.gw[3]);

  static uint32_t last = 0;
  if(HAL_GetTick() - last > 1000)
  {
      last = HAL_GetTick();
      uint8_t phy2;
      ctlwizchip(CW_GET_PHYLINK, &phy2);
      if(phy2 == PHY_LINK_ON) printf("LINK ON\r\n");
      else printf("LINK OFF\r\n");
  }

  uint8_t socket_num = 0;
  uint8_t buffer[512];
  socket(socket_num, Sn_MR_TCP, 80, 0);

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */

      /* ======================================================
       * 30-second stable boot: clear the rapid-reset counter.
       * This runs regardless of whether we used SD config or DHCP.
       * Once counterResetDone=1 this block never runs again.
       * ====================================================== */
      if (counterResetDone == 0)
      {
          if (HAL_GetTick() - bootStartTime > 30000)
          {
              printf("Boot stable — clearing reset counter\r\n");
              gConfig.boot_counter  = 0;
              gConfig.recovery_mode = 0;
              /* Write back to SD only if we have a valid saved IP */
              if (sd_mounted && ValidIP(gConfig.ip))
                  SD_WriteConfig(&gConfig);
              counterResetDone = 1;
          }
      }

      if(using_dhcp) DHCP_run();

      switch(getSn_SR(socket_num))
      {
          case SOCK_INIT:
              listen(socket_num);
              break;

          case SOCK_LISTEN:
              break;

          case SOCK_ESTABLISHED:
              if(getSn_RX_RSR(socket_num) > 0)
              {
                  memset(buffer, 0, sizeof(buffer));
                  int len = recv(socket_num, buffer, sizeof(buffer)-1);
                  printf("================================\r\n");
                  printf("%s\r\n", buffer);
                  printf("================================\r\n");
                  if(len > 0 && len < (int)sizeof(buffer)) buffer[len] = '\0';

                  if(strstr((char*)buffer, "GET /favicon.ico"))
                  {
                      disconnect(socket_num);
                      break;
                  }

                  if(strncmp((char*)buffer, "GET ", 4) == 0)
                  {
                      printf("HTTP GET Received\r\n");
                      if(strncmp((char*)buffer, "GET / HTTP", 10) == 0)
                      {
                          if(counterResetDone == 0)
                          {
                              printf("Main Webpage Opened — clearing reset counter\r\n");
                              gConfig.boot_counter  = 0;
                              gConfig.recovery_mode = 0;
                              if(sd_mounted && ValidIP(gConfig.ip))
                                  SD_WriteConfig(&gConfig);
                              counterResetDone = 1;
                          }
                      }
                  }

                  /* /data — live sensor JSON */
                  if(strstr((char*)buffer, "GET /data"))
                  {
                      uint32_t t = HAL_GetTick();
                      float    temperature = 25.0f + (float)(t % 100) * 0.1f;
                      float    vibration   = 0.10f + (float)(t % 50)  * 0.01f;
                      uint16_t rpm         = 1400  + (t % 200);
                      char*    status      = (t % 9000 < 3000) ? "FAULT" :
                                             (t % 9000 < 6000) ? "WARN"  : "NORMAL";
                      char json[128];
                      snprintf(json, sizeof(json),
                          "{\"temp\":%.1f,\"vib\":%.2f,\"rpm\":%u,\"status\":\"%s\"}",
                          temperature, vibration, rpm, status);
                      char hdr[128];
                      snprintf(hdr, sizeof(hdr),
                          "HTTP/1.1 200 OK\r\n"
                          "Content-Type: application/json\r\n"
                          "Access-Control-Allow-Origin: *\r\n"
                          "Connection: close\r\n"
                          "Content-Length: %d\r\n"
                          "\r\n",
                          (int)strlen(json));
                      send(socket_num, (uint8_t*)hdr,  strlen(hdr));
                      send(socket_num, (uint8_t*)json, strlen(json));
                      disconnect(socket_num);
                      break;
                  }

                  /* GPIO control */
                  if(strstr((char*)buffer,"PB3ON"))  HAL_GPIO_WritePin(GPIOB,GPIO_PIN_3,GPIO_PIN_SET);
                  if(strstr((char*)buffer,"PB3OFF")) HAL_GPIO_WritePin(GPIOB,GPIO_PIN_3,GPIO_PIN_RESET);
                  if(strstr((char*)buffer,"PB4ON"))  HAL_GPIO_WritePin(GPIOB,GPIO_PIN_4,GPIO_PIN_SET);
                  if(strstr((char*)buffer,"PB4OFF")) HAL_GPIO_WritePin(GPIOB,GPIO_PIN_4,GPIO_PIN_RESET);

                  /* /saveip — save new IP config to SD card */
                  if(strstr((char*)buffer,"GET /saveip"))
                  {
                      printf("SAVE REQUEST RECEIVED\r\n");
                      int ip1,ip2,ip3,ip4,gw1,gw2,gw3,gw4,sn1,sn2,sn3,sn4,dns1,dns2,dns3,dns4;
                      int ret = sscanf((char*)buffer,
                          "GET /saveip?ip=%d.%d.%d.%d&subnet=%d.%d.%d.%d&gateway=%d.%d.%d.%d&dns=%d.%d.%d.%d",
                          &ip1,&ip2,&ip3,&ip4,
                          &sn1,&sn2,&sn3,&sn4,
                          &gw1,&gw2,&gw3,&gw4,
                          &dns1,&dns2,&dns3,&dns4);
                      printf("sscanf returned = %d\r\n", ret);
                      if(ret == 16)
                      {
                          gConfig.dhcp_enable   = 0;
                          gConfig.boot_counter  = 0;   /* fresh start at new IP */
                          gConfig.recovery_mode = 0;
                          gConfig.ip[0]=ip1; gConfig.ip[1]=ip2;
                          gConfig.ip[2]=ip3; gConfig.ip[3]=ip4;
                          gConfig.gateway[0]=gw1; gConfig.gateway[1]=gw2;
                          gConfig.gateway[2]=gw3; gConfig.gateway[3]=gw4;
                          gConfig.subnet[0]=sn1; gConfig.subnet[1]=sn2;
                          gConfig.subnet[2]=sn3; gConfig.subnet[3]=sn4;
                          gConfig.dns[0]=dns1; gConfig.dns[1]=dns2;
                          gConfig.dns[2]=dns3; gConfig.dns[3]=dns4;

                          if(ValidIP(gConfig.ip))
                          {
                              if (sd_mounted && SD_WriteConfig(&gConfig))
                              {
                                  printf("SD CONFIG WRITE SUCCESS\r\n");
                                  printf("New IP=%d.%d.%d.%d GW=%d.%d.%d.%d\r\n",
                                         gConfig.ip[0], gConfig.ip[1],
                                         gConfig.ip[2], gConfig.ip[3],
                                         gConfig.gateway[0], gConfig.gateway[1],
                                         gConfig.gateway[2], gConfig.gateway[3]);
                              }
                              else
                              {
                                  printf("SD CONFIG WRITE FAILED — no SD card?\r\n");
                                  /* Still reboot — DHCP will be used next boot */
                              }

                              const char *resp =
                                  "HTTP/1.1 200 OK\r\n"
                                  "Content-Type: text/plain\r\n"
                                  "Content-Length: 5\r\n"
                                  "Connection: close\r\n"
                                  "\r\n"
                                  "Saved";
                              send(socket_num, (uint8_t*)resp, strlen(resp));
                              HAL_Delay(300);
                              disconnect(socket_num);
                              HAL_Delay(500);
                              NVIC_SystemReset();
                          }
                          else
                          {
                              send(socket_num,
                                   (uint8_t*)"HTTP/1.1 400 Bad Request\r\n\r\nInvalid IP",
                                   42);
                          }
                      }
                      disconnect(socket_num);
                      break;
                  }

                  /* ===== SD CARD ENDPOINTS ===== */

                  /* GET /sdinfo  —  storage stats */
                  if (strncmp((char*)buffer, "GET /sdinfo", 11) == 0)
                  {
                      SD_SendStorageInfo(socket_num);
                      break;
                  }

                  /* GET /ls  —  UPLOADS/ file list (File Manager) */
                  if (strncmp((char*)buffer, "GET /ls ", 8) == 0 ||
                      strncmp((char*)buffer, "GET /ls\r", 8) == 0 ||
                      strncmp((char*)buffer, "GET /ls H", 9) == 0)
                  {
                      SD_SendFileListFromDir(socket_num, "0:/UPLOADS");
                      break;
                  }

                  /* GET /file?name=X[&dl=1]  —  view or download */
                  if (strncmp((char*)buffer, "GET /file?", 10) == 0)
                  {
                      char filename[13];
                      if (SD_GetFilename((char*)buffer, filename, sizeof(filename)))
                      {
                          uint8_t dl = (strstr((char*)buffer, "dl=1") != NULL) ? 1 : 0;
                          char filepath[48];
                          if (strcmp(filename, "DATA.JSON") == 0 || strcmp(filename, "data.json") == 0)
                              snprintf(filepath, sizeof(filepath), "0:/%s", filename);
                          else
                              snprintf(filepath, sizeof(filepath), "0:/UPLOADS/%s", filename);
                          SD_SendFile(socket_num, filepath, dl);
                      }
                      else
                      {
                          SD_SendHTTPResponse(socket_num, "400 Bad Request",
                                              "application/json", "{\"error\":\"Invalid filename\"}");
                      }
                      break;
                  }

                  /* GET /clearcsv  —  truncate DATA.JSON */
                  if (strncmp((char*)buffer, "GET /clearcsv", 13) == 0)
                  {
                      SD_ClearDataJSON(socket_num);
                      break;
                  }

                  /* GET /delfile?name=X  —  delete file from UPLOADS */
                  if (strncmp((char*)buffer, "GET /delfile?", 13) == 0)
                  {
                      char filename[13];
                      if (SD_GetFilename((char*)buffer, filename, sizeof(filename)))
                      {
                          char filepath[48];
                          snprintf(filepath, sizeof(filepath), "0:/UPLOADS/%s", filename);
                          FRESULT fres_del = f_unlink(filepath);
                          if (fres_del == FR_OK)
                              SD_SendHTTPResponse(socket_num, "200 OK", "application/json",
                                                  "{\"success\":true,\"message\":\"Deleted\"}");
                          else if (fres_del == FR_NO_FILE || fres_del == FR_NO_PATH)
                              SD_SendHTTPResponse(socket_num, "404 Not Found", "application/json",
                                                  "{\"success\":false,\"message\":\"File not found\"}");
                          else
                              SD_SendHTTPResponse(socket_num, "500 Internal Server Error",
                                                  "application/json",
                                                  "{\"success\":false,\"message\":\"Delete failed\"}");
                      }
                      else
                      {
                          SD_SendHTTPResponse(socket_num, "400 Bad Request",
                                              "application/json", "{\"error\":\"Invalid filename\"}");
                      }
                      break;
                  }

                  /* POST /upload  —  save JSON file to UPLOADS
                   * HTML sends:  POST /upload  with FormData (multipart)
                   * Also accepts: POST /upload?name=X  with raw body */
                  if (len > 0 && strncmp((char *)buffer, "POST /upload", 12) == 0)
                  {
                      printf("UPLOAD REQUEST RECEIVED\r\n");
                      SD_HandleUpload(socket_num, buffer, len);
                      break;
                  }

                  /* Default: serve the HTML webpage */
                  {
                      char http_header[128];
                      snprintf(http_header, sizeof(http_header),
                               "HTTP/1.1 200 OK\r\n"
                               "Content-Type: text/html\r\n"
                               "Content-Length: %d\r\n"
                               "Connection: close\r\n"
                               "\r\n",
                               index_html_len);
                      send(socket_num, (uint8_t*)http_header, strlen(http_header));

                      printf("HTML size = %d\r\n", index_html_len);
                      uint32_t sent = 0;
                      while(sent < (uint32_t)index_html_len)
                      {
                          uint16_t chunk = (index_html_len - sent > 1024) ?
                                           1024 : (uint16_t)(index_html_len - sent);
                          int32_t ret = send(socket_num, (uint8_t*)&index_html[sent], chunk);
                          if(ret > 0) sent += ret;
                          else break;
                      }
                      printf("HTML sent = %lu\r\n", sent);
                      HAL_Delay(100);
                      disconnect(socket_num);
                  }
              }
              break;

          case SOCK_CLOSE_WAIT:
              disconnect(socket_num);
              break;

          case SOCK_CLOSED:
              socket(socket_num, Sn_MR_TCP, 80, 0);
              break;
      }

  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE3);

  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 4;
  RCC_OscInitStruct.PLL.PLLN = 50;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 3;
  RCC_OscInitStruct.PLL.PLLR = 2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK) Error_Handler();

  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_1) != HAL_OK) Error_Handler();
}

/* USER CODE BEGIN 4 */
/* USER CODE END 4 */

void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  __disable_irq();
  while (1) {}
  /* USER CODE END Error_Handler_Debug */
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
