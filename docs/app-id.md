# 應用程式 id：`copy0401.font-mix`

## 用在哪裡

- **Wayland app_id**：`src/main.cpp` 呼叫
  `app.setDesktopFileName("copy0401.font-mix")`。Qt 的 Wayland 平台外掛
  會把 desktop file name 當成 xdg-shell 的 app_id，因此 Hyprland 與
  launcher 能找到對應的 desktop 檔。
- **desktop entry**：`share/copy0401.font-mix.desktop`，檔名與 app_id
  一致；`StartupWMClass=copy0401.font-mix` 也相同，X11 與 Wayland 都能把
  視窗對回這個 desktop 檔。`Exec=fontmix`、`Icon=fontmix` 指向執行檔與
  圖示。
- **商店外掛 id**：`manifest.json` 的 `id` 也是 `copy0401.font-mix`，
  因此桌面程式的 app id 與商店識別共用同一個值。

## 命名規則

依商店規則使用「reverse-DNS 式」全小寫 id：

```
<owner>.<app>
```

- 不使用保留的 `omarchy.*` 前綴
- 只含小寫字母、數字、點、底線、連字號
- 在全站商店唯一（`omarchyplugins.com` 搜尋過，沒有撞名）

## 相關檔案

- `src/main.cpp`（`setDesktopFileName`）
- `share/copy0401.font-mix.desktop`（檔名與 `StartupWMClass`）
- `CMakeLists.txt`（安裝 desktop 檔到 `applications/`）
- `manifest.json`（商店 `id`）
