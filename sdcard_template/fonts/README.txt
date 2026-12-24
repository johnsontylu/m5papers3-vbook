請將您喜愛的繁體中文 TrueType 字型檔（.ttf 或 .ttc，可保留原始中／英文檔名，無需改名為 default.ttf）放入此資料夾（即 SD:/fonts/）。

在閱讀器中可從「書架 -> 字型」或「閱讀設定選單 -> 字型」開啟字型選擇頁，隨時動態切換不同字型並自動記憶設定。

推薦台灣繁體直排開源字型（皆支援直排專用標點符號 Unicode U+FE31~U+FE44）：
1. 思源宋體 TC (Source Han Serif TC / Noto Serif TC，請選 TrueType .ttf) — 紙本小說最佳閱讀體驗
2. 芫荽體 (Iansui .ttf) — 台灣教育部標準字形，手寫楷書風格
3. 粉圓體 / 思源黑體 TC (Noto Sans TC .ttf) — 現代清爽無襯線風格

備註：
- 僅支援 TrueType 輪廓字型（.ttf / .ttc）；不支援 CFF/PostScript 輪廓的 .otf（系統掃描時會自動標示不支援）。
- ≤4MB 的精簡 TTF 會自動整檔常駐 PSRAM；>4MB 的大型字型會透過 1MB PSRAM 區塊快取與 2.5MB 點陣快取高速串流渲染。
- 若資料夾內沒有可用字型，系統會自動退回使用內建的 efontTW_24 繁體點陣字型。
