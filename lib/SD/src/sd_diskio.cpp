// Copyright 2015-2016 Espressif Systems (Shanghai) PTE LTD
// Project V-Book hardened SPI SD driver override:
//   1. Fixes Arduino-ESP32 3.3.7 sdWriteSector() checking impossible 0x0A/0x0C tokens
//      instead of SD SPI Spec 0x05 (accepted) / 0x0B (CRC error) / 0x0D (write error),
//      which previously returned true on rejected writes and silently corrupted FAT32.
//   2. Fixes sdWait() to wait strictly for MISO == 0xFF (not resp > 0x00), increases
//      busy timeout to 2000ms for MicroSD NAND GC pauses, and yields periodically.
//   3. Enforces mandatory 8 trailing clocks after CS HIGH (SD SPI Spec 7.2.1) and
//      waits for post-write busy completion while CS is LOW before SEND_STATUS.
//   4. Forces pure single-sector CMD17 / CMD24 for all FatFs & raw reads/writes
//      (eliminating CMD18/CMD25 multi-block state machine hazards) with automatic
//      SPI frequency step-down on CRC retry and internal SRAM alignment/PSRAM bounce.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Disable the automatic pin remapping of the API calls in this file
#define ARDUINO_CORE_BUILD

#include "sd_diskio.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp32-hal-periman.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <atomic>
#include <cstring>

extern "C" {
#include "ff.h"
#include "diskio.h"
#if ESP_IDF_VERSION_MAJOR > 3
#include "diskio_impl.h"
#endif
#include "esp_vfs_fat.h"
char CRC7(const char *data, int length);
unsigned short CRC16(const char *data, int length);
}

typedef enum {
  GO_IDLE_STATE = 0,
  SEND_OP_COND = 1,
  SEND_CID = 2,
  SEND_RELATIVE_ADDR = 3,
  SEND_SWITCH_FUNC = 6,
  SEND_IF_COND = 8,
  SEND_CSD = 9,
  STOP_TRANSMISSION = 12,
  SEND_STATUS = 13,
  SET_BLOCKLEN = 16,
  READ_BLOCK_SINGLE = 17,
  READ_BLOCK_MULTIPLE = 18,
  SEND_NUM_WR_BLOCKS = 22,
  SET_WR_BLK_ERASE_COUNT = 23,
  WRITE_BLOCK_SINGLE = 24,
  WRITE_BLOCK_MULTIPLE = 25,
  APP_OP_COND = 41,
  APP_CLR_CARD_DETECT = 42,
  APP_CMD = 55,
  READ_OCR = 58,
  CRC_ON_OFF = 59
} ardu_sdcard_command_t;

typedef struct {
  uint8_t ssPin;
  SPIClass *spi;
  int frequency;
  char *base_path;
  sdcard_type_t type;
  unsigned long sectors;
  bool supports_crc;
  int status;
  uint8_t *bounce; // 512B 4-byte-aligned internal SRAM bounce buffer for PSRAM/unaligned callers
} ardu_sdcard_t;

static ardu_sdcard_t *s_cards[FF_VOLUMES] = {NULL};

static std::atomic<uint32_t> s_readRetries{0};
static std::atomic<uint32_t> s_readErrors{0};
static std::atomic<uint32_t> s_writeRetries{0};
static std::atomic<uint32_t> s_writeErrors{0};

static constexpr int kSdSelectTimeoutMs = 1500;
static constexpr int kSdReadTimeoutMs   = 1000;
static constexpr int kSdWriteBusyMs     = 2000;
static constexpr int kSdMaxRetries      = 4;

#if ARDUHAL_LOG_LEVEL >= ARDUHAL_LOG_LEVEL_ERROR
const char *fferr2str[] = {
  "(0) Succeeded",
  "(1) A hard error occurred in the low level disk I/O layer",
  "(2) Assertion failed",
  "(3) The physical drive cannot work",
  "(4) Could not find the file",
  "(5) Could not find the path",
  "(6) The path name format is invalid",
  "(7) Access denied due to prohibited access or directory full",
  "(8) Access denied due to prohibited access",
  "(9) The file/directory object is invalid",
  "(10) The physical drive is write protected",
  "(11) The logical drive number is invalid",
  "(12) The volume has no work area",
  "(13) There is no valid FAT volume",
  "(14) The f_mkfs() aborted due to any problem",
  "(15) Could not get a grant to access the volume within defined period",
  "(16) The operation is rejected according to the file sharing policy",
  "(17) LFN working buffer could not be allocated",
  "(18) Number of open files > FF_FS_LOCK",
  "(19) Given parameter is invalid"
};
#endif

