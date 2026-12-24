# AGENTS.md — Project V-Book AI 開發與協作規範

本文件為 **Project V-Book（M5Stack PaperS3 台灣繁體直排電子書閱讀器）** 的專案規範，適用於所有協作開發的 AI Agent（如 Muse AI、Chatbox Agent、Claude Code、Codex 等）與開發者。修改任何程式碼前請務必詳讀。

---

## 1. 硬體與建置環境

- **目標硬體**：M5Stack PaperS3 (`ESP32-S3R8`, Dual-Core 240MHz, 512KB SRAM, **8MB OPI-PSRAM `qio_opi`**, **16MB Flash**, 4.7" `540×960` 16 灰階 E-Ink `Panel_EPD`, GT911 觸控 `SDA=41/SCL=42/INT=48`, SPI MicroSD `CS=47/SCK=39/MOSI=38/MISO=40`, 充電 IC `LGS4056H`, `ADC_VBAT=GPIO3`, `CHG_STAT=GPIO4`, `PWR_HOLD=GPIO44`)。
- **平台與框架**：`pioarduino/platform-espressif32 @ 55.3.37` (`framework-arduinoespressif32 @ 3.3.7`)、`M5Unified @ ^0.2.5`、`M5GFX @ >=0.2.35`、`OpenFontRender`。
- **TinyUSB 複合模式**：`platformio.ini` 使用 `-DARDUINO_USB_MODE=0` + `-DARDUINO_USB_CDC_ON_BOOT=1`，同時提供 USB CDC 序列埠與 USB Mass Storage (MSC)。

### Windows PowerShell 標準編譯與燒錄指令
> **必要環境變數**：Windows 繁體中文預設 `cp950` 會導致 `esptool v5` 印出 Unicode 進度條時拋出 `UnicodeEncodeError`，執行前**必設 `PYTHONUTF8=1` 與 `PYTHONIOENCODING=utf-8`**。

```powershell
cd D:\src\m5papers3-vbook
$env:PYTHONUTF8 = "1"
$env:PYTHONIOENCODING = "utf-8"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$env:PATH = "C:\Program Files\Git\cmd;$env:LOCALAPPDATA\Programs\Python\Python312\Scripts;$env:PATH"

# 1. 編譯（必須 0 Errors）
pio run

# 2. 自動 1200bps 觸發進下載模式並燒錄（TinyUSB 執行埠通常為 MI_01，ROM 下載埠為 MI_00）
#    先以 1200bps 開關執行埠一次使裝置切換至 MI_00 下載埠，再用 PlatformIO penv Python 執行 esptool：
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" `
  "$env:USERPROFILE\.platformio\packages\tool-esptoolpy\esptool.py" `
  --chip esp32s3 --port COM20 --baud 921600 --before default-reset --after watchdog-reset `
  write-flash -z --flash-mode dio --flash-freq 80m --flash-size 16MB `
  0x10000 .pio\build\m5stack-papers3\firmware.bin
```
- 註：若手動長按電源鍵進入下載模式，`--after hard-reset` 可能離不開下載模式，請統一使用 **`--after watchdog-reset`**。

---

## 2. 不可破壞的硬體與底層紅線（實機血淚教訓）

1. **嚴禁移除或覆蓋客製 `lib/SD/` 與純單扇區政策**：
   - `lib/SD/` 修正了 `arduino-esp32 3.3.7` 內建 `sd_diskio.cpp` 的 FAT32 毀損缺陷（修正 `sdWriteSector()` 回應碼判定、`sdWait()` 2000ms、CS 釋放 8 clocks、全系統強制純單扇區 `CMD17`/`CMD24`、CRC 異常自動降頻，並提供 `SD.mapFile()`）。
   - SD SPI 時脈分級不可隨意調高：閱讀 **`4MHz`**、Wi-Fi 傳書 **`2MHz`**（共享 `3V3_L2` 電源且 Wi-Fi TX 限 `8.5dBm`）、USB MSC **`8MHz`**。
2. **嚴禁將 PSRAM 指標直接傳給 `SD.read()` 或 `SD.write()`**：
   - ESP32-S3 OPI-PSRAM 與 SPI SD DMA 混用會觸發 `sd_diskio` 硬錯誤鎖死記憶卡。
   - 所有讀寫 PSRAM 資料與 SD 的橋接**必須**經過 `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT` 內部 SRAM Bounce Buffer（如 `sdReadSafe()`、`BufferedSdFile`、Wi-Fi 512B `_sramWriteBuf`、`SdLogger`）。
3. **重掛 SD / 進 Wi-Fi / 進 USB MSC / 淺睡前必須安全釋放 SD 控制代碼**：
   - 呼叫 `SD.end()` 或 `remountSd()` 前，務必先呼叫 `g_fonts.releaseSdHandle()` 與 `SdLogger::instance().setSdReady(false)`，避免失效 VFS handle 破壞檔案系統。
4. **FAT32 目錄操作安全守則**：
   - 絕不可在 FatFs `dir.openNextFile()` 迭代目錄期間呼叫 `SD.remove()` / `SD.rename()`；必須先將檔名收集到 `std::vector`，完整 `dir.close()` 後再逐筆操作（附 `vTaskDelay` 與 `SD.sync()`）。
   - 確認系統目錄（`/books`, `/fonts`, `/.cache`）存在時**必須檢查 `isDirectory()`**（`HalPaperS3::ensureDirectory()` 已實作同名檔案衝突自癒）。
   - Wi-Fi 傳書僅限 `.epub` / `.txt` 且單檔上限 `5 MB`（字型與大檔請引導至 USB MSC）；若遇 SD 寫入 I/O 失敗須立刻熔斷 `SdLogger::instance().setSdReady(false)` 保護 FAT，錯誤改寫 NVS 遺言。
5. **嚴禁在 Stack 上宣告 `lgfx_tinfl_decompressor`**：
   - `lgfx_tinfl_decompress_mem_to_mem()` 會在 Stack 配置 ~11KB 結構，會直接觸發 `loopTask` Stack Overflow Panic。
   - 必須於 Heap/PSRAM 配置 `lgfx_tinfl_decompressor` 後呼叫 `lgfx_tinfl_init()` + `lgfx_tinfl_decompress()`，並維持 `platformio.ini` 中的 `-DARDUINO_LOOP_STACK_SIZE=24576`。
6. **保留 `lib/tinyxml2/` 的 PSRAM `MemPoolT` 修改與分段釋放**：
   - `lib/tinyxml2/tinyxml2.h` 已將 `MemPoolT` 4KB 區塊改用 `ps_malloc` 配置於 PSRAM（避免 400+ 章大型合集 EPUB 吃爆 160KB 內部 SRAM 觸發 Panic），且 `parseEpubStructure()` 必須在釋放 `opfDoc` 與 `manifest` 後才解析 `toc.ncx`。
   - 勿改回 PlatformIO Registry 的 `sepastian/tinyxml2`（內含 Linux symlink 在 Windows 會解壓失敗）。
7. **字型引擎勿退回 `OpenFontRender::drawHString()`**：
   - `FontManager` 直接呼叫原生 FreeType 2.4.12 API + 自研 2.5MB PSRAM LRU 點陣快取 + 1MB 扇區讀檔快取（`SD.mapFile()` 直接讀扇區）+ 單字級 `efontTW_24` 自動補字；FreeType 2.4.12 未編譯 CFF 驅動，不支援 `.otf` (`OTTO`)。
   - 保留 `include/ofr_psram_shim.h` 的 `#ifdef __cplusplus` 保護（避免純 `.c` 檔 `<stdbool.h>` 與 `M5GFX/lgfx_qrcode.c` 衝突）。
8. **PaperS3 EPD 刷新、預繪與電源特性**：
   - 離屏雙畫布（`_canvasA`/`_canvasB`）採原生 `lgfx::grayscale_8bit` 並關閉 M5GFX 自動顯示（由 `HalPaperS3` 顯式呼叫 `M5.Display.display()`）；日常與選單採零閃爍 `epd_fastest`，每 16 頁或手動／換向／回書架／開目錄時才做 `epd_quality`。
   - 觸控中斷腳 `GPIO 48` 非 RTC IO，僅支援 `lightSleep` 觸控喚醒；零耗電深睡須呼叫 `M5.Power.powerOff()`（切 `GPIO 44` PWR_HOLD）並於插 USB 手動休眠時 fallback `deepSleep`。插 USB／充電中自動略過閒置休眠。
   - 電池量測採 8 次去極值 ADC + 1S Li-Po 非線性曲線 + 實機校準 `110 mV` 充電壓升補償 + `CHG_STAT` 區分 `Charging`（封頂 99%）與 `Full`（100%）。

---

## 3. 多 Agent 協作與程式碼風格規範

- **語言**：註解與 commit 訊息建議以英文或繁體中文清晰撰寫；與使用者對話與 UI 文字一律使用**台灣繁體中文**（符合台灣教育部標點習慣）。
- **分支與提交**：
  - 大型功能或重構請開獨立分支並以 PR 合併回 `main`；每次變更請同步遞增 `src/main.cpp` 的 `kFirmwareVersion`（如 `V3.22`）並於 `README.md` 補上精簡更新紀錄。
  - 每次提交前必須確保 `pio run` **0 Errors** 通過，且不可提交 `.pio/`、真實 `wifi.cfg`、測試 `.epub`/`.ttf` 或 `.log` 檔案。
- **善用內建 USB 序列埠診斷指令（115200 bps）**：
  - `S`（系統狀態與開機耗時）、`L`（電源遙測 + SD 重試統計 + `vbook_0.log`）、`B`/`V`（翻頁基準與預繪像素比對）、`F`（字型扇區讀一致性）、`W`（淺睡喚醒模擬）、`M;`/`M/路徑;`/`M<扇區>,<數>;`（唯讀 FAT32 檢查）。
- **核心模組速覽**：
  - `HalPaperS3`：顯示／雙畫布預繪／SD 驅動控制／GT911 觸控／電源與電池演算法
  - `FontManager`：原生 FreeType／PSRAM 點陣與區塊快取／直接扇區讀／自動加粗與墨水曲線
  - `VerticalLayoutEngine`：台灣繁體直排／標點置換與居中／避頭尾點禁則處理
  - `EpubStreamReader`：單層書架分類掃描／ZIP & Heap DEFLATE／OPF & NCX 解析／`.idx` 快取
  - `ScToTcConverter` + `ScToTcTable`：OpenCC 2,720 字表簡轉繁與短標題全表自動偵測
  - `SettingsStore`：NVS 偏好持久化／`/.cache/prog_*.dat` 進度存寫與搬移遷移
  - `WifiTransferServer`：STA/SoftAP 傳書與單層分類管理／128KB PSRAM 原子提交
  - `UsbMassStorage`：TinyUSB CDC+MSC 隨身碟模式與退出書庫異動智慧返回
  - `SdLogger`：3×64KB 循環 SD 除錯日誌與 NVS 遺言機制
  - `ReaderUi`：宣告式 Hitbox UI（閱讀／設定／跳頁／目錄／書架／字型選擇／Wi-Fi／USB／關於）
