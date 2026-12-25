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
#ifndef _SD_H_
#define _SD_H_

#include "FS.h"
#include "SPI.h"
#include "sd_defines.h"
#include <vector>

namespace fs {

// One contiguous run of a file on the card (absolute sector numbers, as used by readRAW()).
struct SdFileExtent {
  uint32_t firstSector;
  uint32_t sectorCount;
};

// Where a file's data lives on the card, in file order. Valid until the file is modified.
struct SdFileMap {
  uint32_t fileSize = 0;
  uint32_t timestamp = 0;  // FAT modified date << 16 | time
  std::vector<SdFileExtent> extents;

  // Sector that holds file sector `fileSector`; *runLeft = sectors from there to the end of its run.
  bool locate(uint32_t fileSector, uint32_t *sector, uint32_t *runLeft) const {
    for (const auto &e : extents) {
      if (fileSector < e.sectorCount) {
        *sector = e.firstSector + fileSector;
        *runLeft = e.sectorCount - fileSector;
        return true;
      }
      fileSector -= e.sectorCount;
    }
    return false;
  }
};

// Layout of the mounted FAT volume (absolute sector numbers), for diagnostics.
struct SdVolumeGeometry {
  uint32_t sectorsPerCluster = 0;
  uint32_t fatFirstSector = 0;
  uint32_t fatSectors = 0;
  uint32_t fatCopies = 0;
  uint32_t dataFirstSector = 0;  // first sector of cluster 2
  uint32_t clusterEntries = 0;   // valid cluster numbers are 2 .. clusterEntries-1
  uint32_t freeClusters = 0;
  uint32_t lastAllocated = 0;
  uint8_t fatType = 0;  // 12 / 16 / 32
};

class SDFS : public FS {
protected:
  uint8_t _pdrv;

public:
  SDFS(FSImplPtr impl);
  ~SDFS();
  bool begin(
    uint8_t ssPin = SS, SPIClass &spi = SPI, uint32_t frequency = 4000000, const char *mountpoint = "/sd", uint8_t max_files = 5, bool format_if_empty = false
  );
  void end();
  sdcard_type_t cardType();
  uint64_t cardSize();
  size_t numSectors();
  size_t sectorSize();
  uint64_t totalBytes();
  uint64_t usedBytes();
  bool readRAW(uint8_t *buffer, uint32_t sector);
  bool writeRAW(uint8_t *buffer, uint32_t sector);

  // V-Book reliability & telemetry extensions
  bool readRAWMulti(uint8_t *buffer, uint32_t sector, uint32_t count);
  bool writeRAWMulti(const uint8_t *buffer, uint32_t sector, uint32_t count);
  bool sync();
  bool setFrequency(uint32_t hz);
  uint32_t getFrequency();

  // Looks up where `path` (e.g. "/fonts/x.ttf") is stored, so a large read-only file can be read
  // with readRAWMulti() without going through FatFs seeks. The mapping is cross-checked against
  // FatFs reads of sample sectors; returns false if anything does not match (512-byte-sector
  // volumes only).
  bool mapFile(const char *path, SdFileMap &out);

  // Reads the layout of the mounted volume (diagnostics only).
  bool volumeGeometry(SdVolumeGeometry &out);
};

}  // namespace fs

#if !defined(NO_GLOBAL_INSTANCES) && !defined(NO_GLOBAL_SD)
extern fs::SDFS SD;
#endif

using namespace fs;
typedef fs::File SDFile;
typedef fs::SDFS SDFileSystemClass;
#define SDFileSystem SD

#endif /* _SD_H_ */
