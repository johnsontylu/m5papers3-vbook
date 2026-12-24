// Copyright 2015-2016 Espressif Systems (Shanghai) PTE LTD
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

#include "vfs_api.h"
#include "sd_diskio.h"
#include "ff.h"
#include "FS.h"
#include "SD.h"
#include "esp_heap_caps.h"
#include <cstring>
#include <string>

using namespace fs;

SDFS::SDFS(FSImplPtr impl) : FS(impl), _pdrv(0xFF) {}

SDFS::~SDFS() {
  end();
}

bool SDFS::begin(uint8_t ssPin, SPIClass &spi, uint32_t frequency, const char *mountpoint, uint8_t max_files, bool format_if_empty) {
  if (_pdrv != 0xFF) {
    return true;
  }

  if (!spi.begin()) {
    return false;
  }

  _pdrv = sdcard_init(ssPin, &spi, frequency);
  if (_pdrv == 0xFF) {
    return false;
  }

  if (!sdcard_mount(_pdrv, mountpoint, max_files, format_if_empty)) {
    sdcard_unmount(_pdrv);
    sdcard_uninit(_pdrv);
    _pdrv = 0xFF;
    return false;
  }

  _impl->mountpoint(mountpoint);
  return true;
}

void SDFS::end() {
  if (_pdrv != 0xFF) {
    _impl->mountpoint(NULL);
    sdcard_unmount(_pdrv);

    sdcard_uninit(_pdrv);
    _pdrv = 0xFF;
  }
}

sdcard_type_t SDFS::cardType() {
  if (_pdrv == 0xFF) {
    return CARD_NONE;
  }
  return sdcard_type(_pdrv);
}

uint64_t SDFS::cardSize() {
  if (_pdrv == 0xFF) {
    return 0;
  }
  size_t sectors = sdcard_num_sectors(_pdrv);
  size_t sectorSize = sdcard_sector_size(_pdrv);
  return (uint64_t)sectors * sectorSize;
}

size_t SDFS::numSectors() {
  if (_pdrv == 0xFF) {
    return 0;
  }
  return sdcard_num_sectors(_pdrv);
}

size_t SDFS::sectorSize() {
  if (_pdrv == 0xFF) {
    return 0;
  }
  return sdcard_sector_size(_pdrv);
}

uint64_t SDFS::totalBytes() {
  FATFS *fsinfo;
  DWORD fre_clust;
  char drv[3] = {(char)(48 + _pdrv), ':', 0};
  if (f_getfree(drv, &fre_clust, &fsinfo) != 0) {
    return 0;
  }
  uint64_t size = ((uint64_t)(fsinfo->csize)) * (fsinfo->n_fatent - 2)
#if _MAX_SS != 512
                  * (fsinfo->ssize);
#else
                  * 512;
#endif
  return size;
}

uint64_t SDFS::usedBytes() {
  FATFS *fsinfo;
  DWORD fre_clust;
  char drv[3] = {(char)(48 + _pdrv), ':', 0};
  if (f_getfree(drv, &fre_clust, &fsinfo) != 0) {
    return 0;
  }
  uint64_t size = ((uint64_t)(fsinfo->csize)) * ((fsinfo->n_fatent - 2) - (fsinfo->free_clst))
#if _MAX_SS != 512
                  * (fsinfo->ssize);
#else
                  * 512;
#endif
  return size;
}

bool SDFS::readRAW(uint8_t *buffer, uint32_t sector) {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sd_read_raw(_pdrv, buffer, sector);
}

bool SDFS::writeRAW(uint8_t *buffer, uint32_t sector) {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sd_write_raw(_pdrv, buffer, sector);
}

bool SDFS::readRAWMulti(uint8_t *buffer, uint32_t sector, uint32_t count) {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sd_read_raw_multi(_pdrv, buffer, sector, count);
}

bool SDFS::writeRAWMulti(const uint8_t *buffer, uint32_t sector, uint32_t count) {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sd_write_raw_multi(_pdrv, buffer, sector, count);
}

bool SDFS::sync() {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sdcard_sync(_pdrv);
}

bool SDFS::setFrequency(uint32_t hz) {
  if (_pdrv == 0xFF) {
    return false;
  }
  return sdcard_set_frequency(_pdrv, static_cast<int>(hz));
}

uint32_t SDFS::getFrequency() {
  if (_pdrv == 0xFF) {
    return 0;
  }
  return static_cast<uint32_t>(sdcard_get_frequency(_pdrv));
}