static inline bool needsSramBounce(const void *ptr) {
  if (!ptr) {
    return false;
  }
  return esp_ptr_external_ram(ptr) || ((((uintptr_t)ptr) & 3u) != 0);
}

static void sdStepDownClock(ardu_sdcard_t *card, const char *reason) {
  if (!card || card->frequency <= 2000000) {
    return;
  }
  const int prevFreq = card->frequency;
  if (card->frequency > 4000000) {
    card->frequency = 4000000;
  } else {
    card->frequency = 2000000;
  }
  log_w("[SD-Fixed] Stepping SPI clock down %dHz -> %dHz (%s)", prevFreq, card->frequency, reason ? reason : "retry");
  // Re-open active SPI transaction at the lower clock divider immediately
  card->spi->endTransaction();
  card->spi->beginTransaction(SPISettings(card->frequency, MSBFIRST, SPI_MODE0));
}

/*
 * SD SPI
 * */

bool sdWait(uint8_t pdrv, int timeout) {
  SPIClass *spi = s_cards[pdrv]->spi;
  uint8_t resp = spi->transfer(0xFF);
  if (resp == 0xFF) {
    return true;
  }

  uint32_t start = millis();
  uint32_t lastYield = start;
  while (true) {
    resp = spi->transfer(0xFF);
    if (resp == 0xFF) {
      return true;
    }
    uint32_t now = millis();
    if ((now - start) >= (uint32_t)timeout) {
      break;
    }
    if ((now - lastYield) >= 15) {
      vTaskDelay(1);
      lastYield = millis();
    }
  }

  log_w("[SD-Fixed] sdWait timeout (%dms, last=0x%02x)", timeout, resp);
  return false;
}

void sdStop(uint8_t pdrv) {
  s_cards[pdrv]->spi->write(0xFD);
}

void sdDeselectCard(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  digitalWrite(card->ssPin, HIGH);
  // SD SPI Spec 7.2.1: 8 trailing idle clocks with CS HIGH so card releases MISO to Hi-Z
  card->spi->transfer(0xFF);
}

bool sdSelectCard(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  digitalWrite(card->ssPin, LOW);
  bool s = sdWait(pdrv, kSdSelectTimeoutMs);
  if (!s) {
    log_e("[SD-Fixed] Select Failed (busy timeout)");
    sdDeselectCard(pdrv);
    return false;
  }
  return true;
}

char sdCommand(uint8_t pdrv, char cmd, unsigned int arg, unsigned int *resp) {
  uint8_t token = 0xFF;
  ardu_sdcard_t *card = s_cards[pdrv];

  for (int f = 0; f < 3; f++) {
    if (cmd == SEND_NUM_WR_BLOCKS || cmd == SET_WR_BLK_ERASE_COUNT || cmd == APP_OP_COND || cmd == APP_CLR_CARD_DETECT) {
      token = (uint8_t)sdCommand(pdrv, APP_CMD, 0, NULL);
      sdDeselectCard(pdrv);
      if (token > 1) {
        break;
      }
      if (!sdSelectCard(pdrv)) {
        token = 0xFF;
        break;
      }
    }

    char cmdPacket[7];
    cmdPacket[0] = (char)(cmd | 0x40);
    cmdPacket[1] = (char)(arg >> 24);
    cmdPacket[2] = (char)(arg >> 16);
    cmdPacket[3] = (char)(arg >> 8);
    cmdPacket[4] = (char)arg;
    if (card->supports_crc || cmd == GO_IDLE_STATE || cmd == SEND_IF_COND) {
      cmdPacket[5] = (char)((CRC7(cmdPacket, 5) << 1) | 0x01);
    } else {
      cmdPacket[5] = 0x01;
    }
    cmdPacket[6] = (char)0xFF;

    card->spi->writeBytes((uint8_t *)cmdPacket, (cmd == STOP_TRANSMISSION) ? 7 : 6);

    token = 0xFF;
    for (int i = 0; i < 16; i++) {
      token = card->spi->transfer(0xFF);
      if (!(token & 0x80)) {
        break;
      }
    }

    if (token == 0xFF) {
      log_w("[SD-Fixed] no token received cmd=%u try=%d", (unsigned)cmd, f + 1);
      sdDeselectCard(pdrv);
      vTaskDelay(pdMS_TO_TICKS(15));
      if (!sdSelectCard(pdrv)) {
        token = 0xFF;
        break;
      }
      continue;
    } else if (token & 0x08) {
      log_w("[SD-Fixed] cmd CRC error cmd=%u r1=0x%02x try=%d", (unsigned)cmd, token, f + 1);
      sdDeselectCard(pdrv);
      vTaskDelay(pdMS_TO_TICKS(15));
      if (!sdSelectCard(pdrv)) {
        token = 0xFF;
        break;
      }
      continue;
    } else if (token > 1) {
      log_w("[SD-Fixed] token error cmd=%u r1=0x%02x", (unsigned)cmd, token);
      break;
    }

    // Always clock out full response length even when resp == NULL
    if (cmd == SEND_STATUS) {
      uint8_t r2 = card->spi->transfer(0xFF);
      if (resp) {
        *resp = r2;
      }
    } else if (cmd == SEND_IF_COND || cmd == READ_OCR) {
      uint32_t r3 = card->spi->transfer32(0xFFFFFFFF);
      if (resp) {
        *resp = r3;
      }
    }

    break;
  }

  return (char)token;
}

