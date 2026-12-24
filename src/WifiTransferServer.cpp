#include "WifiTransferServer.h"
#include "SdLogger.h"
#include "SettingsStore.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

namespace vbook {

namespace {

// Self-contained Traditional Chinese Web UI (zero external CDN dependencies)
const char kUploadPageHtml[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="zh-Hant">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Project V-Book — Wi-Fi 區網傳書與分類管理</title>
<style>
  *{box-sizing:border-box}
  body{font-family:-apple-system,BlinkMacSystemFont,"Noto Sans TC","Microsoft JhengHei",sans-serif;background:#f5f5f3;color:#1d1d1b;margin:0;padding:16px}
  .wrap{max-width:760px;margin:0 auto}
  header{background:#1d1d1b;color:#fff;padding:16px 20px;border-radius:12px;margin-bottom:14px}
  header h1{margin:0;font-size:19px;letter-spacing:.4px}
  header p{margin:6px 0 0;font-size:13px;opacity:.85}
  .card{background:#fff;border:1px solid #ddd;border-radius:12px;padding:16px 18px;margin-bottom:14px}
  .card h2{margin:0 0 12px;font-size:16px;border-bottom:1px solid #eee;padding-bottom:8px;display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap}
  .nav-bar{display:flex;align-items:center;justify-content:space-between;gap:10px;flex-wrap:wrap}
  .crumb{font-size:15px;font-weight:700;display:flex;align-items:center;gap:6px;flex-wrap:wrap}
  .crumb a{color:#1d1d1b;text-decoration:underline;cursor:pointer}
  .mkdir-row{display:flex;gap:8px;margin-top:10px}
  .mkdir-row input{flex:1;padding:8px 11px;border:1px solid #bbb;border-radius:8px;font-size:14px}
  .dropzone{border:2px dashed #888;border-radius:10px;padding:24px 14px;text-align:center;cursor:pointer;background:#fafaf8;transition:.15s}
  .dropzone.over{border-color:#111;background:#efefea}
  .dropzone p{margin:5px 0;font-size:14px}
  .btn{display:inline-block;background:#1d1d1b;color:#fff;border:none;border-radius:8px;padding:8px 14px;font-size:13px;cursor:pointer}
  .btn:disabled{opacity:.45;cursor:not-allowed}
  .btn-sub{background:#fff;color:#1d1d1b;border:1px solid #888;padding:5px 10px;font-size:12px;border-radius:6px;cursor:pointer}
  .btn-sub:hover{background:#f0f0ec}
  .btn-del{background:#fff;color:#b00020;border:1px solid #b00020;padding:5px 10px;font-size:12px;border-radius:6px;cursor:pointer}
  .btn-del:hover{background:#b00020;color:#fff}
  .btn-danger{background:#b00020;color:#fff;border:none;border-radius:8px;padding:8px 15px;font-size:13px;cursor:pointer}
  progress{width:100%;height:15px;margin-top:10px;display:none}
  #log{margin-top:10px;font-size:13px;color:#333;white-space:pre-wrap}
  ul{list-style:none;padding:0;margin:0}
  li{display:flex;justify-content:space-between;align-items:center;padding:9px 4px;border-bottom:1px solid #f0f0ee;font-size:14px;gap:8px;flex-wrap:wrap}
  li:last-child{border-bottom:none}
  .item-left{display:flex;align-items:center;gap:6px;min-width:0;flex:1}
  .item-name{word-break:break-all}
  .folder-link{font-weight:700;cursor:pointer;color:#1d1d1b;text-decoration:none}
  .folder-link:hover{text-decoration:underline}
  .actions{display:flex;align-items:center;gap:6px;flex-wrap:wrap}
  .meta{color:#666;font-size:12px;white-space:nowrap;margin-right:4px}
  .badge{display:inline-block;padding:2px 7px;border-radius:4px;font-size:11px;font-weight:700;border:1px solid #222;white-space:nowrap}
  .b-dir{background:#efefea;color:#111}
  .b-epub{background:#222;color:#fff}
  .b-txt{background:#fff;color:#222}
  .modal-bg{position:fixed;inset:0;background:rgba(0,0,0,.48);display:none;align-items:center;justify-content:center;padding:16px;z-index:100}
  .modal-bg.open{display:flex}
  .modal{background:#fff;border-radius:12px;max-width:460px;width:100%;padding:18px 20px;box-shadow:0 12px 32px rgba(0,0,0,.25)}
  .modal h3{margin:0 0 10px;font-size:17px}
  .modal p{margin:6px 0;font-size:14px;line-height:1.5}
  .modal-list{max-height:220px;overflow-y:auto;background:#fafaf8;border:1px solid #ddd;border-radius:8px;padding:8px 12px;margin:10px 0;font-size:13px}
  .modal-list div{padding:3px 0;border-bottom:1px solid #eee}
  .modal-list div:last-child{border-bottom:none}
  .modal select{width:100%;padding:9px 10px;border:1px solid #999;border-radius:8px;font-size:14px;margin:10px 0}
  .modal-btns{display:flex;justify-content:flex-end;gap:8px;margin-top:14px}
</style>
</head>
<body>
<div class="wrap">
  <header>
    <h1>Project V-Book · PaperS3 Wi-Fi 傳書中心</h1>
    <p>支援單層分類管理與上傳 .epub / .txt（單檔 ≤ 5 MB）；字型檔與大檔請使用 USB 隨身碟模式</p>
  </header>

  <div class="card">
    <div class="nav-bar">
      <div id="crumb" class="crumb">/books</div>
      <button id="btnUp" class="btn-sub" style="display:none" onclick="goDir('/books')">← 返回 /books</button>
    </div>
    <div id="mkdirBox" class="mkdir-row">
      <input id="newFolderInput" type="text" maxlength="40" placeholder="輸入新分類名稱（例如：科幻、歷史、推理）">
      <button class="btn" type="button" onclick="createFolder()">+ 新建分類</button>
    </div>
  </div>

  <div class="card">
    <h2 id="uploadTitle">上傳電子書至 /books</h2>
    <div id="dz" class="dropzone">
      <p><strong>拖曳電子書到此處</strong>，或點擊選擇多個檔案</p>
      <p style="font-size:12px;color:#666">支援：.epub、.txt（UTF-8，單檔 ≤ 5 MB；字型 .ttf/.ttc 請改用 USB 隨身碟）</p>
      <input id="fileInput" type="file" multiple accept=".epub,.txt" style="display:none">
      <button class="btn" style="margin-top:8px" type="button" onclick="document.getElementById('fileInput').click()">選擇電子書</button>
    </div>
    <progress id="prog" value="0" max="100"></progress>
    <div id="log"></div>
  </div>

  <div class="card">
    <h2 id="listTitle">SD 卡書庫 (/books)</h2>
    <ul id="bookList"><li>載入中…</li></ul>
  </div>

  <div class="card" style="display:flex;justify-content:space-between;align-items:center;gap:10px">
    <span style="font-size:13px;color:#555">系統循環除錯日誌 (SD:/.logs/vbook_0.log，上限 3×64KB)</span>
    <a class="btn" style="text-decoration:none;font-size:13px;padding:6px 12px" href="/api/logs" target="_blank">檢視日誌</a>
  </div>
</div>

<!-- Move Book Modal -->
<div id="moveModal" class="modal-bg">
  <div class="modal">
    <h3>移動書籍至分類</h3>
    <p id="moveBookLabel"></p>
    <select id="moveTargetSelect"></select>
    <p style="font-size:12px;color:#666">移動後會自動保留該書的閱讀進度。</p>
    <div class="modal-btns">
      <button class="btn-sub" type="button" onclick="closeModal('moveModal')">取消</button>
      <button class="btn" type="button" onclick="confirmMoveBook()">確認移動</button>
    </div>
  </div>
</div>

<!-- Delete Confirmation Modal (lists books inside non-empty collections) -->
<div id="delModal" class="modal-bg">
  <div class="modal">
    <h3 id="delTitle">確認刪除</h3>
    <p id="delDesc"></p>
    <div id="delList" class="modal-list" style="display:none"></div>
    <div class="modal-btns">
      <button class="btn-sub" type="button" onclick="closeModal('delModal')">取消</button>
      <button id="delConfirmBtn" class="btn-danger" type="button">確認永久刪除</button>
    </div>
  </div>
</div>

<script>
const dz = document.getElementById('dz');
const fi = document.getElementById('fileInput');
const prog = document.getElementById('prog');
const logEl = document.getElementById('log');
const MAX_UPLOAD_BYTES = 5 * 1024 * 1024;

let currentDir = '/books';
let allFolders = [];
let pendingMoveBook = null;
let pendingDeleteAction = null;

function fmtSize(b){
  if(b>=1048576) return (b/1048576).toFixed(2)+' MB';
  if(b>=1024) return Math.round(b/1024)+' KB';
  return b+' B';
}

function openModal(id){ document.getElementById(id).classList.add('open'); }
function closeModal(id){ document.getElementById(id).classList.remove('open'); }

function goDir(dir){
  currentDir = dir || '/books';
  refreshLists();
}

function renderHeader(){
  const crumb = document.getElementById('crumb');
  const btnUp = document.getElementById('btnUp');
  const mkdirBox = document.getElementById('mkdirBox');
  crumb.innerHTML = '';

  const rootLink = document.createElement('a');
  rootLink.textContent = '/books';
  rootLink.onclick = () => goDir('/books');
  crumb.appendChild(rootLink);

  if(currentDir !== '/books'){
    const sep = document.createElement('span');
    sep.textContent = ' › ';
    crumb.appendChild(sep);
    const curSpan = document.createElement('span');
    curSpan.textContent = currentDir.slice('/books/'.length);
    crumb.appendChild(curSpan);
    btnUp.style.display = 'inline-block';
    mkdirBox.style.display = 'none';
  } else {
    btnUp.style.display = 'none';
    mkdirBox.style.display = 'flex';
  }

  document.getElementById('uploadTitle').textContent = '上傳電子書至 ' + currentDir;
  document.getElementById('listTitle').textContent = 'SD 卡書庫 (' + currentDir + ')';
}

async function refreshLists(){
  renderHeader();
  try{
    const r = await fetch('/api/files?dir=' + encodeURIComponent(currentDir));
    const data = await r.json();
    currentDir = data.currentDir || '/books';
    allFolders = data.folders || [];
    renderHeader();

    const ul = document.getElementById('bookList');
    ul.innerHTML = '';

    let count = 0;
    if(currentDir === '/books'){
      allFolders.forEach(dir => {
        count++;
        const li = document.createElement('li');
        const left = document.createElement('div');
        left.className = 'item-left';
        const badge = document.createElement('span');
        badge.className = 'badge b-dir';
        badge.textContent = '分類';
        const link = document.createElement('a');
        link.className = 'item-name folder-link';
        link.textContent = dir.name;
        link.onclick = () => goDir(dir.path);
        left.appendChild(badge);
        left.appendChild(link);

        const acts = document.createElement('div');
        acts.className = 'actions';
        const btnOpen = document.createElement('button');
        btnOpen.className = 'btn-sub'; btnOpen.textContent = '開啟';
        btnOpen.onclick = () => goDir(dir.path);
        const btnRen = document.createElement('button');
        btnRen.className = 'btn-sub'; btnRen.textContent = '改名';
        btnRen.onclick = () => renameFolder(dir);
        const btnDel = document.createElement('button');
        btnDel.className = 'btn-del'; btnDel.textContent = '刪除';
        btnDel.onclick = () => askDeleteFolder(dir);
        acts.appendChild(btnOpen);
        acts.appendChild(btnRen);
        acts.appendChild(btnDel);

        li.appendChild(left);
        li.appendChild(acts);
        ul.appendChild(li);
      });
    }

    const items = data.books || [];
    items.forEach(f => {
      count++;
      const li = document.createElement('li');
      const left = document.createElement('div');
      left.className = 'item-left';
      const isEpub = f.name.toLowerCase().endsWith('.epub');
      const badge = document.createElement('span');
      badge.className = 'badge ' + (isEpub ? 'b-epub' : 'b-txt');
      badge.textContent = isEpub ? 'EPUB' : 'TXT';
      const nameSpan = document.createElement('span');
      nameSpan.className = 'item-name';
      nameSpan.textContent = f.name;
      left.appendChild(badge);
      left.appendChild(nameSpan);

      const acts = document.createElement('div');
      acts.className = 'actions';
      const meta = document.createElement('span');
      meta.className = 'meta';
      meta.textContent = fmtSize(f.size);
      const btnMove = document.createElement('button');
      btnMove.className = 'btn-sub'; btnMove.textContent = '移動';
      btnMove.onclick = () => openMoveModal(f);
      const btnRen = document.createElement('button');
      btnRen.className = 'btn-sub'; btnRen.textContent = '改名';
      btnRen.onclick = () => renameBook(f);
      const btnDel = document.createElement('button');
      btnDel.className = 'btn-del'; btnDel.textContent = '刪除';
      btnDel.onclick = () => askDeleteBook(f);
      acts.appendChild(meta);
      acts.appendChild(btnMove);
      acts.appendChild(btnRen);
      acts.appendChild(btnDel);

      li.appendChild(left);
      li.appendChild(acts);
      ul.appendChild(li);
    });

    if(count === 0){
      const empty = document.createElement('li');
      empty.style.color = '#888';
      empty.textContent = '此目錄目前沒有任何檔案';
      ul.appendChild(empty);
    }

    if(!data.sdMounted){
      logEl.textContent = '⚠ 偵測不到 MicroSD 卡，請先插入 FAT32 記憶卡後再操作。';
    }
  }catch(e){
    logEl.textContent = '無法讀取檔案清單：' + e;
  }
}

async function createFolder(){
  const input = document.getElementById('newFolderInput');
  const name = (input.value || '').trim();
  if(!name){ alert('請輸入分類名稱'); return; }
  const fd = new URLSearchParams();
  fd.append('name', name);
  const r = await fetch('/api/mkdir', {method:'POST', body:fd});
  const txt = await r.text();
  if(r.ok){
    input.value = '';
    logEl.textContent = '✓ 已建立分類：' + name;
    refreshLists();
  } else {
    logEl.textContent = '✗ 建立分類失敗：' + txt;
  }
}

async function renameFolder(dir){
  const next = prompt('請輸入分類「' + dir.name + '」的新名稱：', dir.name);
  if(!next || next.trim() === '' || next.trim() === dir.name) return;
  const fd = new URLSearchParams();
  fd.append('path', dir.path);
  fd.append('newPath', '/books/' + next.trim());
  const r = await fetch('/api/rename', {method:'POST', body:fd});
  const txt = await r.text();
  if(r.ok){
    logEl.textContent = '✓ 分類已改名：' + dir.name + ' → ' + next.trim() + '（閱讀進度已同步）';
    refreshLists();
  } else {
    logEl.textContent = '✗ 分類改名失敗：' + txt;
  }
}

async function renameBook(book){
  const dot = book.name.lastIndexOf('.');
  const stem = dot > 0 ? book.name.slice(0, dot) : book.name;
  const ext = dot > 0 ? book.name.slice(dot) : '';
  const nextStem = prompt('請輸入新書名（副檔名 ' + ext + ' 會自動保留）：', stem);
  if(!nextStem || nextStem.trim() === '' || nextStem.trim() === stem) return;
  const newPath = currentDir + '/' + nextStem.trim() + ext;
  const fd = new URLSearchParams();
  fd.append('path', book.path);
  fd.append('newPath', newPath);
  const r = await fetch('/api/rename', {method:'POST', body:fd});
  const txt = await r.text();
  if(r.ok){
    logEl.textContent = '✓ 已重新命名：' + nextStem.trim() + ext;
    refreshLists();
  } else {
    logEl.textContent = '✗ 改名失敗：' + txt;
  }
}

function openMoveModal(book){
  pendingMoveBook = book;
  document.getElementById('moveBookLabel').textContent = '書籍：' + book.name;
  const sel = document.getElementById('moveTargetSelect');
  sel.innerHTML = '';
  const optRoot = document.createElement('option');
  optRoot.value = '/books';
  optRoot.textContent = '/books（書架根目錄）';
  if(currentDir === '/books') optRoot.selected = true;
  sel.appendChild(optRoot);
  allFolders.forEach(dir => {
    const opt = document.createElement('option');
    opt.value = dir.path;
    opt.textContent = '/books/' + dir.name;
    if(currentDir === dir.path) opt.selected = true;
    sel.appendChild(opt);
  });
  openModal('moveModal');
}

async function confirmMoveBook(){
  if(!pendingMoveBook) return;
  const targetDir = document.getElementById('moveTargetSelect').value;
  closeModal('moveModal');
  if(targetDir === currentDir){
    logEl.textContent = '目標目錄與目前目錄相同，未異動。';
    return;
  }
  const newPath = targetDir + '/' + pendingMoveBook.name;
  const fd = new URLSearchParams();
  fd.append('path', pendingMoveBook.path);
  fd.append('newPath', newPath);
  const r = await fetch('/api/rename', {method:'POST', body:fd});
  const txt = await r.text();
  if(r.ok){
    logEl.textContent = '✓ 已移動至 ' + newPath + '（閱讀進度已保留）';
    refreshLists();
  } else {
    logEl.textContent = '✗ 移動失敗：' + txt;
  }
}

function askDeleteBook(book){
  document.getElementById('delTitle').textContent = '確認刪除電子書';
  document.getElementById('delDesc').textContent = '確定要永久刪除「' + book.name + '」嗎？此動作無法復原。';
  const listEl = document.getElementById('delList');
  listEl.style.display = 'none';
  listEl.innerHTML = '';
  pendingDeleteAction = async () => {
    const fd = new URLSearchParams();
    fd.append('path', book.path);
    const r = await fetch('/api/delete', {method:'POST', body:fd});
    if(r.ok){ logEl.textContent = '✓ 已刪除：' + book.name; refreshLists(); }
    else { logEl.textContent = '✗ 刪除失敗：' + await r.text(); }
  };
  openModal('delModal');
}

async function askDeleteFolder(dir){
  logEl.textContent = '正在檢查分類「' + dir.name + '」內的書籍…';
  try{
    const r = await fetch('/api/files?dir=' + encodeURIComponent(dir.path));
    const data = await r.json();
    const books = data.books || [];
    logEl.textContent = '';

    document.getElementById('delTitle').textContent = '確認刪除分類「' + dir.name + '」';
    const descEl = document.getElementById('delDesc');
    const listEl = document.getElementById('delList');
    listEl.innerHTML = '';

    if(books.length === 0){
      descEl.textContent = '此分類目前為空，確定要刪除「' + dir.name + '」嗎？';
      listEl.style.display = 'none';
    } else {
      descEl.textContent = '警告：分類「' + dir.name + '」內仍有 ' + books.length + ' 本書！刪除分類將一併永久刪除以下書籍，請再次確認：';
      listEl.style.display = 'block';
      const maxShow = 10;
      for(let i = 0; i < Math.min(books.length, maxShow); i++){
        const row = document.createElement('div');
        row.textContent = (i + 1) + '. ' + books[i].name + ' (' + fmtSize(books[i].size) + ')';
        listEl.appendChild(row);
      }
      if(books.length > maxShow){
        const more = document.createElement('div');
        more.style.fontWeight = '700';
        more.textContent = '…以及其他 ' + (books.length - maxShow) + ' 本書（共 ' + books.length + ' 本）';
        listEl.appendChild(more);
      }
    }

    pendingDeleteAction = async () => {
      logEl.textContent = '正在刪除分類「' + dir.name + '」…';
      const fd = new URLSearchParams();
      fd.append('path', dir.path);
      fd.append('recursive', '1');
      const dr = await fetch('/api/delete', {method:'POST', body:fd});
      if(dr.ok){
        logEl.textContent = '✓ 已刪除分類：' + dir.name;
        refreshLists();
      } else {
        logEl.textContent = '✗ 刪除分類失敗：' + await dr.text();
      }
    };
    openModal('delModal');
  }catch(e){
    logEl.textContent = '檢查分類內容失敗：' + e;
  }
}

document.getElementById('delConfirmBtn').onclick = async () => {
  const fn = pendingDeleteAction;
  pendingDeleteAction = null;
  closeModal('delModal');
  if(fn) await fn();
};

function uploadOne(file){
  return new Promise((resolve) => {
    const lower = file.name.toLowerCase();
    if(!lower.endsWith('.epub') && !lower.endsWith('.txt')){
      resolve({ok:false, msg:'Wi-Fi 僅支援電子書 (.epub / .txt)；字型檔請用 USB 隨身碟複製至 /fonts'});
      return;
    }
    if(file.size > MAX_UPLOAD_BYTES){
      resolve({ok:false, msg:'檔案超過 Wi-Fi 上限 (5 MB)，請改用 USB 隨身碟模式傳輸'});
      return;
    }
    const xhr = new XMLHttpRequest();
    xhr.open('POST', '/api/upload_raw');
    xhr.setRequestHeader('Content-Type', 'application/octet-stream');
    xhr.setRequestHeader('X-Filename', encodeURIComponent(file.name));
    xhr.setRequestHeader('X-Target-Dir', encodeURIComponent(currentDir));
    prog.style.display='block';
    prog.value=0;
    xhr.upload.onprogress = (e) => {
      if(e.lengthComputable) prog.value = Math.round(e.loaded * 100 / e.total);
    };
    xhr.onload = () => {
      if(xhr.status === 200) resolve({ok:true, msg:xhr.responseText});
      else resolve({ok:false, msg:xhr.responseText || ('HTTP '+xhr.status)});
    };
    xhr.onerror = () => resolve({ok:false, msg:'網路連線中斷'});
    xhr.send(file);
  });
}

async function handleFiles(fileList){
  const files = Array.from(fileList);
  if(files.length === 0) return;
  let msgs = [];
  for(let i=0;i<files.length;i++){
    const f = files[i];
    logEl.textContent = '正在上傳至 ' + currentDir + ' ('+(i+1)+'/'+files.length+')：' + f.name + ' ('+fmtSize(f.size)+')…';
    const res = await uploadOne(f);
    msgs.push((res.ok ? '✓ ' : '✗ ') + f.name + ' — ' + res.msg);
  }
  prog.style.display='none';
  logEl.textContent = msgs.join('\n');
  refreshLists();
}

dz.addEventListener('dragover', e => { e.preventDefault(); dz.classList.add('over'); });
dz.addEventListener('dragleave', () => dz.classList.remove('over'));
dz.addEventListener('drop', e => { e.preventDefault(); dz.classList.remove('over'); handleFiles(e.dataTransfer.files); });
fi.addEventListener('change', e => { handleFiles(e.target.files); fi.value=''; });
refreshLists();
</script>
</body>
</html>
)HTML";

std::string trimLine(std::string s) {
    if (s.size() >= 3 &&
        static_cast<unsigned char>(s[0]) == 0xEF &&
        static_cast<unsigned char>(s[1]) == 0xBB &&
        static_cast<unsigned char>(s[2]) == 0xBF) {
        s.erase(0, 3);
    }
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
        s.pop_back();
    }
    size_t st = 0;
    while (st < s.size() && (s[st] == ' ' || s[st] == '\t')) {
        ++st;
    }
    return s.substr(st);
}

bool equalsIgnoreCase(const std::string& a, const char* b) {
    if (!b) return false;
    const size_t bLen = std::strlen(b);
    if (a.size() != bLen) return false;
    for (size_t i = 0; i < bLen; ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string stripOptionalQuotes(std::string s) {
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

} // namespace

WifiTransferServer::WifiTransferServer()
    : _server(80),
      _sramWriteBuf(nullptr),
      _psramStageBuf(nullptr),
      _psramStageCap(0),
      _psramStageFill(0),
      _uploadWrittenBytes(0),
      _uploadStartMs(0),
      _lastProgressLogBytes(0),
      _uploadValid(false),
      _uploadAbortedEarly(false),
      _statusDirty(false) {
    _sramWriteBuf = static_cast<uint8_t*>(
        heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

WifiTransferServer::~WifiTransferServer() {
    stop();
    if (_psramStageBuf) {
        free(_psramStageBuf);
        _psramStageBuf = nullptr;
        _psramStageCap = 0;
    }
    if (_sramWriteBuf) {
        free(_sramWriteBuf);
        _sramWriteBuf = nullptr;
    }
}

bool WifiTransferServer::hasExtIgnoreCase(const std::string& name, const char* ext) {
    const size_t eLen = std::strlen(ext);
    if (name.size() < eLen) {
        return false;
    }
    const size_t off = name.size() - eLen;
    for (size_t i = 0; i < eLen; ++i) {
        if (std::tolower(static_cast<unsigned char>(name[off + i])) !=
            std::tolower(static_cast<unsigned char>(ext[i]))) {
            return false;
        }
    }
    return true;
}

std::string WifiTransferServer::sanitizeFilename(const std::string& rawName) {
    size_t pos       = rawName.find_last_of("/\\");
    std::string base = (pos != std::string::npos) ? rawName.substr(pos + 1) : rawName;

    std::string clean;
    clean.reserve(base.size());
    for (char c : base) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            clean.push_back('_');
        } else if (static_cast<unsigned char>(c) >= 0x20) {
            clean.push_back(c);
        }
    }

    while (!clean.empty() && (clean.front() == '.' || clean.front() == ' ')) {
        clean.erase(clean.begin());
    }
    while (!clean.empty() && (clean.back() == ' ' || clean.back() == '.')) {
        clean.pop_back();
    }
    return clean;
}

std::string WifiTransferServer::sanitizeFolderName(const std::string& rawName) {
    std::string clean = sanitizeFilename(rawName);
    // Reject reserved/system folder names and excessive lengths (keep FAT32 LFN compact)
    if (clean.empty() || clean.size() > 64 ||
        equalsIgnoreCase(clean, "fonts") ||
        equalsIgnoreCase(clean, "System Volume Information") ||
        clean.find("..") != std::string::npos) {
        return "";
    }
    return clean;
}

bool WifiTransferServer::isValidBooksDir(const std::string& dir) {
    if (dir == "/books") {
        return true;
    }
    return isValidCollectionDir(dir);
}

bool WifiTransferServer::isValidCollectionDir(const std::string& dir) {
    if (dir.rfind("/books/", 0) != 0) {
        return false;
    }
    const std::string seg = dir.substr(7);
    if (seg.empty() || seg.size() > 64) {
        return false;
    }
    // Strictly single-level subfolder: disallow nested '/' or '\' or traversal
    if (seg.find('/') != std::string::npos || seg.find('\\') != std::string::npos ||
        seg.find("..") != std::string::npos) {
        return false;
    }
    if (seg.front() == '.' || seg.front() == ' ' || seg.back() == '.' || seg.back() == ' ') {
        return false;
    }
    if (equalsIgnoreCase(seg, "fonts") || equalsIgnoreCase(seg, "System Volume Information")) {
        return false;
    }
    return true;
}

bool WifiTransferServer::isValidBookFilePath(const std::string& path) {
    if (path.rfind("/books/", 0) != 0 ||
        path.find("..") != std::string::npos ||
        path.find('\\') != std::string::npos) {
        return false;
    }
    const std::string rel = path.substr(7);
    if (rel.empty()) {
        return false;
    }

    std::string fname;
    const size_t slash = rel.find('/');
    if (slash == std::string::npos) {
        fname = rel;
    } else {
        // Must be exactly 1 subfolder deep: /books/<collection>/<file>
        if (rel.find('/', slash + 1) != std::string::npos) {
            return false;
        }
        const std::string parentDir = "/books/" + rel.substr(0, slash);
        if (!isValidCollectionDir(parentDir)) {
            return false;
        }
        fname = rel.substr(slash + 1);
    }

    if (fname.empty() || fname.front() == '.' || equalsIgnoreCase(fname, "README.txt")) {
        return false;
    }
    return (hasExtIgnoreCase(fname, ".epub") || hasExtIgnoreCase(fname, ".txt"));
}

std::string WifiTransferServer::jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

bool WifiTransferServer::readWifiConfigFromSd(std::string& outSsid, std::string& outPass) {
    outSsid.clear();
    outPass.clear();
    if (!_status.sdMounted) {
        Serial.println("[WifiTransfer] SD not mounted; skipping wifi.cfg lookup.");
        _status.lastError = "未偵測到 SD 卡，改用熱點";
        return false;
    }

    std::string cfgPath;
    int bestPriority = 99;
    std::string rootListing;

    File root = SD.open("/");
    if (root && root.isDirectory()) {
        File entry = root.openNextFile();
        while (entry) {
            std::string rawName    = entry.name();
            const size_t sl        = rawName.find_last_of('/');
            const std::string base = (sl != std::string::npos) ? rawName.substr(sl + 1) : rawName;
            const std::string full = (!rawName.empty() && rawName[0] == '/') ? rawName : ("/" + rawName);

            if (!entry.isDirectory()) {
                if (!rootListing.empty()) rootListing += ", ";
                rootListing += base;

                int prio = 99;
                if (equalsIgnoreCase(base, "wifi.cfg")) {
                    prio = 1;
                } else if (equalsIgnoreCase(base, "wifi.cfg.txt")) {
                    prio = 2;
                } else if (equalsIgnoreCase(base, "wifi.txt")) {
                    prio = 3;
                }
                if (prio < bestPriority) {
                    bestPriority = prio;
                    cfgPath      = full;
                }
            }
            entry.close();
            entry = root.openNextFile();
        }
        root.close();
    }

    if (cfgPath.empty()) {
        Serial.printf("[WifiTransfer] No wifi.cfg found in SD root (files: [%s]).\n", rootListing.c_str());
        _status.lastError = "SD 根目錄無 wifi.cfg，改用熱點";
        return false;
    }

    File f = SD.open(cfgPath.c_str(), FILE_READ);
    if (!f) {
        Serial.printf("[WifiTransfer] Failed to open '%s'.\n", cfgPath.c_str());
        _status.lastError = "無法開啟 wifi.cfg，改用熱點";
        return false;
    }

    std::vector<std::string> lines;
    while (f.available() && lines.size() < 16) {
        String rawLine   = f.readStringUntil('\n');
        std::string line = trimLine(rawLine.c_str());
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        lines.push_back(std::move(line));
    }
    f.close();

    std::vector<std::string> positional;
    for (const auto& line : lines) {
        const size_t eq = line.find('=');
        if (eq != std::string::npos) {
            const std::string key = trimLine(line.substr(0, eq));
            const std::string val = stripOptionalQuotes(trimLine(line.substr(eq + 1)));
            if (equalsIgnoreCase(key, "ssid")) {
                outSsid = val;
                continue;
            }
            if (equalsIgnoreCase(key, "pass") ||
                equalsIgnoreCase(key, "password") ||
                equalsIgnoreCase(key, "psk")) {
                outPass = val;
                continue;
            }
        }
        positional.push_back(line);
    }

    if (outSsid.empty() && !positional.empty()) {
        outSsid = stripOptionalQuotes(positional[0]);
    }
    if (outPass.empty() && positional.size() >= 2) {
        outPass = stripOptionalQuotes(positional[1]);
    }

    if (outSsid.empty()) {
        Serial.printf("[WifiTransfer] '%s' is empty or has no valid SSID.\n", cfgPath.c_str());
        _status.lastError = "wifi.cfg 內容為空，改用熱點";
        return false;
    }

    Serial.printf("[WifiTransfer] Loaded '%s': SSID='%s' (passLen=%u)\n",
                  cfgPath.c_str(),
                  outSsid.c_str(),
                  static_cast<unsigned>(outPass.size()));
    return true;
}

bool WifiTransferServer::begin(bool sdMounted) {
    stop();

    _status           = WifiTransferStatus{};
    _status.sdMounted = sdMounted;
    _statusDirty      = false;

    if (sdMounted) {
        auto ensureDirSafe = [](const char* p) {
            if (SD.exists(p)) {
                File f = SD.open(p);
                if (f) {
                    const bool isDir = f.isDirectory();
                    f.close();
                    if (isDir) return true;
                }
                VBOOK_LOGW("WiFi", "'%s' is a file instead of dir; removing & recreating", p);
                SD.remove(p);
                SD.sync();
                vTaskDelay(15);
            }
            const bool ok = SD.mkdir(p);
            if (ok) SD.sync();
            return ok;
        };
        ensureDirSafe("/books");
        ensureDirSafe("/.cache");
        SdLogger::instance().logDirInventory("WiFi", "/books");
    }

    std::string staSsid;
    std::string staPass;
    bool connectedSta = false;

    if (readWifiConfigFromSd(staSsid, staPass)) {
        VBOOK_LOGI("WiFi", "Trying STA '%s' (timeout=%lums)...", staSsid.c_str(), static_cast<unsigned long>(kStaTimeoutMs));
        WiFi.mode(WIFI_STA);
        WiFi.setTxPower(WIFI_POWER_8_5dBm);
        WiFi.setSleep(false);
        WiFi.begin(staSsid.c_str(), staPass.c_str());

        const uint32_t t0 = millis();
        while (WiFi.status() != WL_CONNECTED && (millis() - t0) < kStaTimeoutMs) {
            delay(100);
        }

        const wl_status_t st = WiFi.status();
        if (st == WL_CONNECTED) {
            connectedSta      = true;
            _status.isApMode  = false;
            _status.ssid      = staSsid;
            _status.password  = "";
            _status.ipAddress = WiFi.localIP().toString().c_str();
            _status.lastError.clear();
            VBOOK_LOGI("WiFi", "STA connected: IP=%s RSSI=%ddBm", _status.ipAddress.c_str(), WiFi.RSSI());
        } else {
            VBOOK_LOGW("WiFi", "STA failed (status=%d) for '%s'; fallback AP", static_cast<int>(st), staSsid.c_str());
            if (st == WL_NO_SSID_AVAIL) {
                _status.lastError = "找不到 2.4GHz：" + staSsid;
            } else if (st == WL_CONNECT_FAILED) {
                _status.lastError = "Wi-Fi 密碼或驗證失敗";
            } else {
                _status.lastError = "連線 " + staSsid + " 逾時，改用熱點";
            }
            WiFi.disconnect(true, false);
        }
    }

    if (!connectedSta) {
        WiFi.mode(WIFI_AP);
        WiFi.setTxPower(WIFI_POWER_8_5dBm);
        WiFi.setSleep(false);
        const bool apOk = WiFi.softAP(kDefaultApSsid, kDefaultApPass);
        if (!apOk) {
            _status.lastError = "無法啟動 Wi-Fi 熱點";
            VBOOK_LOGE("WiFi", "SoftAP start failed");
            return false;
        }
        delay(100);
        _status.isApMode  = true;
        _status.ssid      = kDefaultApSsid;
        _status.password  = kDefaultApPass;
        _status.ipAddress = WiFi.softAPIP().toString().c_str();
        VBOOK_LOGI("WiFi", "SoftAP started: SSID='%s' IP=%s", _status.ssid.c_str(), _status.ipAddress.c_str());
    }

    _status.url = "http://" + _status.ipAddress + "/";
    if (MDNS.begin(kMdnsHostname)) {
        MDNS.addService("http", "tcp", 80);
        _status.mdnsUrl = std::string("http://") + kMdnsHostname + ".local/";
    } else {
        _status.mdnsUrl.clear();
    }

    setupRoutes();
    _server.begin();
    _status.running = true;
    return true;
}

void WifiTransferServer::setupRoutes() {
    static const char* kHeaderKeys[] = {"X-Filename", "X-Target-Dir"};
    _server.collectHeaders(kHeaderKeys, 2);
    _server.on("/", HTTP_GET, [this]() { handleRoot(); });
    _server.on("/api/files", HTTP_GET, [this]() { handleListFiles(); });
    _server.on("/api/logs", HTTP_GET, [this]() { handleGetLogs(); });
    _server.on("/api/mkdir", HTTP_POST, [this]() { handleMkdir(); });
    _server.on("/api/rename", HTTP_POST, [this]() { handleRename(); });
    _server.on(
        "/api/upload_raw",
        HTTP_POST,
        [this]() { handleUploadDone(); },
        [this]() { handleRawUploadChunk(); });
    _server.on(
        "/api/upload",
        HTTP_POST,
        [this]() { handleUploadDone(); },
        [this]() { handleUploadChunk(); });
    _server.on("/api/delete", HTTP_POST, [this]() { handleDeleteFile(); });
    _server.onNotFound([this]() { handleRoot(); });
}

void WifiTransferServer::handleRoot() {
    _server.sendHeader("Connection", "close");
    _server.send_P(200, "text/html; charset=utf-8", kUploadPageHtml);
}

void WifiTransferServer::handleGetLogs() {
    _server.sendHeader("Connection", "close");
    if (!_status.sdMounted) {
        _server.send(404, "text/plain; charset=utf-8", "SD card not mounted");
        return;
    }

    const std::string logPath = SdLogger::getLogPath(0);
    if (!SD.exists(logPath.c_str())) {
        _server.send(200, "text/plain; charset=utf-8", "(尚無除錯日誌)\n");
        return;
    }

    File f = SD.open(logPath.c_str(), FILE_READ);
    if (!f) {
        _server.send(500, "text/plain; charset=utf-8", "Failed to open log file");
        return;
    }

    const size_t total = f.size();
    _server.setContentLength(total);
    _server.send(200, "text/plain; charset=utf-8", "");

    uint8_t sramChunk[512];
    size_t sent = 0;
    while (sent < total) {
        const size_t want = std::min<size_t>(sizeof(sramChunk), total - sent);
        const size_t rd   = f.read(sramChunk, want);
        if (rd == 0) {
            break;
        }
        _server.sendContent(reinterpret_cast<const char*>(sramChunk), rd);
        sent += rd;
        if ((sent & 0x1FFFu) == 0) {
            yield();
        }
    }
    f.close();
}

void WifiTransferServer::handleListFiles() {
    std::string reqDir = "/books";
    if (_server.hasArg("dir")) {
        const std::string cand = _server.arg("dir").c_str();
        if (isValidBooksDir(cand) && _status.sdMounted && SD.exists(cand.c_str())) {
            File check = SD.open(cand.c_str());
            if (check && check.isDirectory()) {
                reqDir = cand;
            }
            if (check) check.close();
        }
    }

    // 1. Always gather sorted 1-level collections under /books (used for folder list & Move dropdown)
    struct FolderRec {
        std::string name;
        std::string path;
    };
    std::vector<FolderRec> folders;
    if (_status.sdMounted && SD.exists("/books")) {
        File rootDir = SD.open("/books");
        if (rootDir && rootDir.isDirectory()) {
            File f = rootDir.openNextFile();
            while (f) {
                if (f.isDirectory()) {
                    std::string raw        = f.name();
                    const size_t sl        = raw.find_last_of('/');
                    const std::string base = (sl != std::string::npos) ? raw.substr(sl + 1) : raw;
                    const std::string full = "/books/" + base;
                    if (isValidCollectionDir(full)) {
                        folders.push_back({base, full});
                    }
                }
                f.close();
                f = rootDir.openNextFile();
            }
            rootDir.close();
        } else if (rootDir) {
            rootDir.close();
        }
    }
    std::sort(folders.begin(), folders.end(), [](const FolderRec& a, const FolderRec& b) {
        return a.name < b.name;
    });

    // 2. Gather direct .epub / .txt books inside reqDir
    struct BookRec {
        std::string name;
        std::string path;
        uint32_t    size = 0;
    };
    std::vector<BookRec> books;
    if (_status.sdMounted && SD.exists(reqDir.c_str())) {
        File dir = SD.open(reqDir.c_str());
        if (dir && dir.isDirectory()) {
            File f = dir.openNextFile();
            while (f) {
                if (!f.isDirectory()) {
                    std::string raw        = f.name();
                    const size_t sl        = raw.find_last_of('/');
                    const std::string base = (sl != std::string::npos) ? raw.substr(sl + 1) : raw;
                    if (!base.empty() && base[0] != '.' && !equalsIgnoreCase(base, "README.txt") &&
                        (hasExtIgnoreCase(base, ".epub") || hasExtIgnoreCase(base, ".txt"))) {
                        books.push_back({base, reqDir + "/" + base, static_cast<uint32_t>(f.size())});
                    }
                }
                f.close();
                f = dir.openNextFile();
            }
            dir.close();
        } else if (dir) {
            dir.close();
        }
    }
    std::sort(books.begin(), books.end(), [](const BookRec& a, const BookRec& b) {
        return a.name < b.name;
    });

    std::string json = "{\"sdMounted\":";
    json += _status.sdMounted ? "true" : "false";
    json += ",\"currentDir\":\"" + jsonEscape(reqDir) + "\",\"folders\":[";
    for (size_t i = 0; i < folders.size(); ++i) {
        if (i > 0) json += ",";
        json += "{\"name\":\"" + jsonEscape(folders[i].name) +
                "\",\"path\":\"" + jsonEscape(folders[i].path) + "\"}";
    }
    json += "],\"books\":[";
    for (size_t i = 0; i < books.size(); ++i) {
        if (i > 0) json += ",";
        char szBuf[32];
        std::snprintf(szBuf, sizeof(szBuf), "%lu", static_cast<unsigned long>(books[i].size));
        json += "{\"name\":\"" + jsonEscape(books[i].name) +
                "\",\"path\":\"" + jsonEscape(books[i].path) +
                "\",\"size\":" + szBuf + "}";
    }
    json += "]}";

    _server.sendHeader("Connection", "close");
    _server.send(200, "application/json; charset=utf-8", json.c_str());
}

void WifiTransferServer::handleMkdir() {
    _server.sendHeader("Connection", "close");
    if (!_status.sdMounted || !SdLogger::instance().isSdReady()) {
        _server.send(503, "text/plain; charset=utf-8", "SD 卡未就緒或已進入保護狀態");
        return;
    }
    if (!_server.hasArg("name")) {
        _server.send(400, "text/plain; charset=utf-8", "缺少分類名稱");
        return;
    }

    const std::string cleanName = sanitizeFolderName(_server.arg("name").c_str());
    const std::string targetDir = "/books/" + cleanName;
    if (cleanName.empty() || !isValidCollectionDir(targetDir)) {
        VBOOK_LOGW("WiFi", "Mkdir rejected: invalid name '%s'", _server.arg("name").c_str());
        _server.send(400, "text/plain; charset=utf-8", "分類名稱無效或包含保留字元");
        return;
    }

    if (SD.exists(targetDir.c_str())) {
        _server.send(409, "text/plain; charset=utf-8", "該分類名稱已存在");
        return;
    }

    errno = 0;
    if (SD.mkdir(targetDir.c_str())) {
        SD.sync();
        vTaskDelay(10);
        _statusDirty = true;
        VBOOK_LOGI("WiFi", "Mkdir OK: '%s'", targetDir.c_str());
        _server.send(200, "text/plain; charset=utf-8", "OK");
    } else {
        const int errNo = errno;
        VBOOK_LOGE("WiFi", "Mkdir FAILED: '%s' (errno=%d)", targetDir.c_str(), errNo);
        _server.send(500, "text/plain; charset=utf-8", "建立分類失敗");
    }
}

void WifiTransferServer::handleRename() {
    _server.sendHeader("Connection", "close");
    if (!_status.sdMounted || !SdLogger::instance().isSdReady()) {
        _server.send(503, "text/plain; charset=utf-8", "SD 卡未就緒或已進入保護狀態");
        return;
    }
    if (!_server.hasArg("path") || !_server.hasArg("newPath")) {
        _server.send(400, "text/plain; charset=utf-8", "缺少來源或目標路徑");
        return;
    }

    const std::string oldPath = _server.arg("path").c_str();
    const std::string rawNew  = _server.arg("newPath").c_str();
    if (oldPath == rawNew) {
        _server.send(200, "text/plain; charset=utf-8", "OK");
        return;
    }

    // Case A: Rename or Move a book file (/books/<file> <-> /books/<collection>/<file>)
    if (isValidBookFilePath(oldPath)) {
        // Sanitize leaf filename component of rawNew while keeping parent dir checked
        const size_t lastSlash = rawNew.find_last_of('/');
        if (lastSlash == std::string::npos) {
            _server.send(400, "text/plain; charset=utf-8", "目標路徑格式錯誤");
            return;
        }
        const std::string dstDir  = rawNew.substr(0, lastSlash);
        const std::string dstLeaf = sanitizeFilename(rawNew.substr(lastSlash + 1));
        const std::string newPath = dstDir + "/" + dstLeaf;

        if (!isValidBooksDir(dstDir) || !isValidBookFilePath(newPath)) {
            VBOOK_LOGW("WiFi", "Book rename/move rejected: '%s' -> '%s'", oldPath.c_str(), rawNew.c_str());
            _server.send(400, "text/plain; charset=utf-8", "目標路徑或副檔名無效");
            return;
        }
        if (!SD.exists(oldPath.c_str())) {
            _server.send(404, "text/plain; charset=utf-8", "找不到來源書籍");
            return;
        }
        if (!SD.exists(dstDir.c_str())) {
            _server.send(404, "text/plain; charset=utf-8", "找不到目標分類目錄");
            return;
        }
        if (SD.exists(newPath.c_str())) {
            _server.send(409, "text/plain; charset=utf-8", "目標目錄已有同名檔案");
            return;
        }

        errno = 0;
        if (SD.rename(oldPath.c_str(), newPath.c_str())) {
            SD.sync();
            vTaskDelay(10);
            const bool progMoved = SettingsStore::migrateBookProgress(true, oldPath, newPath);
            if (progMoved) {
                SD.sync();
            }
            _statusDirty = true;
            VBOOK_LOGI("WiFi",
                       "Book moved/renamed: '%s' -> '%s' (progMigrated=%d)",
                       oldPath.c_str(),
                       newPath.c_str(),
                       progMoved ? 1 : 0);
            _server.send(200, "text/plain; charset=utf-8", "OK");
        } else {
            const int errNo = errno;
            VBOOK_LOGE("WiFi",
                       "Book rename FAILED: '%s' -> '%s' (errno=%d)",
                       oldPath.c_str(),
                       newPath.c_str(),
                       errNo);
            _server.send(500, "text/plain; charset=utf-8", "移動或改名失敗");
        }
        return;
    }

    // Case B: Rename a 1-level collection folder (/books/<old> -> /books/<new>)
    if (isValidCollectionDir(oldPath)) {
        const size_t sl            = rawNew.find_last_of('/');
        const std::string cleanNew = sanitizeFolderName((sl != std::string::npos) ? rawNew.substr(sl + 1) : rawNew);
        const std::string newPath  = "/books/" + cleanNew;

        if (cleanNew.empty() || !isValidCollectionDir(newPath)) {
            _server.send(400, "text/plain; charset=utf-8", "新分類名稱無效");
            return;
        }
        if (!SD.exists(oldPath.c_str())) {
            _server.send(404, "text/plain; charset=utf-8", "找不到該分類");
            return;
        }
        if (SD.exists(newPath.c_str())) {
            _server.send(409, "text/plain; charset=utf-8", "目標分類名稱已存在");
            return;
        }

        // Snapshot child book names BEFORE renaming and close dir handle completely first!
        std::vector<std::string> childBooks;
        {
            File dir = SD.open(oldPath.c_str());
            if (!dir || !dir.isDirectory()) {
                if (dir) dir.close();
                _server.send(400, "text/plain; charset=utf-8", "來源不是目錄");
                return;
            }
            File f = dir.openNextFile();
            while (f) {
                if (!f.isDirectory()) {
                    std::string raw        = f.name();
                    const size_t fsl       = raw.find_last_of('/');
                    const std::string base = (fsl != std::string::npos) ? raw.substr(fsl + 1) : raw;
                    if (hasExtIgnoreCase(base, ".epub") || hasExtIgnoreCase(base, ".txt")) {
                        childBooks.push_back(base);
                    }
                }
                f.close();
                f = dir.openNextFile();
            }
            dir.close();
        }

        errno = 0;
        if (SD.rename(oldPath.c_str(), newPath.c_str())) {
            SD.sync();
            vTaskDelay(15);

            uint32_t migratedCnt = 0;
            for (const auto& leaf : childBooks) {
                if (SettingsStore::migrateBookProgress(true, oldPath + "/" + leaf, newPath + "/" + leaf)) {
                    ++migratedCnt;
                    vTaskDelay(5);
                }
            }
            if (migratedCnt > 0) {
                SD.sync();
            }
            _statusDirty = true;
            VBOOK_LOGI("WiFi",
                       "Folder renamed: '%s' -> '%s' (books=%u, progMigrated=%lu)",
                       oldPath.c_str(),
                       newPath.c_str(),
                       static_cast<unsigned>(childBooks.size()),
                       static_cast<unsigned long>(migratedCnt));
            _server.send(200, "text/plain; charset=utf-8", "OK");
        } else {
            const int errNo = errno;
            VBOOK_LOGE("WiFi",
                       "Folder rename FAILED: '%s' -> '%s' (errno=%d)",
                       oldPath.c_str(),
                       newPath.c_str(),
                       errNo);
            _server.send(500, "text/plain; charset=utf-8", "分類改名失敗");
        }
        return;
    }

    VBOOK_LOGW("WiFi", "Rename rejected (disallowed path): '%s' -> '%s'", oldPath.c_str(), rawNew.c_str());
    _server.send(403, "text/plain; charset=utf-8", "僅允許操作 /books 內的分類與電子書");
}

bool WifiTransferServer::flushPsramStagingToSd(bool allowPartial, int* outErrno) {
    if (outErrno) {
        *outErrno = 0;
    }
    if (!_uploadFile || !_sramWriteBuf || !_psramStageBuf || _psramStageFill == 0) {
        return true;
    }

    size_t consumed     = 0;
    uint32_t sectorsOut = 0;
    while (consumed < _psramStageFill) {
        const size_t remain = _psramStageFill - consumed;
        if (!allowPartial && remain < 512) {
            break;
        }
        const size_t chunk = std::min<size_t>(512, remain);
        std::memcpy(_sramWriteBuf, _psramStageBuf + consumed, chunk);

        errno                = 0;
        const size_t written = _uploadFile.write(_sramWriteBuf, chunk);
        if (written != chunk) {
            if (outErrno) {
                *outErrno = errno;
            }
            return false;
        }
        consumed            += written;
        _uploadWrittenBytes += written;
        ++sectorsOut;

        if ((sectorsOut & 255u) == 0) {
            vTaskDelay(20);
        } else if ((sectorsOut & 7u) == 0) {
            vTaskDelay(1);
        }
    }

    const size_t leftover = _psramStageFill - consumed;
    if (leftover > 0 && consumed > 0) {
        std::memmove(_psramStageBuf, _psramStageBuf + consumed, leftover);
    }
    _psramStageFill = leftover;

    if (sectorsOut > 0) {
        vTaskDelay(15);
    }

    if (_uploadWrittenBytes - _lastProgressLogBytes >= (1024UL * 1024UL)) {
        _lastProgressLogBytes = _uploadWrittenBytes;
        Serial.printf("[WiFi] Staged & flushed '%s': %.1f MB (%lu ms)\n",
                      _uploadTargetPath.c_str(),
                      static_cast<double>(_uploadWrittenBytes) / (1024.0 * 1024.0),
                      static_cast<unsigned long>(millis() - _uploadStartMs));
    }
    return true;
}

void WifiTransferServer::abortUploadWithError(const std::string& userMsg, const char* logDetail, bool sdIoFault) {
    _uploadValid        = false;
    _uploadAbortedEarly = true;
    _status.lastError   = userMsg;
    _statusDirty        = true;

    // On SD I/O fault, IMMEDIATELY halt all further SD writes/removes so we NEVER corrupt FAT or vbook_0.log!
    if (sdIoFault) {
        SdLogger::instance().setSdReady(false);
        cleanupTempUpload(false);
    } else {
        cleanupTempUpload(true);
    }

    SdLogger::instance().recordPersistentError("WiFi", "%s", logDetail ? logDetail : userMsg.c_str());

    NetworkClient& cli = _server.client();
    if (cli && cli.connected()) {
        char hdr[256];
        std::snprintf(hdr,
                      sizeof(hdr),
                      "HTTP/1.1 400 Bad Request\r\n"
                      "Content-Type: text/plain; charset=utf-8\r\n"
                      "Content-Length: %u\r\n"
                      "Connection: close\r\n\r\n",
                      static_cast<unsigned>(userMsg.size()));
        cli.print(hdr);
        cli.write(reinterpret_cast<const uint8_t*>(userMsg.data()), userMsg.size());
        cli.flush();
        delay(80);
        cli.stop();
    }
}

void WifiTransferServer::cleanupTempUpload(bool removeFromSd) {
    if (_uploadFile) {
        _uploadFile.close();
    }
    _psramStageFill = 0;
    if (_psramStageBuf) {
        free(_psramStageBuf);
        _psramStageBuf = nullptr;
        _psramStageCap = 0;
    }
    if (removeFromSd && _status.sdMounted && SD.exists(kTempUploadPath)) {
        SD.remove(kTempUploadPath);
    }
}

void WifiTransferServer::onUploadStart(const std::string& rawFilename, const std::string& rawTargetDir) {
    _uploadValid          = false;
    _uploadAbortedEarly   = false;
    _psramStageFill       = 0;
    _uploadWrittenBytes   = 0;
    _uploadStartMs        = millis();
    _lastProgressLogBytes = 0;
    _uploadTargetPath.clear();
    _uploadTargetDir.clear();
    cleanupTempUpload(true);

    if (!_status.sdMounted || !SdLogger::instance().isSdReady()) {
        _status.lastError = "MicroSD 卡未就緒或已進入保護狀態";
        VBOOK_LOGE("WiFi", "Upload rejected: SD not ready");
        return;
    }
    if (!_sramWriteBuf) {
        _sramWriteBuf = static_cast<uint8_t*>(
            heap_caps_malloc(512, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!_sramWriteBuf) {
            _status.lastError = "內部記憶體不足";
            VBOOK_LOGE("WiFi", "Upload rejected: 512B SRAM bounce alloc failed");
            return;
        }
    }

    const std::string cleanName = sanitizeFilename(rawFilename);
    if (cleanName.empty()) {
        _status.lastError = "檔名無效";
        VBOOK_LOGW("WiFi", "Upload rejected: invalid filename '%s'", rawFilename.c_str());
        return;
    }

    // Resolve and strictly validate target directory (/books or existing 1-level /books/<collection>)
    std::string targetDir = rawTargetDir.empty() ? "/books" : rawTargetDir;
    if (!isValidBooksDir(targetDir)) {
        abortUploadWithError("目標分類路徑無效", "Upload rejected: invalid target dir", false);
        return;
    }
    {
        File dirChk = SD.open(targetDir.c_str());
        const bool okDir = (dirChk && dirChk.isDirectory());
        if (dirChk) dirChk.close();
        if (!okDir) {
            abortUploadWithError("目標分類目錄不存在", "Upload rejected: target dir missing", false);
            return;
        }
    }

    if (hasExtIgnoreCase(cleanName, ".epub") || hasExtIgnoreCase(cleanName, ".txt")) {
        _uploadTargetDir  = targetDir;
        _uploadTargetPath = targetDir + "/" + cleanName;
    } else if (hasExtIgnoreCase(cleanName, ".ttf") || hasExtIgnoreCase(cleanName, ".ttc") ||
               hasExtIgnoreCase(cleanName, ".otf")) {
        abortUploadWithError("Wi-Fi 僅支援上傳電子書（.epub/.txt）；字型檔請用 USB 隨身碟複製至 /fonts",
                             "Upload rejected: font file blocked over Wi-Fi",
                             false);
        return;
    } else {
        abortUploadWithError("不支援的副檔名（Wi-Fi 僅支援 .epub / .txt 電子書）",
                             "Upload rejected: unsupported extension",
                             false);
        return;
    }

    const int contentLen = _server.clientContentLength();
    if (contentLen > 0 && static_cast<size_t>(contentLen) > (kMaxWifiUploadBytes + 4096UL)) {
        abortUploadWithError("檔案超過 Wi-Fi 上限 (5 MB)，請改用 USB 隨身碟模式傳輸",
                             "Upload rejected: exceeds 5MB Wi-Fi safety cap",
                             false);
        return;
    }

    VBOOK_LOGI("WiFi", "Upload START raw='%s' -> target='%s'", rawFilename.c_str(), _uploadTargetPath.c_str());
    SdLogger::instance().logDirInventory("WiFi", _uploadTargetDir.c_str());

    static constexpr size_t kStageTiers[2] = {kPsramStageBytes, 64UL * 1024UL};
    for (size_t cap : kStageTiers) {
        _psramStageBuf = static_cast<uint8_t*>(ps_malloc(cap));
        if (_psramStageBuf) {
            _psramStageCap = cap;
            break;
        }
    }
    if (!_psramStageBuf || _psramStageCap < 512) {
        _status.lastError = "PSRAM 暫存緩衝配置失敗";
        SdLogger::instance().recordPersistentError("WiFi", "PSRAM stage alloc failed (free=%lu)", static_cast<unsigned long>(ESP.getFreePsram()));
        return;
    }

    // Ensure /.cache is a genuine directory (auto-heal if a regular file occupies /.cache)
    if (SD.exists("/.cache")) {
        File chk = SD.open("/.cache");
        const bool isDir = (chk && chk.isDirectory());
        if (chk) chk.close();
        if (!isDir) {
            VBOOK_LOGW("WiFi", "/.cache is not a directory; recreating before upload");
            SD.remove("/.cache");
            SD.sync();
            vTaskDelay(15);
            SD.mkdir("/.cache");
            SD.sync();
        }
    } else {
        SD.mkdir("/.cache");
        SD.sync();
    }
    if (SD.exists(kTempUploadPath)) {
        SD.remove(kTempUploadPath);
    }

    errno       = 0;
    _uploadFile = SD.open(kTempUploadPath, FILE_WRITE);
    if (!_uploadFile) {
        const int errNo = errno;
        char logBuf[128];
        std::snprintf(logBuf, sizeof(logBuf), "SD.open temp '%s' failed (errno=%d)", kTempUploadPath, errNo);
        // Opening temp before writing failed: report error cleanly without tripping permanent SD unmount
        abortUploadWithError("SD 卡建立暫存檔失敗，請重試或檢查 /.cache 目錄", logBuf, false);
        return;
    }
    // Strictly enforce 512B stdio buffer so FatFs uses pure single-sector CMD24 writes (zero CMD25!)
    _uploadFile.setBufferSize(512);
    _uploadValid = true;
}

void WifiTransferServer::onUploadWrite(const uint8_t* data, size_t len) {
    if (!_uploadValid || !_uploadFile || !_psramStageBuf || !data || len == 0) {
        return;
    }
    if (_uploadWrittenBytes + _psramStageFill + len > kMaxWifiUploadBytes) {
        abortUploadWithError("檔案超過 Wi-Fi 上限 (5 MB)，請改用 USB 隨身碟模式傳輸",
                             "Upload aborted: exceeded 5MB streaming cap",
                             false);
        return;
    }
    size_t offset = 0;
    while (offset < len) {
        const size_t space  = _psramStageCap - _psramStageFill;
        const size_t toCopy = std::min<size_t>(space, len - offset);
        std::memcpy(_psramStageBuf + _psramStageFill, data + offset, toCopy);
        _psramStageFill += toCopy;
        offset          += toCopy;

        if (_psramStageFill >= _psramStageCap) {
            int errNo = 0;
            if (!flushPsramStagingToSd(false, &errNo)) {
                const uint32_t elapsedMs = millis() - _uploadStartMs;
                char userBuf[96];
                std::snprintf(userBuf,
                              sizeof(userBuf),
                              "SD 寫入中斷 @ %.2fMB (err=%d)",
                              static_cast<double>(_uploadWrittenBytes) / (1024.0 * 1024.0),
                              errNo);
                char logBuf[220];
                std::snprintf(logBuf,
                              sizeof(logBuf),
                              "Write FAIL '%s' @ %lu B (%.2fMB, errno=%d, %lums)",
                              _uploadTargetPath.c_str(),
                              static_cast<unsigned long>(_uploadWrittenBytes),
                              static_cast<double>(_uploadWrittenBytes) / (1024.0 * 1024.0),
                              errNo,
                              static_cast<unsigned long>(elapsedMs));
                abortUploadWithError(userBuf, logBuf, true);
                break;
            }
        }
    }
}

void WifiTransferServer::onUploadEnd() {
    if (_uploadAbortedEarly) {
        return;
    }
    bool committed = false;
    if (_uploadValid && _uploadFile) {
        int errNo = 0;
        if (!flushPsramStagingToSd(true, &errNo)) {
            char userBuf[96];
            std::snprintf(userBuf,
                          sizeof(userBuf),
                          "SD 尾段寫入失敗 @ %.2fMB (err=%d)",
                          static_cast<double>(_uploadWrittenBytes) / (1024.0 * 1024.0),
                          errNo);
            char logBuf[220];
            std::snprintf(logBuf,
                          sizeof(logBuf),
                          "Tail write FAIL '%s' @ %lu B (errno=%d, %lums)",
                          _uploadTargetPath.c_str(),
                          static_cast<unsigned long>(_uploadWrittenBytes),
                          errNo,
                          static_cast<unsigned long>(millis() - _uploadStartMs));
            abortUploadWithError(userBuf, logBuf, true);
            return;
        }
        _uploadFile.flush();
        _uploadFile.close();
    } else if (_uploadFile) {
        _uploadFile.close();
    }

    if (_psramStageBuf) {
        free(_psramStageBuf);
        _psramStageBuf  = nullptr;
        _psramStageCap  = 0;
        _psramStageFill = 0;
    }

    if (_uploadValid && _uploadWrittenBytes > 0) {
        size_t verifiedSize = 0;
        {
            File vf = SD.open(kTempUploadPath, FILE_READ);
            if (vf) {
                verifiedSize = vf.size();
                vf.close();
            }
        }

        if (verifiedSize != _uploadWrittenBytes) {
            _uploadValid      = false;
            _status.lastError = "檔案完整性驗證失敗，已取消套用";
            SdLogger::instance().recordPersistentError("WiFi",
                                                       "Verify MISMATCH '%s': wrote=%lu disk=%lu",
                                                       _uploadTargetPath.c_str(),
                                                       static_cast<unsigned long>(_uploadWrittenBytes),
                                                       static_cast<unsigned long>(verifiedSize));
            cleanupTempUpload();
        } else {
            bool hadBackup = false;
            if (SD.exists(_uploadTargetPath.c_str())) {
                if (SD.exists(kTempBackupPath)) {
                    SD.remove(kTempBackupPath);
                }
                hadBackup = SD.rename(_uploadTargetPath.c_str(), kTempBackupPath);
                if (!hadBackup) {
                    VBOOK_LOGW("WiFi", "Backup rename failed for '%s'; trying remove", _uploadTargetPath.c_str());
                    SD.remove(_uploadTargetPath.c_str());
                }
            }

            if (SD.rename(kTempUploadPath, _uploadTargetPath.c_str())) {
                committed = true;
                if (hadBackup && SD.exists(kTempBackupPath)) {
                    SD.remove(kTempBackupPath);
                }
                SD.sync();
            } else {
                _uploadValid      = false;
                _status.lastError = "寫入目標目錄失敗（原檔案已保留）";
                SdLogger::instance().recordPersistentError("WiFi",
                                                           "Rename '%s' -> '%s' FAILED (errno=%d)",
                                                           kTempUploadPath,
                                                           _uploadTargetPath.c_str(),
                                                           errno);
                if (hadBackup && SD.exists(kTempBackupPath)) {
                    SD.rename(kTempBackupPath, _uploadTargetPath.c_str());
                }
                cleanupTempUpload();
            }
        }
    } else {
        cleanupTempUpload();
        if (_uploadValid) {
            _uploadValid      = false;
            _status.lastError = "上傳檔案為空 (0 bytes)";
        }
    }

    const uint32_t elapsedMs = millis() - _uploadStartMs;
    if (committed) {
        ++_status.uploadedCount;
        _status.lastUploadedFile = _uploadTargetPath;
        _status.lastError.clear();
        _statusDirty = true;
        VBOOK_LOGI("WiFi",
                   "Upload COMMITTED '%s' (%lu bytes in %lu ms)",
                   _uploadTargetPath.c_str(),
                   static_cast<unsigned long>(_uploadWrittenBytes),
                   static_cast<unsigned long>(elapsedMs));
    } else {
        VBOOK_LOGE("WiFi",
                   "Upload FAILED '%s' (wrote=%lu, err='%s', elapsed=%lu ms)",
                   _uploadTargetPath.c_str(),
                   static_cast<unsigned long>(_uploadWrittenBytes),
                   _status.lastError.c_str(),
                   static_cast<unsigned long>(elapsedMs));
    }
    if (!_uploadTargetDir.empty()) {
        SdLogger::instance().logDirInventory("WiFi", _uploadTargetDir.c_str());
    }
}

void WifiTransferServer::onUploadAborted() {
    if (_uploadAbortedEarly) {
        return;
    }
    cleanupTempUpload();
    _uploadValid      = false;
    _status.lastError = "上傳已中斷（未異動原目錄）";
    SdLogger::instance().recordPersistentError("WiFi",
                                               "Upload ABORTED '%s' @ %lu B (%lums)",
                                               _uploadTargetPath.c_str(),
                                               static_cast<unsigned long>(_uploadWrittenBytes),
                                               static_cast<unsigned long>(millis() - _uploadStartMs));
    if (!_uploadTargetDir.empty()) {
        SdLogger::instance().logDirInventory("WiFi", _uploadTargetDir.c_str());
    }
}

void WifiTransferServer::handleRawUploadChunk() {
    HTTPRaw& raw = _server.raw();
    if (raw.status == RAW_START) {
        const String encodedName = _server.header("X-Filename");
        const String decodedName = WebServer::urlDecode(encodedName);
        const String encodedDir  = _server.header("X-Target-Dir");
        const String decodedDir  = encodedDir.length() > 0 ? WebServer::urlDecode(encodedDir) : String("/books");
        onUploadStart(decodedName.c_str(), decodedDir.c_str());
    } else if (raw.status == RAW_WRITE) {
        onUploadWrite(raw.buf, raw.currentSize);
    } else if (raw.status == RAW_END) {
        onUploadEnd();
    } else if (raw.status == RAW_ABORTED) {
        onUploadAborted();
    }
}

void WifiTransferServer::handleUploadChunk() {
    HTTPUpload& upload = _server.upload();
    if (upload.status == UPLOAD_FILE_START) {
        const std::string targetDir = _server.hasArg("dir") ? std::string(_server.arg("dir").c_str()) : "/books";
        onUploadStart(upload.filename.c_str(), targetDir);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
        onUploadWrite(upload.buf, upload.currentSize);
    } else if (upload.status == UPLOAD_FILE_END) {
        onUploadEnd();
    } else if (upload.status == UPLOAD_FILE_ABORTED) {
        onUploadAborted();
    }
}

void WifiTransferServer::handleUploadDone() {
    if (_uploadAbortedEarly) {
        return;
    }
    _server.sendHeader("Connection", "close");
    if (_uploadValid) {
        const std::string msg = "已儲存至 " + _uploadTargetPath;
        _server.send(200, "text/plain; charset=utf-8", msg.c_str());
    } else {
        const std::string err = _status.lastError.empty() ? "上傳失敗" : _status.lastError;
        _server.send(400, "text/plain; charset=utf-8", err.c_str());
    }
}

void WifiTransferServer::handleDeleteFile() {
    _server.sendHeader("Connection", "close");
    if (!_status.sdMounted || !SdLogger::instance().isSdReady()) {
        _server.send(503, "text/plain; charset=utf-8", "SD 卡未就緒或已進入保護狀態");
        return;
    }
    if (!_server.hasArg("path")) {
        _server.send(400, "text/plain; charset=utf-8", "缺少路徑參數");
        return;
    }

    const std::string path = _server.arg("path").c_str();

    // Case A: Delete single book file (/books/<file> or /books/<collection>/<file>)
    if (isValidBookFilePath(path)) {
        if (!SD.exists(path.c_str())) {
            _server.send(404, "text/plain; charset=utf-8", "找不到該電子書");
            return;
        }
        errno = 0;
        if (SD.remove(path.c_str())) {
            SD.sync();
            vTaskDelay(10);
            SettingsStore::removeBookProgress(true, path);
            _statusDirty = true;
            VBOOK_LOGI("WiFi", "Deleted book: '%s'", path.c_str());
            _server.send(200, "text/plain; charset=utf-8", "OK");
        } else {
            const int errNo = errno;
            VBOOK_LOGE("WiFi", "Delete book FAILED: '%s' (errno=%d)", path.c_str(), errNo);
            _server.send(500, "text/plain; charset=utf-8", "刪除失敗");
        }
        return;
    }

    // Case B: Delete a 1-level collection folder (/books/<collection>)
    if (isValidCollectionDir(path)) {
        if (!SD.exists(path.c_str())) {
            _server.send(404, "text/plain; charset=utf-8", "找不到該分類目錄");
            return;
        }

        // Step 1: Collect all direct children and CLOSE directory handle BEFORE deleting any file!
        // Never remove entries while iterating a FatFs directory handle.
        std::vector<std::string> childFiles;
        bool hasNestedSubdir = false;
        {
            File dir = SD.open(path.c_str());
            if (!dir || !dir.isDirectory()) {
                if (dir) dir.close();
                _server.send(400, "text/plain; charset=utf-8", "目標不是目錄");
                return;
            }
            File entry = dir.openNextFile();
            while (entry) {
                std::string raw        = entry.name();
                const size_t sl        = raw.find_last_of('/');
                const std::string base = (sl != std::string::npos) ? raw.substr(sl + 1) : raw;
                if (entry.isDirectory()) {
                    hasNestedSubdir = true;
                } else if (!base.empty()) {
                    childFiles.push_back(path + "/" + base);
                }
                entry.close();
                entry = dir.openNextFile();
            }
            dir.close();
        }

        if (hasNestedSubdir) {
            VBOOK_LOGW("WiFi", "Delete folder blocked (contains nested subdir): '%s'", path.c_str());
            _server.send(400, "text/plain; charset=utf-8", "目錄內含多層子資料夾，請改用 USB 隨身碟模式處理");
            return;
        }

        const bool allowNonEmpty = (_server.hasArg("recursive") && _server.arg("recursive") == "1");
        if (!childFiles.empty() && !allowNonEmpty) {
            _server.send(409, "text/plain; charset=utf-8", "分類內仍有檔案，請確認後再刪除");
            return;
        }

        VBOOK_LOGI("WiFi",
                   "Deleting folder '%s' (childFiles=%u, recursive=%d)",
                   path.c_str(),
                   static_cast<unsigned>(childFiles.size()),
                   allowNonEmpty ? 1 : 0);

        // Step 2: Delete each file sequentially with calm pacing for SD FTL
        uint32_t removedCount = 0;
        for (const auto& cf : childFiles) {
            errno = 0;
            if (!SD.remove(cf.c_str())) {
                const int errNo = errno;
                VBOOK_LOGE("WiFi",
                           "Folder delete aborted at '%s' (%lu/%u, errno=%d)",
                           cf.c_str(),
                           static_cast<unsigned long>(removedCount),
                           static_cast<unsigned>(childFiles.size()),
                           errNo);
                SD.sync();
                _server.send(500, "text/plain; charset=utf-8", "刪除分類內檔案失敗，已中止操作");
                return;
            }
            SettingsStore::removeBookProgress(true, cf);
            ++removedCount;
            vTaskDelay(15);
        }

        SD.sync();
        vTaskDelay(15);

        // Step 3: Remove now-empty directory entry
        errno = 0;
        if (SD.rmdir(path.c_str())) {
            SD.sync();
            vTaskDelay(10);
            _statusDirty = true;
            VBOOK_LOGI("WiFi",
                       "Deleted folder OK: '%s' (removed %lu file(s))",
                       path.c_str(),
                       static_cast<unsigned long>(removedCount));
            _server.send(200, "text/plain; charset=utf-8", "OK");
        } else {
            const int errNo = errno;
            VBOOK_LOGE("WiFi", "SD.rmdir FAILED: '%s' (errno=%d)", path.c_str(), errNo);
            _server.send(500, "text/plain; charset=utf-8", "刪除目錄失敗（目錄可能未清空）");
        }
        return;
    }

    VBOOK_LOGW("WiFi", "Delete rejected: '%s'", path.c_str());
    _server.send(403, "text/plain; charset=utf-8", "僅允許刪除 /books 內的分類與電子書");
}

bool WifiTransferServer::poll() {
    if (!_status.running) {
        return false;
    }
    _server.handleClient();
    if (_statusDirty) {
        _statusDirty = false;
        return true;
    }
    return false;
}

void WifiTransferServer::stop() {
    const uint32_t t0 = millis();
    cleanupTempUpload();
    if (_status.running) {
        _server.stop();
        MDNS.end();
        _status.running = false;
    }
    if (WiFi.getMode() != WIFI_MODE_NULL) {
        WiFi.softAPdisconnect(true);
        WiFi.disconnect(true, false);
        WiFi.mode(WIFI_OFF);
    }
    VBOOK_LOGI("WiFi", "Stopped server & Wi-Fi off in %lu ms", static_cast<unsigned long>(millis() - t0));
}

} // namespace vbook
