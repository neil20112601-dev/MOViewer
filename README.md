# Gaussian MO Viewer

把原本 Colab 上的 `GaussianMOParser` 改寫成 Windows 桌面程式：核心用 C++17，介面是嵌在 exe 裡的 HTML（WebView2）。

## 建置（Windows，需要 Visual Studio 2019 16.4+ 或 2022，含 CMake）

```bat
cmake -S . -B build -A x64
cmake --build build --config Release
```

- 第一次設定時 CMake 會自動從 nuget.org 下載 `Microsoft.Web.WebView2`（預設 1.0.2739.15，可用 `-DWEBVIEW2_VERSION=` 更換）。
  不能連網時，請手動解壓 nupkg，改用 `-DWEBVIEW2_ROOT=<解壓路徑>`。
- 產物 `build\Release\MOViewer.exe` 是單一檔案（靜態 CRT、靜態 WebView2 loader、HTML 內嵌）。
- 執行需要 WebView2 Runtime（Windows 11 與近期的 Windows 10 已內建）。
- Debug 版會優先讀 exe 旁的 `ui\index.html`，改介面不必重編。

## 使用流程

1. 把 `.log` 拖進視窗（或按「選擇檔案」）。
2. 選 α / β 自旋，勾選要分析的 MO（預設 HOMO−3 ~ LUMO+3；也可用 `1,2` / `1-5` 或點能階圖）。
3. 讀取係數後，選原子與軌域關鍵字（等同原 Python 的過濾；順序就是輸出順序）。
4. 預覽係數（正＝琥珀、負＝青綠），匯出 Excel。

## 與原 Python 的差異

| 項目 | 原 Python | 本程式 |
|---|---|---|
| 讀檔 | `read().splitlines()` 全部載入 | memory-map，逐行掃描，零複製 |
| 解析 | `re` | 手寫掃描器（行為對齊原 regex） |
| 係數儲存 | 每個值一個 dict | 基函數表只存一份 + 每個 MO 一條 double 陣列 |
| 閉殼層標題 | 只認 `Molecular Orbital Coefficients` | 也接受結尾帶冒號的寫法 |
| 同序位列的排序 | pandas outer-merge 副作用，同組內變成字串排序（`10S` 會排在 `1S` 前面） | 維持 log 內的基函數順序 |
| Excel 版面 | `concat` 後所有 MO 欄位橫向展開，各組只共用一個表頭 | 每組 MO（預設 5 個）各自帶表頭，組間空一列；原子編號寫成數字 |
| 輸出檔 | 寫到工作目錄 | 另存新檔對話框 |

## 目錄

```
src/gaussian_core.*   解析核心（可攜，無 Windows 相依）
src/xlsx_writer.*     串流式 xlsx 寫出（stored zip，無第三方相依）
src/engine.*          UI 指令層（JSON in / JSON out，可攜）
src/main.cpp          Win32 + WebView2 外殼
ui/index.html         介面（直接用瀏覽器開會進入示範模式）
tests/                在任何平台跑的驗證（見下）
```

## 測試（Linux / macOS / WSL 皆可）

```bash
cmake -S . -B /tmp/cb && cmake --build /tmp/cb --target core_cli && cp /tmp/cb/core_cli /tmp/core_cli
python3 tests/gen_fake_log.py     # 產生合成 log
python3 tests/compare.py          # 與原 Python 逐項比對（需要 pandas、openpyxl，並把原始碼放在 compare.py 內指定的路徑）
```