bool sdReadBytes(uint8_t pdrv, char *buffer, int length) {
  uint8_t token = 0xFF;
  unsigned short crc = 0;
  ardu_sdcard_t *card = s_cards[pdrv];

  uint32_t start = millis();
  uint32_t lastYield = start;
  do {
    token = card->spi->transfer(0xFF);
    if (token != 0xFF) {
      break;
    }
    uint32_t now = millis();
    if ((now - start) >= (uint32_t)kSdReadTimeoutMs) {
      break;
    }
    if ((now - lastYield) >= 15) {
      vTaskDelay(1);
      lastYield = millis();
    }
  } while (true);

  if (token != 0xFE) {
    log_w("[SD-Fixed] sdReadBytes bad token=0x%02x (len=%d)", token, length);
    return false;
  }

  uint8_t *dst = (uint8_t *)buffer;
  const bool useBounce = (length <= 512 && card->bounce != NULL && needsSramBounce(buffer));
  if (useBounce) {
    dst = card->bounce;
  }

  card->spi->transferBytes(NULL, dst, length);
  crc = card->spi->transfer16(0xFFFF);

  if (card->supports_crc) {
    unsigned short calc = CRC16((const char *)dst, length);
    if (crc != calc) {
      log_w("[SD-Fixed] sdReadBytes CRC16 mismatch got=0x%04x exp=0x%04x", crc, calc);
      return false;
    }
  }

  if (useBounce) {
    std::memcpy(buffer, dst, (size_t)length);
  }
  return true;
}

uint8_t sdWriteBytes(uint8_t pdrv, const char *buffer, uint8_t token) {
  ardu_sdcard_t *card = s_cards[pdrv];
  const uint8_t *src = (const uint8_t *)buffer;
  if (card->bounce != NULL && needsSramBounce(buffer)) {
    std::memcpy(card->bounce, buffer, 512);
    src = card->bounce;
  }

  unsigned short crc = (card->supports_crc) ? CRC16((const char *)src, 512) : 0xFFFF;

  // Sends at least 1 x 0xFF gap byte (SD SPI Spec N_WR >= 1) and ensures card is not busy
  if (!sdWait(pdrv, kSdSelectTimeoutMs)) {
    return 0x00;
  }

  card->spi->write(token);
  card->spi->writeBytes((uint8_t *)src, 512);
  card->spi->write16(crc);

  // Poll up to 8 bytes for Data Response Token (xxx0sss1: 0x05=OK, 0x0B=CRC, 0x0D=WriteErr)
  uint8_t resp = 0xFF;
  for (int i = 0; i < 8; i++) {
    uint8_t r = card->spi->transfer(0xFF);
    if (r != 0xFF) {
      resp = r & 0x1F;
      break;
    }
  }
  return resp;
}

/*
 * SPI SDCARD Communication
 * */

char sdTransaction(uint8_t pdrv, char cmd, unsigned int arg, unsigned int *resp) {
  if (!sdSelectCard(pdrv)) {
    return (char)0xFF;
  }
  char token = sdCommand(pdrv, cmd, arg, resp);
  sdDeselectCard(pdrv);
  return token;
}

