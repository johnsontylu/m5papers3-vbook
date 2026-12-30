# Project V-Book — M5Stack PaperS3 台灣繁體直排電子書閱讀器 (V3.25)

> **English summary** — Project V-Book is open-source e-book reader firmware for the **M5Stack PaperS3** (ESP32-S3R8, 8 MB OPI PSRAM, 16 MB Flash, 4.7" 540×960 16-gray E-Ink), built for **Traditional Chinese vertical-text reading** — the traditional top-to-bottom, right-to-left column layout that mainstream readers don't support. It reads `.epub` / `.txt` from a microSD card with automatic Simplified→Traditional conversion, custom TrueType fonts (`.ttf`/`.ttc`, including 16 MB-class Source Han Serif, switchable at runtime), per-book layout (vertical/horizontal), font size, line spacing and font memory, USB mass-storage mode, and Wi-Fi book transfer. Includes a patched SPI microSD driver fixing FAT32-corrupting bugs in the upstream arduino-esp32 `sd_diskio.cpp`, a native FreeType renderer with PSRAM glyph cache, and flicker-free E-Ink refresh with speculative next-page pre-rendering. Build with PlatformIO; see the Chinese sections below for details. MIT licensed — commercial use welcome.

專為 **M5Stack PaperS3** (`ESP32-S3R8`, `8MB OPI-PSRAM`, `16MB Flash`, `4.7" 540×960 16灰階 E-Ink`) 打造的台灣繁體中文直排電子書閱讀器韌體。已完成實機驗證，可流暢閱讀 SD 卡上的繁體與簡體（自動簡轉繁）.epub / .txt 與多套自訂 TrueType 字型（`.ttf`/`.ttc`，含 16MB 等級思源宋體動態切換），並支援 **USB 隨身碟模式** 與 **Wi-Fi 區網傳書**。

---

## 核心架構與功能 (V3.25)

1. **`HalPaperS3` 硬體抽象層與電源管理 (`include/HalPaperS3.h`, `src/HalPaperS3.cpp`)**
   - 預設 **直握 (`540×960`)** 口袋書手感（選單內可隨時切換橫握 `960×540`）。
   - 於 **8MB OPI-PSRAM** 配置 PaperS3 `Panel_EPD` 原生 **`lgfx::grayscale_8bit`** 離屏 `M5Canvas`（零 RGB332 轉換開銷）。
   - **零閃爍刷新策略**：日常翻頁、選單、跳頁鍵盤皆走 6 幀無擦除閃屏的 `epd_fastest`（~220–350ms）；每累計翻閱 **16 頁**、切換橫直握、返回書架、開啟目錄、完成跳頁或手動點擊底部清殘影時才執行一次 `epd_quality` 全局刷新。
   - **閒置預繪下一頁**：書頁靜止約 0.35 秒（刷新波形結束）後，利用閱讀空檔把同章的下一頁排版到第二張 PSRAM 離屏畫布，再分 8 段預先轉成面板 4-bit 緩衝（關閉 M5GFX 自動顯示，轉好但不刷新）。點「下一頁」時只需送出刷新請求並交換兩張畫布的角色，不必排版、轉換或複製。
     - 實測（15.9MB 串流字型、36px、直握、文字滿版頁）：點擊到開始刷新由約 150 ms（頁面含新字時 0.8–1.5 秒）降為約 1 ms；點擊到刷新完成由約 0.40 秒（含新字時 1.0–1.75 秒）降為約 0.25 秒。
     - 準備期間每畫完一個字就輪詢觸控，一有點擊立即中止並改走原本的即時繪製路徑；上一頁、跳頁、跨章、以及準備完成前就翻頁皆維持原行為。預繪頁的狀態列顯示「預繪 Nms」（背景準備耗時），即時繪製頁仍顯示「翻頁 Nms」。
     - 額外佔用約 518KB PSRAM；配置失敗時自動停用此功能。
   - **專案內建修正版 SPI MicroSD 驅動 (`lib/SD/`)**：覆蓋 `arduino-esp32 3.3.7` 內建 `sd_diskio.cpp` 四項嚴重缺陷——(1) 修正 `sdWriteSector()` 誤判 `0x0A/0x0C` 而非 SD SPI 規範 `0x05(接受)/0x0B(CRC拒收)/0x0D(寫入錯誤)` 導致寫入失敗卻靜默回報成功、進而毀損 FAT32 目錄與檔案的根因；(2) 修正 `sdWait()` 嚴格等待 `MISO == 0xFF`、寫入忙線逾時提高至 `2000ms` 並定期讓出 RTOS Tick；(3) 補齊 CS 拉高後必備 8 時脈（`SD SPI 7.2.1`）與寫後忙線等候 + `CMD13` 驗證；(4) 全系統強制純單扇區 `CMD17`/`CMD24`（杜絕 `CMD18`/`CMD25`），附 4 次自動重試與 CRC 異常自動降頻（`8→4→2MHz`）。
   - **超穩健 SPI MicroSD**（`CS=47, SCK=39, MOSI=38, MISO=40`）：閱讀採 **`4MHz`**、Wi-Fi 傳書採 **`2MHz`**、USB 供電隨身碟模式採 **`8MHz`**（遇 CRC 重試自動降頻），開放同時 10 個開檔控制代碼；重掛前執行 540-byte + `CMD12` + `CMD0` 硬解鎖復位。
   - **GT911 靈敏觸控**：以 `wasReleased()` 搭配 180ms 防彈跳與 `8ms` 主迴圈輪詢；背景預繪下一頁期間以 `pumpTouch()` 持續輪詢，期間完成的點擊會保留給下一次 `pollTouch()` 處理。
   - **USB 感知兩段式智慧省電休眠**：
     - **插著 USB 或充電中**（結合 `M5.Power.isCharging()` 與 TinyUSB `UsbMassStorage::isUsbHostActive()`）：自動略過階段一與階段二**所有自動休眠**並持續重置閒置計時（拔除 USB 後才重新起算），維持即時響應與序列埠暢通；若手動點選選單 `立即休眠` 仍可立即休眠。
     - 階段一（純電池供電）：閱讀畫面閒置 120 秒後進入觸控喚醒 Light Sleep（`GPIO 48` 觸控中斷）；睡前暫停字型讀卡、卸載 SD 並以 `gpio_hold_en` 鎖定 `SD_CS=HIGH`，喚醒後重掛 SD 並續用記憶體中的字型與字形快取（V3.17 實測恢復約 0.25 秒，原為 1.5 秒且快取全失）。
     - 階段二（純電池供電或手動休眠）：閒置達設定時間（`關閉 / 5 / 10 / 30 分鐘`）或手動按 `立即休眠` 時，保存進度、保留當前書頁並於底部蓋上休眠橫幅，呼叫 `M5.Power.powerOff()`（電池供電切斷 `GPIO 44` PWR_HOLD 趨近 0 µA）並於 USB 供電手動休眠時 fallback 進入 ESP32-S3 Deep Sleep。

2. **`FontManager` 原生 FreeType 渲染、1MB 讀檔快取與 E-Ink 墨水強化 (`include/FontManager.h`, `src/FontManager.cpp`)**
   - 直接呼叫 FreeType 2.4.12 原生 API + 自研 **O(1) 2.5MB PSRAM LRU 點陣快取**，並以直接記憶體寫入 (`grayscale_8bit` framebuffer) 繪製字形。
   - 內建 **1MB（256 × 4KB）PSRAM 區塊快取 (`BufferedSdFile`)**，以 512B 扇區為單位填入（只讀 FreeType 實際要的扇區），底層經內部 SRAM Bounce Buffer 讀取並附帶 **SD I/O 失敗斷路保護**。
   - **字型檔直接按扇區讀取（V3.17）**：開啟 >4MB 的串流字型時，先以 `SD.mapFile()` 查出檔案在記憶卡上的實際位置（並以 FatFs 讀到的首、中、尾扇區交叉檢查），之後以純 `CMD17` 直接讀扇區（唯讀，不寫入記憶卡）。原本經檔案 API 的讀法每次定位要 11–14 ms、且每次多讀整塊 4KB。實測（15.9MB 字型、36px）：每個新字由約 30–35 ms 降為約 6 ms、字型載入由 1.26 秒降為 0.60 秒。查不到位置或檢查不符時自動退回檔案 API 讀法。
   - **自動字重探測與 E-Ink 高對比墨水曲線**：載入字型時自動量測「書」字 32px 筆畫墨水密度，針對細字或 Google Fonts 可變字型（如 ExtraLight `wght=200`）自動套用 `FT_Outline_Embolden` + `FT_LOAD_NO_HINTING`，搭配純黑對比曲線（`alpha >= 112` 鎖純黑 `0x00`），徹底解決 `epd_fastest` Bayer 抖動發淡問題。
   - **多字型動態掃描與自動備援**：自動掃描 `SD:/fonts/` 內所有 `.ttf` / `.ttc` 字型檔（不再侷限於 `default.ttf`，支援完整 UTF-8 中文檔名），掃描時預讀 4-byte 標頭自動辨識並標記不支援的 CFF `.otf`（魔數 `OTTO`）；≤4MB 的精簡 TTF 自動整檔常駐 PSRAM，>4MB 走串流快取；若原本選用字型遭刪除，自動遞補第一個可用 TrueType 字型。
   - **單字級自動補字 Fallback**：遇到 TTF 缺字時自動單字以 `efontTW_24` 補繪，絕不留白。
   - `releaseSdHandle()`：每次重掛 SD 卡、進入 USB 隨身碟／Wi-Fi 傳書或 Light Sleep 前呼叫。按扇區讀取的串流字型沒有開著的檔案控制代碼，此時只暫停讀卡，FreeType 字型、字形快取與區塊快取都留在記憶體；重掛後若字型檔大小與修改時間未變就直接續用（約 55 ms），否則才重新載入。暫停期間只用快取裡的字形。

3. **`VerticalLayoutEngine` 台灣繁體直排排版引擎 (`include/VerticalLayoutEngine.h`, `src/VerticalLayoutEngine.cpp`)**
   - 右上角起筆、由上而下直排、由右向左換行，支援段首 2 字縮排（跨頁續段不重複縮排）。
   - **台灣教育部直排標點自動置換**：`（）→︵︶`、`「」/“”→﹁﹂`、`『』/‘’→﹃﹄`、`【】→︻︼`、`《》→︽︾`、`〈〉→︿﹀`、`〔〕→︹︺`、`∶→：`、`—/─→︱`、`…→⋮`（破折號與刪節號採銳利向量幾何繪製），相容簡體橫排書的彎引號。
   - **標點強制居中**（`。，、；：！？` 依真實墨跡邊界置中於字格）與 **避頭點 / 避尾點禁則處理 (Kinsoku Shori)**。

4. **`EpubStreamReader` 書庫掃描與串流解析 (`include/EpubStreamReader.h`, `src/EpubStreamReader.cpp`)**
   - 支援 **單層分類書櫃（Collections）**：透過 `scanDirectory()` 依目前所在目錄分層掃描——於 `/books` 根目錄將一層子目錄（`[分類]`）置頂排列、接著列該層書籍與尾端內建示範書；點進 `/books/<分類>` 後僅列該分類內的 `.epub` / `.txt`（無示範書雜訊）。另保留 `scanBooks()` 涵蓋一層子目錄供「關於本機」總書數與 USB 隨身碟書庫異動偵測使用。
   - **安全解壓與純單扇區讀取**：包含 ZIP local header 在內全面走 `sdReadSafe()`（嚴格對齊 512B 邊界、純 `CMD17` 單扇區經內部 SRAM Bounce Buffer 讀取至 PSRAM，實測 250+ 頁大型 EPUB 章節穩定解壓）；ZIP raw DEFLATE 解壓器 `lgfx_tinfl_decompressor` 配置於 **PSRAM Heap**（避開 11KB Stack Overflow），並搭配 `24KB loopTask` Stack。
   - **健壯 XHTML 清理**：正確處理 `<head>`/`<style>`/`<script>`/`<title>`/`<svg>` 巢狀與自閉合標籤及 HTML 註解 `<!-- ... -->`，並濾除 Calibre 等工具產生的 HTML 縮排空白以保留段首 2 字縮排。
   - 支援 XML 命名空間前綴容錯（`opf:manifest` / `opf:spine`）、大小寫忽略路徑、`toc.ncx` 真實章節標題提取；大型 `.txt` 自動依換行切分為 **32KB 虛擬章節** 防止看門狗超時。
   - 各章節分頁偏移量自動快取至 SD 卡 `/.cache/*.idx`（附版面與簡繁模式雜湊校驗，並經 `sdReadSafe()` 安全讀回）；跨章翻頁與目錄跳章遇 SD 瞬斷皆自動重掛重試並保留原章狀態。

5. **`ScToTcConverter` 內建 OpenCC 簡轉繁引擎 (`include/ScToTcConverter.h`, `include/ScToTcTable.h`, `src/ScToTcConverter.cpp`)**
   - 內建 OpenCC `STCharacters + TWVariants` 排序字表（2,720 組 BMP 簡→台灣繁體字對，僅佔 ~10.6KB Flash、**0 Bytes RAM**，O(log N) 二分搜尋）與常見同形詞修正（如 `干旱→乾旱`、`干枯→乾枯`、`关系→關係`、`头发→頭髮`、`英里→英里`、`库布里克→庫布里克` 等）。
   - 提供 **`簡繁：[自動] [開] [關]`** 三段模式（預設 **自動**）：透過 64 個純簡體高頻字探針自動辨識簡體書，繁體書零誤轉、簡體書同步轉換書架書名、頂部標題、目錄章節與內文，完整命中 `default.ttf`（思源宋體 TC）零缺字。

6. **`SettingsStore` 設定與斷電續讀 (`include/SettingsStore.h`, `src/SettingsStore.cpp`)**
   - 使用 **ESP32 NVS (`Preferences`)** 保存字級、行距、簡轉繁模式、自動休眠時間、橫直握方向、字型路徑、最後開啟書籍。
   - 每本書獨立進度（章節 + Byte Offset）存於 SD `/.cache/prog_<hash>.dat`，並同步鏡像最新進度至 NVS；開機自動回到上次停下的那一頁。

7. **`WifiTransferServer` Wi-Fi 區網傳書與單層分類管理 (`include/WifiTransferServer.h`, `src/WifiTransferServer.cpp`)**
   - 容錯搜尋 SD 根目錄的 `wifi.cfg` / `wifi.cfg.txt` / `wifi.txt`（忽略大小寫、自動去 UTF-8 BOM、略過空行與 `#` 註解，同時相容兩行純文字與 `SSID=... / PASS=...`），以 12 秒逾時連入家中 2.4GHz STA + mDNS (`http://vbook.local/`)；未設定或失敗時自動切換 SoftAP 熱點（`VBook-PaperS3` / `12345678` / `http://192.168.4.1/`）並於螢幕狀態欄回報原因。**安全提醒**：SoftAP 預設密碼為公開韌體的固定值，建議自行修改 `include/WifiTransferServer.h` 的 `kDefaultApPass` 後重新編譯，或優先設定 `wifi.cfg` 走家中 Wi-Fi STA 模式。
   - **電子書專用安全傳輸（`.epub` / `.txt`，單檔 ≤ 5 MB）與單層分類管理**：因 PaperS3 的 MicroSD 槽共享 `3V3_L2` 電源，Wi-Fi 傳書專注於 `/books` 及單層子目錄 `/books/<分類>` 管理，支援於瀏覽器 **新建分類 (`/api/mkdir`)、點進分類直接上傳 (`X-Target-Dir`)、書籍移動分類／改名與分類改名 (`/api/rename`，皆自動遷移閱讀進度檔 `prog_*.dat`)、以及帶書單清單確認彈窗的分類刪除 (`/api/delete`)**；字型檔（`.ttf`/`.ttc`）與 >5MB 大檔請改用 **USB 隨身碟模式**。
   - **FAT32 安全防護**：所有目錄操作先檢核 SD 熔斷狀態與嚴格單層白名單路徑，刪除分類時先完整收集子檔並關閉目錄控制代碼才逐筆 `SD.remove()` + `vTaskDelay(15)` + `SD.sync()` 再 `SD.rmdir()`，全程紀錄至循環日誌 `SdLogger`。
   - **128KB PSRAM 暫存高速二進位上傳與原子提交**：進入傳書自動將 SD SPI 降至 **2MHz**（`SPI.begin(..., -1)` 杜絕硬體 SS 與軟體 CS 衝突）、Wi-Fi TX 設為 **8.5dBm**；網頁採純二進位 `/api/upload_raw` 串流寫入 **128KB PSRAM 緩衝**，再以 512B 內部 SRAM 純 `CMD24` 寫入 `/.cache/_upload.tmp`，驗證大小無誤才原子搬移至 `/books/`；若遇 SD I/O 異常立即停寫日誌與暫存檔以保護 FAT 檔案系統，離開時自動執行 540-byte 硬解鎖並恢復 4MHz 高速閱讀。
   - **即時結束回應與網頁檢視日誌**：所有 HTTP 回應附帶 `Connection: close` 避免瀏覽器長連線卡住觸控、底部結束鈕擴大為滿版感應區並點擊即顯示關閉進度；網頁底部另提供 `/api/logs` 檢視循環除錯日誌。

10. **`SdLogger` 有限容量循環 SD 除錯日誌 (`include/SdLogger.h`, `src/SdLogger.cpp`)**
    - 寫入隱藏目錄 `SD:/.logs/vbook_0.log`～`vbook_2.log`，嚴格上限 **3 檔 × 64KB（總計 ≤ 192KB）** 自動輪替刪除最舊檔案，絕不寫爆記憶卡。
    - 採 512B 內部 SRAM 緩衝與「寫完即關閉控制代碼」設計（純 `CMD24` 單扇區寫入），於 USB 隨身碟模式、SD 重掛與休眠前自動暫停寫入，完整記錄開機狀態、Wi-Fi 上傳前後目錄清單、搬移結果與錯誤診斷。

8. **`UsbMassStorage` USB 隨身碟模式 (`include/UsbMassStorage.h`, `src/UsbMassStorage.cpp`)**
   - 啟用 TinyUSB 複合裝置（`-DARDUINO_USB_MODE=0` + `-DARDUINO_USB_CDC_ON_BOOT=1`），同時提供序列埠除錯（支援 1200bps 自動進入燒錄模式）與 USB 隨身碟功能（平常維持未掛載狀態，不影響正常閱讀）。
   - **插線 3 秒詢問彈窗**：偵測到電腦 USB 連線時（純充電器不觸發）浮動詢問是否進入隨身碟模式，**預設為「否」**，畫面繪製完成後 3 秒內未操作即自動略過。
   - **安全磁區存取、快速掛載與防看門狗餓死**：進入前自動儲存進度、拍攝 `/books` 書單快照、釋放全部 SD / TTF 控制代碼並執行 `SD.sync()`；**先以 `epd_fastest`（~220ms）瞬刷顯示單一 Exit 畫面再掛載 SCSI 磁碟**，避免 1.3s 全局刷新與 Windows 讀取 LBA 0 衝突；USB 供電且關閉 Wi-Fi 下以 **`8MHz`** 搭配 4KB（8×純 `CMD17`/`CMD24`）單鎖批次讀寫加速掛載與傳輸（遇任何 CRC 拒收皆嚴格重試並自動降頻，絕不靜默丟棄寫入），每 ~20ms 主動 `vTaskDelay(1)` 讓出 `usbd` 任務避免觸發 Watchdog。退出後於 `SdLogger` 記錄完整磁區讀寫與底層重試統計。
   - **退出智慧返回**：退出後安全卸載、重掛 SD 與字型並比對 `/books` 異動——若有新增／刪除／變更書籍則自動跳回**書架**更新書單；若未改動書庫則無縫返回**原本閱讀的那一頁**。

9. **`ReaderUi` 介面、延遲重排與快速跳頁 (`include/ReaderUi.h`, `src/ReaderUi.cpp`)**
   - 閱讀頂部 (`46px`) 與底部 (`42px`) 狀態列全面採用清晰 **24px (`efontTW_24`)** 大字，全介面符號皆採用 `efontTW_24` 原生字元（`× / ← / → / ●`），零缺字方格。
   - **快速跳頁／跳章視窗 (`UiMode::JumpModal`)**：點擊閱讀頂部右半邊「章節／頁次」開啟，提供直握／橫握雙版面、章節 `-5/-1/+1/+5`、頁數 `-10/-1/+1/+10`、0–9 數字鍵盤、首頁／末頁快捷鍵，確認跳轉後自動執行全局刷新清除殘影。
   - 中央懸浮設定選單採「**延遲重排**」：調整字級 / 行距 / 字型 / 簡繁 / 休眠時僅秒刷選單按鈕，關閉選單返回閱讀頁時才一次套用重排並保留閱讀位置。
   - 書架與目錄底部翻頁列加高至 `76px`（`146×52` 大按鈕並擴大左右下角直達邊框感應區），單手翻頁一按即中；目錄選章立即顯示 `正在開啟第 X 章…` 回饋。
   - **字型選擇頁面 (`UiMode::FontPicker`)**：可從**書架頂部「字型」**或**閱讀設定選單「字型」列**開啟全螢幕清單（支援直／橫握與全 24px 大字），完整列出 `SD:/fonts/` 各字型中文檔名、檔案大小、常駐／串流模式、`TTF/TTC/內建` 格式徽章與目前使用中標記（並標示不支援的 CFF `.otf`）；支援一鍵切換、即時重新掃描與套用後自動全局刷新清殘影。
   - **關於本機頁面 (`UiMode::About`)**：可從**閱讀設定選單**或**書架**頂部點擊「關於」開啟（支援直／橫握雙版面、全 24px 清晰大字），即時顯示韌體版號、Build 日期時間、作者 (`github.com/johnsontylu`)、MicroSD 總容量／已用／剩餘容量與進度條、書庫本數、MCU／Flash、PSRAM 進度條、SRAM Heap、電池與 USB 供電狀態、字型與開機運行時間。

---

## 觸控操作說明 (GT911)

| 畫面模式 | 觸控區域 | 功能 |
| :--- | :--- | :--- |
| **閱讀模式** | 左側 1/3 | 下一頁（直排由右向左翻頁；橫排模式對調為上一頁） |
| **閱讀模式** | 右側 1/3 | 上一頁（橫排模式對調為下一頁） |
| **閱讀模式** | 中央 1/3 或 頂部左半邊（書名） | 喚出中央懸浮設定面板 |
| **閱讀模式** | 頂部右半邊（章節／頁次） | 喚出 **快速跳頁／跳章** 數字鍵盤視窗 |
| **閱讀模式** | 底部狀態列 | 立即執行 `epd_quality` 全局刷新清殘影 |
| **快速跳頁** | 面板內按鈕 / 0–9 鍵盤 | 指定目標章節與頁碼，按 `前往跳轉` 直達並清殘影 |
| **懸浮設定** | 面板內按鈕 | 字級 (`24-40`) / 行距 / 排版 (`直排·橫排`，per-book 記憶) / 字型 / 簡繁 (`自動·開·關`) / 休眠 / 橫直握 / 立即休眠 / TOC / Wi-Fi 傳書 / 書架 |
| **懸浮設定** | 面板外空白處或 `× 關閉` | 關閉選單並套用版面變更返回閱讀 |
| **書架模式** | 書籍卡片 / 頂部按鈕 / 底部翻頁區 | 開啟續讀書籍、`繼續閱讀`、`字型`、`Wi-Fi傳書`、`重掃SD`、`關於`、`← 上一頁` / `下一頁 →` |
| **字型選擇** | 字型卡片 / `重掃` / `× 返回` / 翻頁區 | 瀏覽 `SD:/fonts` 全部字型與大小、一鍵動態切換（從閱讀進入選完即回書頁並清殘影） |
| **關於本機** | 右上 `× 返回` 或 底部 `返回` | 檢視版號、Build 日期、作者、SD 空間與記憶體等硬體資訊並返回原頁 |
| **USB 詢問彈窗** | `是，進入` / `否（預設）` / 彈窗外 | 3 秒內選擇是否進入 USB 隨身碟模式（預設否並自動略過） |
| **USB 隨身碟** | 底部 `Exit 退出隨身碟模式` | 卸載磁碟、重掛 SD 並依 `/books` 是否異動智慧返回書架或原閱讀頁 |

---

## 開發環境、編譯與燒錄指南 (Windows PowerShell)

### 1. 本機開發工具位置
- **Python 3.12**：`%LOCALAPPDATA%\Programs\Python\Python312\python.exe`
- **PlatformIO CLI (6.2.0)**：`%LOCALAPPDATA%\Programs\Python\Python312\Scripts\pio.exe`
- **Git**：`C:\Program Files\Git\cmd\git.exe`

### 2. 編譯與燒錄指令
> **重要（Windows 繁體中文環境必加）**：`esptool v5` 進度條包含 Unicode 方塊字元，在預設 `cp950` 下會觸發 `UnicodeEncodeError`，燒錄前務必設定 `PYTHONUTF8=1` 與 `PYTHONIOENCODING=utf-8`。

```powershell
cd <專案目錄>\m5papers3-vbook
$env:PYTHONUTF8 = "1"
$env:PYTHONIOENCODING = "utf-8"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$env:PATH = "C:\Program Files\Git\cmd;$env:LOCALAPPDATA\Programs\Python\Python312\Scripts;$env:PATH"

# 1. 僅編譯（產出 .pio\build\m5stack-papers3\firmware.bin）
pio run

# 2. 燒錄至 PaperS3（請將 COMx 換成裝置管理員實際埠號，或省略 --upload-port 自動偵測）
pio run -t upload --upload-port COMx

# 3. 開啟序列埠監控 (115200 bps)
pio device monitor -b 115200 -p COMx
```

### 3. M5Stack PaperS3 進入下載模式操作
V3.6 啟用 TinyUSB 複合模式後，平常正常開機插著 USB 時可直接透過 **1200bps 觸發自動重啟進入下載模式**（`pio run -t upload` 或以 1200bps 開關一次序列埠即可自動切出燒錄埠）。
若裝置休眠中或無法自動切入 ROM Bootloader，亦可手動進入：
1. 保持 USB Type-C 資料線連接電腦。
2. **長按機身側邊電源鍵 2～3 秒，直到背面狀態燈閃紅燈**後放開，即進入下載模式（ESP32-S3 USB `VID:PID=303A:1001`）。
3. 執行 `pio run -t upload --upload-port COMx`（若已編譯完成，亦可直接呼叫 `esptool` 寫入 `0x10000 .pio\build\m5stack-papers3\firmware.bin` 省去相依性掃描時間）。
4. 手動進入下載模式時，燒錄完成後的一般重置（`--after hard-reset`）離不開下載模式，畫面不會更新；請改用 `esptool --after watchdog-reset chip-id` 重置（實測可行）。
5. 實測觀察（原因尚未查明）：1200bps 觸發偶爾會變成裝置直接重開機而沒有出現燒錄埠（開機日誌為 `reset=5 rom=8/8`）；再觸發一次即可進入下載模式。V3.16 開發時 3 次都發生在「上一次由燒錄工具重置開機」之後，但 V3.17 開發時同樣情況下 3 次都正常，所以這個規律並不成立。

### 3.1 USB 序列埠診斷指令（115200 bps，單一字元）
| 指令 | 功能 |
| :--- | :--- |
| `L` | 輸出電源狀態、SD 驅動重試統計與 `SD:/.logs/vbook_0.log` |
| `S` | 輸出目前狀態及 `[MEM]`：可供位元組存取的內部 SRAM 剩餘量、最低剩餘量、最大連續區塊，PSRAM 最大連續區塊，以及字形快取筆數、已用量與已配置池容量（KB） |
| `N` / `P` | 下一頁 / 上一頁（與觸控點擊走同一條路徑） |
| `B` | 翻頁基準測試：模擬正常閱讀節奏（等下一頁準備好才翻），往前翻最多 10 頁再翻回原頁 |
| `b` / `R` | 同上，但固定停頓 150 ms / 600 ms（準備到一半就翻頁） |
| `V` | 逐頁比對「預繪路徑」與「即時繪製路徑」的畫布與面板緩衝是否逐像素相同 |
| `C` | 關閉字型並清空字形與 SD 區塊快取後重新載入、重畫目前頁，量測冷啟動耗時 |
| `W` | 執行「淺睡喚醒」的同一段恢復流程（暫停字型讀卡、重掛 SD、續用字型）但不真的睡眠，輸出各段耗時 |
| `w` | 同 `W`，但假裝字型檔在這期間被換掉（模擬 USB 隨身碟模式更換字型），應走完整重新載入 |
| `X` | 重新開機（量測開機時間用） |
| `F` | 對開啟中的字型抽 300 個扇區，比對「按扇區直接讀」與「經 FatFs 檔案 API 讀」是否一致 |
| `G` / `g` | 以檔案 API／按扇區讀法從零重新載入字型（搭配 `K` 比較兩種讀法畫出的結果） |
| `K` | 重畫目前頁並輸出畫布與面板緩衝的檢查碼 |
| `M;` | （唯讀）輸出 FAT 磁碟區配置，以及目前日誌檔實際存放的扇區／叢集 |
| `M/路徑;` | （唯讀）輸出指定檔案實際存放的扇區／叢集，例如 `M/fonts/x.ttf;` |
| `M<扇區>,<數量>;` | （唯讀）十六進位傾印指定的原始扇區（一次最多 64 個） |
| `Mc<叢集>,<數量>;` | （唯讀）列出指定叢集在兩份 FAT 中的值與該叢集開頭 96 bytes（檢查檔案系統是否損毀用） |

每次翻頁會輸出一行 `[PERF]`（各階段毫秒數、字形快取命中數與讀取的 SD 扇區數），背景準備完成時輸出 `[SPEC]`。每次開機會在 SD 日誌寫入一行 `[BOOT] perf ms: ...`（開機各階段的時間點，單位毫秒，自韌體啟動起算），`S` 指令也會印出最近一次的內容。

### 4. MicroSD 卡準備（FAT32，建議 ≤32GB）
將 `sdcard_template/` 內容複製到 SD 卡根目錄：
```text
SD:/
├── books/            <- 放入繁體或簡體 .epub / UTF-8 .txt（簡體書自動轉台灣繁體直排；支援一層子目錄）
├── fonts/            <- 可自由放入多套 TrueType (.ttf / .ttc) 繁體字型（支援中文檔名，於介面內隨時切換；勿用 CFF .otf）
├── .cache/           <- 系統自動管理分頁索引 (*.idx)、進度 (*.dat) 與 Wi-Fi 上傳暫存檔
├── .logs/            <- 系統循環除錯日誌 (vbook_0..2.log，嚴格上限 3×64KB = 192KB)
└── wifi.cfg          <- (選配) 放於 SD 根目錄（亦容錯 wifi.cfg.txt / wifi.txt），第 1 行 2.4GHz SSID、第 2 行密碼
```

---

## 專案目錄結構

```text
m5papers3-vbook/
├── platformio.ini                 # ESP32-S3R8, 16MB Flash, qio_opi 8MB PSRAM, 24KB loopTask stack
├── partitions.csv                 # 16MB Flash 分區表 (app0/app1 各 6MB + 3.9MB SPIFFS)
├── include/
│   ├── ofr_psram_shim.h           # C++ 限定 shim，讓 FreeType ftsystem.cpp 連結 ps_malloc 進 PSRAM
│   ├── HalPaperS3.h               # PaperS3 顯示 (grayscale_8bit / epd_fastest) / 4MHz SD / GT911 / USB 感知休眠
│   ├── FontManager.h              # 原生 FreeType + 2.5MB 點陣快取 + 1MB PSRAM 讀檔快取（按扇區直接讀字型檔）+ 自動加粗與 E-Ink 墨水曲線
│   ├── VerticalLayoutEngine.h     # 台灣繁體直排引擎 + 標點置換居中 (含簡體引號轉直排) + 避頭尾點
│   ├── EpubStreamReader.h         # 書庫掃描 + 512B CMD17 安全 SD 讀取 + Heap DEFLATE 解壓 + XHTML 清理 + TOC
│   ├── ScToTcConverter.h          # OpenCC 標準簡轉繁轉換引擎 (自動偵測 / 強制開 / 關) + 同形詞修正
│   ├── ScToTcTable.h              # 自動產生的 2,720 字 OpenCC STCharacters + TWVariants 排序字表 (~10.6KB Flash)
│   ├── SettingsStore.h            # NVS 設定持久化 + SD/NVS 每本書進度存檔
│   ├── WifiTransferServer.h       # 容錯 wifi.cfg 讀取 + STA/SoftAP Wi-Fi + HTTP 多檔串流傳書與書庫管理
│   ├── UsbMassStorage.h           # TinyUSB 複合裝置 (CDC+MSC) + 512B SRAM 單扇區 SD 隨身碟 + 防 WDT 讓出機制
│   ├── SdLogger.h                 # 有限容量循環 SD 除錯日誌 (3×64KB, 512B SRAM 純 CMD24 寫入)
│   └── ReaderUi.h                 # 24px 狀態列 / 快速跳頁 / 懸浮設定 / TOC / 書架 / 字型選擇 / Wi-Fi / USB / 關於介面
├── src/
│   └── *.cpp
├── lib/
│   ├── SD/                        # 修正版 SPI MicroSD 驅動（覆蓋 arduino-esp32 內建 SD 函式庫；另提供 SD.mapFile() 查詢檔案在卡上的位置）
│   └── tinyxml2/                  # 官方 leethomason/tinyxml2 v10.0.0
└── sdcard_template/               # SD 卡目錄範本
```

---

## V3.25 更新紀錄
- **降低大型書籍的內部 SRAM 用量**：字形索引、LRU 節點與點陣移至 PSRAM，按需分配每塊最多 256 KB、合計上限 2.5 MB 的記憶體池。快取空間不足時優先淘汰最久未用的字形，無法快取仍直接繪製。保留原有預繪與刷新時機。
- **書籍索引**：ZIP 項目、章節路徑與標題、解析期間的 OPF／NCX 對照表改用 PSRAM。序列埠 `S` 新增 `[MEM]`，可比對連續翻頁前後的記憶體與快取使用量。

## V3.24 更新紀錄
- **開源準備**：新增 MIT `LICENSE`；About 頁面作者改顯示 `github.com/johnsontylu`（移除 email）。

## V3.23 更新紀錄
- **字級 / 行距 / 字型改為 per-book 記憶**（與排版方向相同）：進度檔升版 VBP3（相容讀 VBP1/VBP2），NVS 鏡像同步。開啟書籍時套用該書設定；未設定過的書繼承目前設定，之後在選單調整即寫入該書。字型以路徑記錄，檔案不存在時自動 fallback。

## V3.22 更新紀錄
- **新增橫排閱讀模式（per-book 記憶）**：閱讀設定選單新增「排版 [直排] [橫排]」，預設直排；選擇依書籍記錄於進度檔（`prog_*.dat` 升版 VBP2，相容讀取舊版）與 NVS 鏡像，下次開啟同一本書自動恢復。排版方向與握持方向（直握/橫握）完全獨立。
  - 橫排引擎為直排演算法的轉置：左至右、由上而下，不做直排標點替換與置中，避頭尾禁則鏡像套用（閉合標點不落行首、可 hang 入右邊界；開啟引號不落行尾），段首 2 字縮排保留；v1 維持等寬字格。
  - 章節不變，章內分頁依排版各自計算（layout hash 納入方向，直/橫排 `.idx` 快取分開）；切換排版以目前頁 byte offset 為錨點定位，不跳章。
  - 橫排觸控鏡像：右 1/3 下一頁、左 1/3 上一頁、中間選單不變。

## V3.21 更新紀錄
- **修復大型合集 EPUB（400+ 章節，如 4.8MB《村上春樹長篇代表作品集》）開啟時內部 SRAM 耗盡 Panic 重啟**：
  - 將 `lib/tinyxml2` 的 `MemPoolT` 4KB 節點池配置導向 **8MB OPI-PSRAM (`ps_malloc`)**，大幅降低解析巨型 `content.opf` 與 `toc.ncx` 的內部 SRAM 壓力。
  - 重構 `EpubStreamReader::parseEpubStructure()` 與 `enrichChapterTitlesFromNcx()`：以獨立作用域嚴格分段釋放 `containerDoc` → `opfDoc` + `manifest` → `ncxDoc`（避免同時駐留），並以精簡排序 `std::vector` 取代 `std::unordered_map`。

## V3.20 更新紀錄
- **`/.cache` 目錄衝突自癒修復（根治 Wi-Fi 上傳秒斷線與進度無法儲存）**：
  - `HalPaperS3::ensureDirectory()` 與 `WifiTransferServer` 改為驗證 `isDirectory()`；若系統必要目錄（如 `/.cache`）遭一般檔案佔用，自動記錄日誌、移除該檔案並重建正確目錄與 `SD.sync()`，避免所有進度檔 (`prog_*.dat`) 與 Wi-Fi 暫存檔 (`_upload.tmp`) 靜默寫入失敗。
  - `WifiTransferServer::abortUploadWithError()` 補齊 `cli.flush()` 與優雅延遲關閉，確保瀏覽器顯示完整中文錯誤訊息，且開暫存檔失敗時不再誤觸 SD 永久熔斷。
- **短書名／分類名全字表簡轉繁自動偵測（修復 `边境·近境`、`危险的维纳斯` 缺字方格）**：
  - `ScToTcConverter::isLikelySimplifiedUtf8()` 針對短標題（≤60 字）由原本 64 字探針擴大至完整 2,720 字 OpenCC 字表（搭配 62 字繁簡同形多義字排除表，涵蓋 2,650+ 個純簡體字），繁體書名零誤轉、簡體書名不再殘留 `efontTW_24` 缺字方格 `□`。

## V3.19 更新紀錄
- **精準電量估算與充電狀態顯示（修復插電直接顯示 100%）**：
  - `HalPaperS3` 取代 `M5.Power.getBatteryLevel()` 的粗略線性公式（原本 ≥4100mV 即強制 100% 且忽略 `CHG_STAT`），改以 8 次 ADC 取樣去頭尾平均 (`getBatteryVoltageMv()`) 搭配 1S 3.7V 鋰聚合物非線性 OCV-SoC 對照表計算百分比。
  - 結合 PaperS3 硬體 LGS4056H 充電狀態腳 (`CHG_STAT`) 區分三態：`充電中`（依實機校準扣除 110mV 充電壓升補償並強制封頂 `99%`，介面顯示 `充電XX%`）、`已充飽`（接 USB 且 `CHG_STAT` 停充且 ≥4100mV，顯示 `滿電100%`）、`電池供電`（顯示 `電量XX%`）。
  - 主迴圈每 1.5 秒輕量監測插拔線／充飽狀態切換（充電中每 60 秒追蹤電量變化 ≥2%），免翻頁即以無閃爍局部刷新自動更新閱讀底條、書架與關於頁電量顯示。
  - 「關於本機」頁面與序列埠 `L` 診斷指令同步顯示即時電池毫伏電壓（如 `4.17V` / `batMv=4169mV`）與充電狀態。

## V3.18 更新紀錄
- **書架單層分類書櫃（Collections）**：
  - 以 `SD:/books/` 底下的實體一層子目錄作為分類；書架根目錄將 `[分類]` 卡片置頂、書籍置後、內建示範書僅留於 `/books` 尾端。
  - 點進分類後頂部顯示分類名稱、每頁最上方固定 `← 返回書架` 導覽列（返回時還原 `/books` 原先頁碼）；從閱讀頁點「返回書架」自動定位至目前閱讀書籍所屬分類；分類名稱與書名同步套用 `ScToTcConverter` 簡轉繁。
- **Wi-Fi 傳書網頁單層分類管理與 FAT32 防護**：
  - 網頁新增麵包屑導覽、`/books` 頂層 `+ 新建分類`、點進分類直接上傳（`X-Target-Dir`）、書籍「移動分類／改名」與分類「改名」功能；搬移與改名皆自動遷移 `/.cache/prog_<hash>.dat` 與 NVS `lastBookPath` 保留閱讀進度。
  - 刪除分類新增內嵌確認視窗：若分類非空會列出內含書名清單（超過 10 本列前 10 本與總數）要求二次確認；後端先收集檔名並關閉目錄控制代碼才逐檔刪除 + `vTaskDelay(15)` + `SD.sync()` 再 `SD.rmdir()`，嚴守 SD 異常熔斷保護並完整寫入 `SdLogger` 除錯日誌。

## V3.17 更新紀錄
- **休眠回來更快**（實測條件：15.9MB 串流字型、36px、直握、《村上收音機》；開機時間是插著 USB 用軟體重開機量的，自韌體啟動起算到送出第一頁）：
  - 開機到送出第一頁：6.2 秒 → 2.3 秒（之後的全刷約 1.3 秒不變）。按電源鍵開機另有上電後的初始化時間（V3.16 的紀錄中約多 0.6–0.8 秒，尚未細分原因），V3.17 的實際數字可由 SD 日誌的 `[BOOT] perf` 讀到。
  - 淺睡（2 分鐘閒置）喚醒後的恢復：1.53 秒 → 0.25 秒，且字形快取不再被清空（喚醒後準備下一頁：4.2 秒 → 38 ms）。此路徑是用序列埠 `W` 指令執行同一段恢復流程量的，沒有真的進入睡眠。
- **做法**：字型檔改為查出卡上位置後直接按扇區讀、只讀需要的扇區（詳見上方 `FontManager` 說明）；SD 重掛後續用記憶體中的字型與快取；開機時把字型清單掃描與目錄清單日誌移到第一頁送出之後、移除 `setup()` 開頭的 200 ms 等待、有續讀書籍時不再先掃描書庫。
- **驗證**：300 個扇區兩種讀法比對一致（含 SD 重掛之後）；同一頁用兩種讀法各自從零重畫，畫布與面板緩衝檢查碼相同；預繪頁比對與翻頁基準測試結果與 V3.16 相同。
- **診斷**：序列埠新增 `W` / `X` / `F` / `G` / `g` / `K` 指令；開機各階段時間寫入 SD 日誌。

## V3.16 更新紀錄
- **閒置預繪下一頁**：閱讀時在背景把下一頁排版並預先轉成面板緩衝，點「下一頁」只需啟動刷新（詳見上方 `HalPaperS3` 說明與實測數字）。畫面更新改由 `HalPaperS3` 明確呼叫 `M5.Display.display()`（`setAutoDisplay(false)`）。
- **翻頁計時與診斷指令**：序列埠新增 `S` / `N` / `P` / `B` / `b` / `R` / `V` / `C` 指令與每頁 `[PERF]` 分段計時；開機日誌加記 ROM 層級重置原因（`rom=CPU0/CPU1`）。

## V3.13 更新紀錄
- **Wi-Fi 傳書專注電子書（`.epub` / `.txt`，上限 5 MB）**：前後端同步禁止經 Wi-Fi 上傳或刪除 `/fonts/` 字型檔與 >5MB 大檔，改導引至穩定的 **USB 隨身碟模式**，徹底杜絕大字型上傳觸發記憶卡鎖死與連帶檔案毀損；PSRAM 緩衝微調為 128KB 以加速中小型電子書落盤。
- **日誌排查修復 4 項底層隱患**：
  1. SD 寫入異常時立即熔斷停止 `SdLogger` 寫入與 `SD.remove()`（僅存 NVS 遺言），避免持續對異常 FAT 寫入造成 `vbook_0.log` 或他檔毀損。
  2. 開機續讀若遇損毀／已刪書籍重試仍失敗，自動記錄原因並清除失效 `lastBookPath`，消除每次開機無謂重掛 SD。
  3. `FontManager` 載入失敗改以 `VBOOK_LOGE` 記錄確切 `FT_Error` 碼；`EpubStreamReader::savePageIndexCache()` 改為 512B 內部 SRAM 純 `CMD24` 寫入。
  4. 進入 Wi-Fi 傳書前同步呼叫 `g_reader.close()` 確保閱讀狀態乾淨。

## V3.12 更新紀錄
- **根治 SPI CS 衝突與 Wi-Fi 大檔上傳瓶頸**：`HalPaperS3::resetSdCardBus()` 修正為 `SPI.begin(SCK, MISO, MOSI, -1)` 解除硬體 SS 與 `SD.h` 軟體 CS 衝突；Wi-Fi 傳書改採純二進位區塊串流 `/api/upload_raw`（取代逐 byte Multipart 解析，大幅縮短傳輸與 Wi-Fi 高負載時間）、升級 **1MB PSRAM 暫存緩衝**、移除寫入中途的多次 `fsync()` 風暴並調降 Wi-Fi TX 至 **8.5dBm** 以降低共享 `3V3_L2` 電源壓降。
- **USB 序列埠即時除錯指令**：透過 USB 序列埠（115200 bps）輸入 `L` 即可直接倒出 `SD:/.logs/vbook_0.log` 與 NVS 遺言記錄，免拔記憶卡除錯。

## V3.11 更新紀錄
- **根治 Wi-Fi 大檔上傳 SD 硬鎖死**：進入 Wi-Fi 傳書自動降速至 **2MHz SD SPI** 並將 Wi-Fi TX 降至 **11dBm**；上傳改採 **256KB PSRAM 暫存分批寫入**（錯開 Wi-Fi 射頻接收與 SD 寫入），每批以 512B 內部 SRAM 純 `CMD24` 寫入後 `flush()` + `15ms` 讓記憶卡完成內部 NAND 抹除；寫入失敗立即回傳精確位元組與 `errno` 並中斷連線。
- **SD SPI 540-byte 硬解鎖與 NVS 鎖卡遺言日誌**：`HalPaperS3::resetSdCardBus()` 加入 `0xFD + 540×0xFF`（CS LOW）與 5 次 `CMD0` 重試，可軟體救回卡在 `CMD24/CMD25` 資料態的記憶卡（退出 Wi-Fi 自動重掛回 4MHz）；`SdLogger` 新增 NVS 內部 Flash 持久化錯誤記錄，即使記憶卡離線，下次掛載仍會自動補寫 `[POSTMORTEM]` 進 `vbook_0.log`。

## V3.10 更新紀錄
- **Wi-Fi 傳書 512B 單扇區寫入與原子提交強化**：徹底移除 `CMD25` 多扇區寫入（改以 512B 內部 SRAM 緩衝 + `setBufferSize(512)` 走純 `CMD24` 寫入、每 32KB `vTaskDelay(1)`、Wi-Fi TX 設 `15dBm`）；上傳改為先寫入 `/.cache/_upload.tmp` 並驗證檔案大小無誤才安全備份並原子搬移至 `/fonts/` 或 `/books/`，杜絕大檔上傳中斷造成目標目錄異常。
- **Wi-Fi 結束按鈕即時回應**：點擊立即刷新「正在關閉 Wi-Fi 並返回書架…」提示、擴大底部滿版觸控區、觸控優先於 HTTP 輪詢、HTTP 回應加 `Connection: close` 避免瀏覽器長連線阻塞，並取消結束時多餘的 NVS Flash 抹除。
- **新增有限容量循環 SD 日誌 (`SdLogger`)**：將開機、Wi-Fi 上傳前後目錄快照、字型切換與 SD 異常同步寫入 `SD:/.logs/vbook_0.log`～`vbook_2.log`（嚴格上限 3×64KB = 192KB，純 `CMD24` 寫完即關），並可在 Wi-Fi 傳書頁直接點擊「檢視日誌 (`/api/logs`)」。

## V3.9 更新紀錄
- **動態多字型選擇器 (`UiMode::FontPicker`)**：支援在 `SD:/fonts/` 自由放入多套 `.ttf` / `.ttc` 繁體字型（免改名 `default.ttf`，完整顯示 UTF-8 中文檔名、檔案大小、常駐／串流標籤與 `● 使用中` 狀態）；可從**書架頂部「字型」**或**閱讀設定選單「字型」**一鍵開啟全螢幕字型清單切換，選完自動存進 NVS 並執行全局清殘影。
- **字型掃描與穩定性強化**：修復長中文檔名按位元組截斷造成 UTF-8 亂碼的 Bug；掃描時自動探測 4-byte 標頭識別並禁選不支援的 CFF `.otf`；若選用字型自 SD 卡刪除自動備援遞補第一個可用 `.ttf`；Wi-Fi 傳書新增 `.ttc` 上傳支援並於傳書前先釋放開啟中的字型控制代碼。

## V3.8 更新紀錄
- **新增關於本機畫面 (`UiMode::About`)**：於閱讀設定選單右上角與書架頂部列加入 **`關於`** 入口，提供直／橫握雙版面資訊卡片，顯示韌體版號 (`V3.8`)、建置日期時間 (`__DATE__ __TIME__`)、作者 (`github.com/johnsontylu`)、MicroSD 總容量／已用／剩餘空間進度條與書庫本數，以及 MCU、Flash、PSRAM 進度條、SRAM Heap、電源狀態、目前字型與開機運行時間。

## V3.7 更新紀錄
- **內建 OpenCC 簡轉繁引擎 (`ScToTcConverter`)**：整合 2,720 組 OpenCC `STCharacters + TWVariants` 排序字表（~10.6KB Flash、0 Bytes RAM）與高頻同形詞修正，於中央選單提供 **`簡繁：[自動] [開] [關]`**（預設「自動」，繁體書零誤轉、簡體書自動轉換書名／目錄／正文，徹底消除繁體思源宋體缺簡體字造成的空白）。
- **簡體橫排 EPUB 排版與標點強化**：修復 `stripXhtmlToPlainUtf8` 遇到 `<head>` 內嵌 `<title>` 提早結束略過導致封面全白與多餘縮排空白的 Bug，清除 Calibre HTML 縮排以還原段首 2 字縮排，並將簡體彎引號 `“ ”` / `‘ ’` 與 `∶` 自動轉為台灣直排 `﹁ ﹂` / `﹃ ﹄` / `：` 及避頭尾禁則。
- **目錄選章與跨章穩定性**：ZIP local header 讀取改走 `sdReadSafe()` 杜絕跨 512B 扇區 `CMD18` 鎖死；目錄選章立即顯示 `正在開啟第 X 章…` 回饋；跨章翻頁加入自動 SD 重掛重試。

## V3.6 更新紀錄
- **USB 隨身碟模式 (`UsbMassStorage`)**：改採 TinyUSB 複合裝置（`-DARDUINO_USB_MODE=0`，同時保留序列埠與 1200bps 自動進燒錄模式）；插上電腦彈出 3 秒詢問視窗（預設「否」自動略過），點「是」後以單一 `Exit` 畫面將 MicroSD 掛載至電腦直接讀寫 `/books`、`/fonts`、`/wifi.cfg`。
- **退出智慧返回 & 磁碟穩定性**：讀寫採 512B 內部 SRAM Bounce Buffer 單扇區存取並於 `usbd` 任務定期 `vTaskDelay(1)` 防止高負載（大檔複製／Windows `chkdsk` 掃描）餓死 `IDLE0` Watchdog；退出時安全卸載重掛 SD，比對 `/books` 異動決定自動進書架或無縫返回原閱讀頁，並避免退出後誤重彈詢問視窗。
- **書架／目錄翻頁觸控優化**：底部翻頁列加高至 `76px`、按鈕加大至 `146×52` 並擴大左右下角感應區；E-Ink 刷新期間持續 `M5.update()` 追蹤按下狀態並將主迴圈輪詢提速至 `8ms`，解決剛回書架時點擊漏接問題。

## V3.5 更新紀錄
- **根治 SD 卡鎖死**：全韌體統一改用 512B 單扇區 `CMD17`（消除 `CMD18` 多扇區錯誤），SD SPI 調為穩健 `4MHz`，`remountSd()` 強化 `SPI.end() + CMD12 + CMD0` 復位，並於 Light Sleep 前安全卸載 SD 與鎖定 `SD_CS=HIGH`。
- **16MB 思源字體加速與墨色優化**：`BufferedSdFile` 升級 1MB PSRAM 扇區對齊快取與 I/O 斷路保護；新增自動筆畫密度探測 + `FT_Outline_Embolden` + E-Ink 純黑對比曲線，解決可變字型與 `epd_fastest` 抖動發淡問題。
- **快速跳頁／跳章視窗**：點擊閱讀右上角「章節／頁次」開啟數字鍵盤跳轉視窗，支援指定章節與頁數，跳轉後自動全局清殘影。
- **UI 與電源細節優化**：替換所有 `efontTW_24` 缺字方格符號；返回書架與開啟目錄自動清殘影；觸控改用 `wasReleased()`；`WifiTransferServer` 容錯讀取 `wifi.cfg` 並顯示錯誤狀態；插著 USB／充電時自動略過 2 分鐘 Light Sleep。

## 授權 (License)

本專案以 [MIT License](LICENSE) 開源，歡迎自由使用、修改與商用。第三方元件（`lib/SD/`、`lib/tinyxml2/`、OpenCC 簡繁表、`M5Unified`、`M5GFX`、`OpenFontRender` / FreeType）保留其原授權，詳見 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。

Portions of this software are copyright © The FreeType Project (www.freetype.org). All rights reserved.