bool SDFS::mapFile(const char *path, SdFileMap &out) {
  out.fileSize = 0;
  out.timestamp = 0;
  out.extents.clear();
  if (_pdrv == 0xFF || !path || path[0] != '/') {
    return false;
  }

  std::string full;
  full.reserve(strlen(path) + 3);
  full += static_cast<char>('0' + _pdrv);
  full += ':';
  full += path;

  FILINFO info;
  if (f_stat(full.c_str(), &info) != FR_OK || (info.fattrib & AM_DIR) || info.fsize == 0) {
    return false;
  }

  // FIL carries a sector buffer (over 4KB here); keep it and the check buffer in internal RAM.
  FIL *fp = static_cast<FIL *>(heap_caps_malloc(sizeof(FIL), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  uint8_t *chk = static_cast<uint8_t *>(heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (!fp || !chk) {
    free(fp);
    free(chk);
    return false;
  }

  uint32_t size = 0;
  bool ok = (f_open(fp, full.c_str(), FA_READ) == FR_OK);
  if (ok) {
    const FATFS *fsobj = fp->obj.fs;
#if FF_MAX_SS != FF_MIN_SS
    const uint32_t ss = fsobj->ssize;
#else
    const uint32_t ss = FF_MAX_SS;
#endif
    const uint32_t csize = fsobj->csize;
    size = static_cast<uint32_t>(f_size(fp));
    ok = (ss == 512) && (csize > 0) && (size > 0);

    if (ok) {
      // Follow the cluster chain by seeking to the end of each cluster in turn: after such a seek
      // FatFs leaves fp->clust at the cluster that holds the last byte before the file pointer.
      const uint64_t bcs = static_cast<uint64_t>(csize) * ss;
      const uint32_t clusters = static_cast<uint32_t>((static_cast<uint64_t>(size) + bcs - 1) / bcs);
      uint32_t sectorsLeft = static_cast<uint32_t>((static_cast<uint64_t>(size) + ss - 1) / ss);
      for (uint32_t k = 0; k < clusters && ok; ++k) {
        const uint64_t end = static_cast<uint64_t>(k + 1) * bcs;
        const FSIZE_t target = (end < size) ? static_cast<FSIZE_t>(end) : static_cast<FSIZE_t>(size);
        if (f_lseek(fp, target) != FR_OK) {
          ok = false;
          break;
        }
        const DWORD clst = fp->clust;
        if (clst < 2 || clst >= fsobj->n_fatent) {
          ok = false;
          break;
        }
        const uint32_t lba = static_cast<uint32_t>(fsobj->database) + (clst - 2) * csize;
        const uint32_t n = (sectorsLeft < csize) ? sectorsLeft : csize;
        if (!out.extents.empty() && out.extents.back().firstSector + out.extents.back().sectorCount == lba) {
          out.extents.back().sectorCount += n;
        } else {
          out.extents.push_back({lba, n});
        }
        sectorsLeft -= n;
      }
      ok = ok && (sectorsLeft == 0);
    }

    if (ok) {
      // Cross-check: the first, middle and last sectors read through FatFs must equal the mapped
      // raw sectors.
      const uint32_t totalSectors = (size + 511u) / 512u;
      const uint32_t samples[3] = {0, totalSectors / 2, totalSectors - 1};
      for (int i = 0; i < 3 && ok; ++i) {
        if (i > 0 && samples[i] == samples[i - 1]) {
          continue;
        }
        uint32_t lba = 0;
        uint32_t runLeft = 0;
        UINT br = 0;
        ok = out.locate(samples[i], &lba, &runLeft) && (f_lseek(fp, static_cast<FSIZE_t>(samples[i]) * 512u) == FR_OK)
             && (f_read(fp, chk, 512, &br) == FR_OK) && (br > 0) && sd_read_raw(_pdrv, chk + 512, lba)
             && (memcmp(chk, chk + 512, br) == 0);
      }
    }
    f_close(fp);
  }
  free(fp);
  free(chk);

  if (!ok) {
    out.extents.clear();
    return false;
  }
  out.fileSize = size;
  out.timestamp = (static_cast<uint32_t>(info.fdate) << 16) | info.ftime;
  return true;
}

bool SDFS::volumeGeometry(SdVolumeGeometry &out) {
  out = SdVolumeGeometry();
  if (_pdrv == 0xFF) {
    return false;
  }
  FATFS *fsobj = nullptr;
  DWORD freeClusters = 0;
  char drv[3] = {static_cast<char>('0' + _pdrv), ':', 0};
  if (f_getfree(drv, &freeClusters, &fsobj) != FR_OK || !fsobj) {
    return false;
  }
  out.sectorsPerCluster = fsobj->csize;
  out.fatFirstSector = static_cast<uint32_t>(fsobj->fatbase);
  out.fatSectors = static_cast<uint32_t>(fsobj->fsize);
  out.fatCopies = fsobj->n_fats;
  out.dataFirstSector = static_cast<uint32_t>(fsobj->database);
  out.clusterEntries = static_cast<uint32_t>(fsobj->n_fatent);
  out.freeClusters = static_cast<uint32_t>(freeClusters);
  out.lastAllocated = static_cast<uint32_t>(fsobj->last_clst);
  out.fatType = (fsobj->fs_type == FS_FAT32) ? 32 : (fsobj->fs_type == FS_FAT16) ? 16 : (fsobj->fs_type == FS_FAT12) ? 12 : 0;
  return true;
}

SDFS SD = SDFS(FSImplPtr(new VFSImpl()));