bool sdReadSector(uint8_t pdrv, char *buffer, unsigned long long sector) {
  ardu_sdcard_t *card = s_cards[pdrv];
  const uint32_t addr = (card->type == CARD_SDHC) ? (uint32_t)sector : (uint32_t)(sector << 9);

  for (int attempt = 0; attempt < kSdMaxRetries; attempt++) {
    if (!sdSelectCard(pdrv)) {
      s_readRetries.fetch_add(1, std::memory_order_relaxed);
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    uint8_t cmdResp = (uint8_t)sdCommand(pdrv, READ_BLOCK_SINGLE, addr, NULL);
    if (cmdResp == 0) {
      bool success = sdReadBytes(pdrv, buffer, 512);
      sdDeselectCard(pdrv);
      if (success) {
        return true;
      }
      s_readRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdReadSector data/CRC retry sector=%llu attempt=%d", sector, attempt + 1);
      if (attempt >= 1) {
        sdStepDownClock(card, "read CRC/data retry");
      }
    } else {
      sdDeselectCard(pdrv);
      s_readRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdReadSector CMD17 err r1=0x%02x sector=%llu attempt=%d", cmdResp, sector, attempt + 1);
      if (attempt >= 1) {
        sdStepDownClock(card, "CMD17 retry");
      }
    }

    vTaskDelay(pdMS_TO_TICKS(5));
  }

  s_readErrors.fetch_add(1, std::memory_order_relaxed);
  log_e("[SD-Fixed] sdReadSector FAILED after %d attempts sector=%llu", kSdMaxRetries, sector);
  return false;
}

bool sdReadSectors(uint8_t pdrv, char *buffer, unsigned long long sector, int count) {
  // Always use verified single-sector CMD17 loops (avoids CMD18/CMD12 state hazards)
  for (int i = 0; i < count; i++) {
    if (!sdReadSector(pdrv, buffer + ((size_t)i * 512u), sector + (unsigned long long)i)) {
      return false;
    }
  }
  return true;
}

bool sdWriteSector(uint8_t pdrv, const char *buffer, unsigned long long sector) {
  ardu_sdcard_t *card = s_cards[pdrv];
  const uint32_t addr = (card->type == CARD_SDHC) ? (uint32_t)sector : (uint32_t)(sector << 9);

  for (int attempt = 0; attempt < kSdMaxRetries; attempt++) {
    if (!sdSelectCard(pdrv)) {
      s_writeRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdWriteSector select failed sector=%llu attempt=%d", sector, attempt + 1);
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    uint8_t cmdResp = (uint8_t)sdCommand(pdrv, WRITE_BLOCK_SINGLE, addr, NULL);
    if (cmdResp != 0) {
      sdDeselectCard(pdrv);
      s_writeRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdWriteSector CMD24 err r1=0x%02x sector=%llu attempt=%d", cmdResp, sector, attempt + 1);
      if (attempt >= 1) {
        sdStepDownClock(card, "CMD24 retry");
      }
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    uint8_t token = sdWriteBytes(pdrv, buffer, 0xFE);

    // Wait for card internal flash programming busy (MISO == 0x00 -> 0xFF) while CS stays LOW
    bool busyDone = sdWait(pdrv, kSdWriteBusyMs);
    sdDeselectCard(pdrv);

    // SD SPI Spec 7.3.3.1: ONLY 0x05 means Data Accepted!
    // 0x0B = CRC Error (rejected, NOT written), 0x0D = Write Error (NOT written).
    if (token != 0x05) {
      s_writeRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdWriteSector REJECTED token=0x%02x (0x0B=CRC,0x0D=WR) busyDone=%d sector=%llu attempt=%d",
            token, busyDone ? 1 : 0, sector, attempt + 1);
      // Issue SEND_STATUS to clear any latched card error bits before retrying
      unsigned int clearSt = 0;
      sdTransaction(pdrv, SEND_STATUS, 0, &clearSt);
      if (token == 0x0B) {
        sdStepDownClock(card, "write token 0x0B CRC reject");
      }
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    if (!busyDone) {
      s_writeRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdWriteSector post-write busy timeout (>%dms) sector=%llu attempt=%d",
            kSdWriteBusyMs, sector, attempt + 1);
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    // Strictly verify card write completion with CMD13 (SEND_STATUS)
    unsigned int statusR2 = 0;
    uint8_t statusR1 = (uint8_t)sdTransaction(pdrv, SEND_STATUS, 0, &statusR2);
    if (statusR1 != 0 || statusR2 != 0) {
      s_writeRetries.fetch_add(1, std::memory_order_relaxed);
      log_w("[SD-Fixed] sdWriteSector SEND_STATUS err r1=0x%02x r2=0x%02x sector=%llu attempt=%d",
            statusR1, statusR2, sector, attempt + 1);
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    return true;
  }

  s_writeErrors.fetch_add(1, std::memory_order_relaxed);
  log_e("[SD-Fixed] sdWriteSector FAILED after %d attempts sector=%llu", kSdMaxRetries, sector);
  return false;
}

bool sdWriteSectors(uint8_t pdrv, const char *buffer, unsigned long long sector, int count) {
  // Always use verified single-sector CMD24 loops (eliminates CMD25/0xFD corruption hazards)
  for (int i = 0; i < count; i++) {
    if (!sdWriteSector(pdrv, buffer + ((size_t)i * 512u), sector + (unsigned long long)i)) {
      return false;
    }
  }
  return true;
}

unsigned long sdGetSectorsCount(uint8_t pdrv) {
  for (int f = 0; f < 3; f++) {
    if (!sdSelectCard(pdrv)) {
      return 0;
    }

    if (!sdCommand(pdrv, SEND_CSD, 0, NULL)) {
      char csd[16];
      bool success = sdReadBytes(pdrv, csd, 16);
      sdDeselectCard(pdrv);
      if (success) {
        if ((csd[0] >> 6) == 0x01) {
          unsigned long size = (((unsigned long)(csd[7] & 0x3F) << 16) | ((unsigned long)csd[8] << 8) | (unsigned char)csd[9]) + 1;
          return size << 10;
        }
        unsigned long size = (((unsigned long)(csd[6] & 0x03) << 10) | ((unsigned long)(unsigned char)csd[7] << 2) | (((unsigned char)csd[8] & 0xC0) >> 6)) + 1;
        size <<= ((((csd[9] & 0x03) << 1) | (((unsigned char)csd[10] & 0x80) >> 7)) + 2);
        size <<= (csd[5] & 0x0F);
        return size >> 9;
      }
    } else {
      sdDeselectCard(pdrv);
      break;
    }
  }

  return 0;
}

namespace {

struct AcquireSPI {
  ardu_sdcard_t *card;
  explicit AcquireSPI(ardu_sdcard_t *card) : card(card) {
    card->spi->beginTransaction(SPISettings(card->frequency, MSBFIRST, SPI_MODE0));
  }
  AcquireSPI(ardu_sdcard_t *card, int frequency) : card(card) {
    card->spi->beginTransaction(SPISettings(frequency, MSBFIRST, SPI_MODE0));
  }
  ~AcquireSPI() {
    card->spi->endTransaction();
  }

private:
  AcquireSPI(AcquireSPI const &);
  AcquireSPI &operator=(AcquireSPI const &);
};

}  // namespace

/*
 * FATFS API
 * */

DSTATUS ff_sd_initialize(uint8_t pdrv) {
  uint8_t token;
  unsigned int resp;
  unsigned int start;

  ardu_sdcard_t *card = s_cards[pdrv];

  if (!(card->status & STA_NOINIT)) {
    return card->status;
  }

  AcquireSPI card_locked(card, 400000);

  // Step 1: Power-up sequence - >=74 clock cycles with CS HIGH and MOSI HIGH
  digitalWrite(card->ssPin, HIGH);
  for (uint8_t i = 0; i < 20; i++) {
    card->spi->transfer(0xFF);
  }

  // Step 2: Select card and send GO_IDLE_STATE (CMD0)
  digitalWrite(card->ssPin, LOW);
  if (!sdWait(pdrv, 500)) {
    log_w("[SD-Fixed] sdWait before CMD0 ignored, continuing init");
  }
  if ((uint8_t)sdCommand(pdrv, GO_IDLE_STATE, 0, NULL) != 1) {
    sdDeselectCard(pdrv);
    log_w("[SD-Fixed] GO_IDLE_STATE failed");
    goto unknown_card;
  }
  sdDeselectCard(pdrv);

  // Step 3: Enable CRC checking in SPI mode (CMD59)
  token = (uint8_t)sdTransaction(pdrv, CRC_ON_OFF, 1, NULL);
  if (token == 0x05) {
    card->supports_crc = false;
  } else if (token != 1) {
    log_w("[SD-Fixed] CRC_ON_OFF failed: %u", token);
    goto unknown_card;
  }

  // Step 4: Card type detection and initialization
  if ((uint8_t)sdTransaction(pdrv, SEND_IF_COND, 0x1AA, &resp) == 1) {
    if ((resp & 0xFFF) != 0x1AA) {
      log_w("[SD-Fixed] SEND_IF_COND failed: %03X", resp & 0xFFF);
      goto unknown_card;
    }

    if ((uint8_t)sdTransaction(pdrv, READ_OCR, 0, &resp) != 1 || !(resp & (1 << 20))) {
      log_w("[SD-Fixed] READ_OCR failed: %X", resp);
      goto unknown_card;
    }

    start = millis();
    do {
      token = (uint8_t)sdTransaction(pdrv, APP_OP_COND, 0x40100000, NULL);
    } while (token == 1 && (millis() - start) < 1000);

    if (token) {
      log_w("[SD-Fixed] APP_OP_COND failed: %u", token);
      goto unknown_card;
    }

    if (!sdTransaction(pdrv, READ_OCR, 0, &resp)) {
      if (resp & (1 << 30)) {
        card->type = CARD_SDHC;
      } else {
        card->type = CARD_SD;
      }
    } else {
      log_w("[SD-Fixed] READ_OCR failed: %X", resp);
      goto unknown_card;
    }
  } else {
    if ((uint8_t)sdTransaction(pdrv, READ_OCR, 0, &resp) != 1 || !(resp & (1 << 20))) {
      log_w("[SD-Fixed] READ_OCR failed: %X", resp);
      goto unknown_card;
    }

    start = millis();
    do {
      token = (uint8_t)sdTransaction(pdrv, APP_OP_COND, 0x100000, NULL);
    } while (token == 0x01 && (millis() - start) < 1000);

    if (!token) {
      card->type = CARD_SD;
    } else {
      start = millis();
      do {
        token = (uint8_t)sdTransaction(pdrv, SEND_OP_COND, 0x100000, NULL);
      } while (token != 0x00 && (millis() - start) < 1000);

      if (token == 0x00) {
        card->type = CARD_MMC;
      } else {
        log_w("[SD-Fixed] SEND_OP_COND failed: %u", token);
        goto unknown_card;
      }
    }
  }

  // Step 5: Clear card detection pull-up for SD cards
  if (card->type != CARD_MMC) {
    if (sdTransaction(pdrv, APP_CLR_CARD_DETECT, 0, NULL)) {
      log_w("[SD-Fixed] APP_CLR_CARD_DETECT failed");
      goto unknown_card;
    }
  }

  // Step 6: Set block length for SDSC cards
  if (card->type != CARD_SDHC) {
    if (sdTransaction(pdrv, SET_BLOCKLEN, 512, NULL) != 0x00) {
      log_w("[SD-Fixed] SET_BLOCKLEN failed");
      goto unknown_card;
    }
  }

  // Step 7: Get card capacity and finalize initialization
  card->sectors = sdGetSectorsCount(pdrv);

  if (card->frequency > 25000000) {
    card->frequency = 25000000;
  }

  card->status &= ~STA_NOINIT;
  return card->status;

unknown_card:
  card->type = CARD_UNKNOWN;
  return card->status;
}

DSTATUS ff_sd_status(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  AcquireSPI lock(card);

  if (sdTransaction(pdrv, SEND_STATUS, 0, NULL)) {
    log_e("[SD-Fixed] Check status failed");
    return STA_NOINIT;
  }
  return s_cards[pdrv]->status;
}

DRESULT ff_sd_read(uint8_t pdrv, uint8_t *buffer, DWORD sector, UINT count) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (!card || (card->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }
  if (count == 0) {
    return RES_OK;
  }

  AcquireSPI lock(card);
  for (UINT i = 0; i < count; i++) {
    if (!sdReadSector(pdrv, (char *)(buffer + ((size_t)i * 512u)), (unsigned long long)sector + i)) {
      return RES_ERROR;
    }
  }
  return RES_OK;
}

DRESULT ff_sd_write(uint8_t pdrv, const uint8_t *buffer, DWORD sector, UINT count) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (!card || (card->status & STA_NOINIT)) {
    return RES_NOTRDY;
  }
  if (card->status & STA_PROTECT) {
    return RES_WRPRT;
  }
  if (count == 0) {
    return RES_OK;
  }

  AcquireSPI lock(card);
  for (UINT i = 0; i < count; i++) {
    if (!sdWriteSector(pdrv, (const char *)(buffer + ((size_t)i * 512u)), (unsigned long long)sector + i)) {
      return RES_ERROR;
    }
  }
  return RES_OK;
}

DRESULT ff_sd_ioctl(uint8_t pdrv, uint8_t cmd, void *buff) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (!card) {
    return RES_NOTRDY;
  }
  switch (cmd) {
    case CTRL_SYNC: {
      AcquireSPI lock(card);
      if (sdSelectCard(pdrv)) {
        sdDeselectCard(pdrv);
        return RES_OK;
      }
      return RES_ERROR;
    }
    case GET_SECTOR_COUNT: *((unsigned long *)buff) = card->sectors; return RES_OK;
    case GET_SECTOR_SIZE:  *((WORD *)buff) = 512; return RES_OK;
    case GET_BLOCK_SIZE:   *((uint32_t *)buff) = 1; return RES_OK;
  }
  return RES_PARERR;
}

bool sd_read_raw(uint8_t pdrv, uint8_t *buffer, DWORD sector) {
  return ff_sd_read(pdrv, buffer, sector, 1) == RES_OK;
}

bool sd_write_raw(uint8_t pdrv, uint8_t *buffer, DWORD sector) {
  return ff_sd_write(pdrv, buffer, sector, 1) == RES_OK;
}

bool sd_read_raw_multi(uint8_t pdrv, uint8_t *buffer, uint32_t sector, uint32_t count) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL || !buffer || count == 0) {
    return false;
  }
  return ff_sd_read(pdrv, buffer, sector, count) == RES_OK;
}

bool sd_write_raw_multi(uint8_t pdrv, const uint8_t *buffer, uint32_t sector, uint32_t count) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL || !buffer || count == 0) {
    return false;
  }
  return ff_sd_write(pdrv, buffer, sector, count) == RES_OK;
}

bool sdcard_sync(uint8_t pdrv) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL) {
    return false;
  }
  return ff_sd_ioctl(pdrv, CTRL_SYNC, NULL) == RES_OK;
}

bool sdcard_set_frequency(uint8_t pdrv, int hz) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL || hz < 400000) {
    return false;
  }
  if (hz > 25000000) {
    hz = 25000000;
  }
  ardu_sdcard_t *card = s_cards[pdrv];
  AcquireSPI lock(card);
  card->frequency = hz;
  return true;
}

int sdcard_get_frequency(uint8_t pdrv) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL) {
    return 0;
  }
  return s_cards[pdrv]->frequency;
}

void sdcard_get_io_stats(uint32_t *readRetries, uint32_t *readErrors, uint32_t *writeRetries, uint32_t *writeErrors) {
  if (readRetries)  *readRetries  = s_readRetries.load(std::memory_order_relaxed);
  if (readErrors)   *readErrors   = s_readErrors.load(std::memory_order_relaxed);
  if (writeRetries) *writeRetries = s_writeRetries.load(std::memory_order_relaxed);
  if (writeErrors)  *writeErrors  = s_writeErrors.load(std::memory_order_relaxed);
}

void sdcard_reset_io_stats(void) {
  s_readRetries.store(0, std::memory_order_relaxed);
  s_readErrors.store(0, std::memory_order_relaxed);
  s_writeRetries.store(0, std::memory_order_relaxed);
  s_writeErrors.store(0, std::memory_order_relaxed);
}

/*
 * Public methods
 * */

uint8_t sdcard_uninit(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (pdrv >= FF_VOLUMES || card == NULL) {
    return 1;
  }
  {
    AcquireSPI lock(card);
    sdTransaction(pdrv, GO_IDLE_STATE, 0, NULL);
  }
  ff_diskio_register(pdrv, NULL);
  s_cards[pdrv] = NULL;
  esp_err_t err = ESP_OK;
  if (card->base_path) {
    err = esp_vfs_fat_unregister_path(card->base_path);
    free(card->base_path);
  }
  if (card->bounce) {
    free(card->bounce);
    card->bounce = NULL;
  }
  free(card);
  return err;
}

uint8_t sdcard_init(uint8_t cs, SPIClass *spi, int hz) {
  uint8_t pdrv = 0xFF;
  if (ff_diskio_get_drive(&pdrv) != ESP_OK || pdrv == 0xFF) {
    return pdrv;
  }

  ardu_sdcard_t *card = (ardu_sdcard_t *)malloc(sizeof(ardu_sdcard_t));
  if (!card) {
    return 0xFF;
  }

  card->base_path = NULL;
  card->frequency = hz;
  card->spi = spi;
  card->ssPin = digitalPinToGPIONumber(cs);
  card->supports_crc = true;
  card->type = CARD_NONE;
  card->status = STA_NOINIT;
  card->bounce = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

  pinMode(card->ssPin, OUTPUT);
  digitalWrite(card->ssPin, HIGH);
  perimanSetPinBusExtraType(card->ssPin, "SD_SS");

  s_cards[pdrv] = card;

  static const ff_diskio_impl_t sd_impl = {
    .init = &ff_sd_initialize, .status = &ff_sd_status, .read = &ff_sd_read, .write = &ff_sd_write, .ioctl = &ff_sd_ioctl
  };
  ff_diskio_register(pdrv, &sd_impl);

  return pdrv;
}

uint8_t sdcard_unmount(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (pdrv >= FF_VOLUMES || card == NULL) {
    return 1;
  }
  card->status |= STA_NOINIT;
  card->type = CARD_NONE;

  char drv[3] = {(char)('0' + pdrv), ':', 0};
  f_mount(NULL, drv, 0);
  return 0;
}

bool sdcard_mount(uint8_t pdrv, const char *path, uint8_t max_files, bool format_if_empty) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (pdrv >= FF_VOLUMES || card == NULL) {
    return false;
  }

  if (card->base_path) {
    free(card->base_path);
  }
  card->base_path = strdup(path);

  FATFS *fs;
  char drv[3] = {(char)('0' + pdrv), ':', 0};
  esp_err_t err = esp_vfs_fat_register(path, drv, max_files, &fs);
  if (err == ESP_ERR_INVALID_STATE) {
    log_e("esp_vfs_fat_register failed 0x(%x): SD is registered.", err);
    return false;
  } else if (err != ESP_OK) {
    log_e("esp_vfs_fat_register failed 0x(%x)", err);
    return false;
  }

  FRESULT res = f_mount(fs, drv, 1);
  if (res != FR_OK) {
    log_e("f_mount failed: %s", fferr2str[res]);
    if (res == 13 && format_if_empty) {
      BYTE *work = (BYTE *)malloc(sizeof(BYTE) * FF_MAX_SS);
      if (!work) {
        log_e("alloc for f_mkfs failed");
        return false;
      }
      const MKFS_PARM opt = {(BYTE)FM_ANY, 0, 0, 0, 0};
      res = f_mkfs(drv, &opt, work, sizeof(BYTE) * FF_MAX_SS);
      free(work);
      if (res != FR_OK) {
        log_e("f_mkfs failed: %s", fferr2str[res]);
        esp_vfs_fat_unregister_path(path);
        return false;
      }
      res = f_mount(fs, drv, 1);
      if (res != FR_OK) {
        log_e("f_mount failed: %s", fferr2str[res]);
        esp_vfs_fat_unregister_path(path);
        return false;
      }
    } else {
      esp_vfs_fat_unregister_path(path);
      return false;
    }
  }
  AcquireSPI lock(card);
  card->sectors = sdGetSectorsCount(pdrv);
  Serial.printf("[SD-Fixed] Mounted pdrv=%u type=%d sectors=%lu freq=%dHz crc=%d\n",
                pdrv,
                (int)card->type,
                card->sectors,
                card->frequency,
                card->supports_crc ? 1 : 0);
  return true;
}

uint32_t sdcard_num_sectors(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (pdrv >= FF_VOLUMES || card == NULL) {
    return 0;
  }
  return card->sectors;
}

uint32_t sdcard_sector_size(uint8_t pdrv) {
  if (pdrv >= FF_VOLUMES || s_cards[pdrv] == NULL) {
    return 0;
  }
  return 512;
}

sdcard_type_t sdcard_type(uint8_t pdrv) {
  ardu_sdcard_t *card = s_cards[pdrv];
  if (pdrv >= FF_VOLUMES || card == NULL) {
    return CARD_NONE;
  }
  return card->type;
}
