# 上架驗證流程（Plugin Marketplace）

Font Mix 走的是 Omarchy 社群外掛商店
（[omarchyplugins.com](https://omarchyplugins.com/)，
`omacom/omarchy-plugin-marketplace`）的「外掛」上架流程。審查方與商店只認
`manifest.json` 的 `id` 作為全站唯一識別，桌面程式與商店的 app id 統一使用
`copy0401.font-mix`（參見 [docs/app-id.md](app-id.md)）。

## 檢查清單（提交前逐項確認）

- [ ] 倉庫是公開 GitHub 倉庫：`copy0401/omarchy-font-mix`
- [ ] 根目錄有 `manifest.json`（一個外掛、唯一一份，位於根目錄）
- [ ] 根目錄有 `README.md`，包含安裝與移除說明
- [ ] 根目錄有 `LICENSE`（MIT），並在 README 註明外部依賴
- [ ] 根目錄有預覽圖 `preview.png`（本次已用你上傳的截圖）
- [ ] `id` 不含保留的 `omarchy.*` 前綴、全部小寫、全域唯一
- [ ] 已在本機跑過 `bin/test`（全綠）
- [ ] 已跑過 `omarchy plugin validate .`（通過）

## manifest.json

```json
{
  "schemaVersion": 1,
  "id": "copy0401.font-mix",
  "name": "Font Mix",
  "version": "0.2.2",
  "author": "copy0401",
  "license": "MIT",
  "description": "Quickly create custom fonts that meet the appearance requirements of the Omarchy Linux",
  "kinds": ["menu"],
  "entryPoints": {
    "menu": "Plugin.qml"
  }
}
```

欄位與限制（來源：`scripts/build-catalog.mjs` 的 `validateManifest`）：

- `schemaVersion` 必須正好是 `1`
- `id`、`name`、`version`、`author`、`description` 都是必填非空字串
- `id`：僅限 `[a-z0-9._-]`、不含 `..`、全小寫、不可用 `omarchy.` 開頭；
  `copy0401.font-mix` 已搜尋過商店目錄，沒有與其他外掛撞名
- 長度上限：`id` 128、`name` 120、`version` 64、`author` 120、
  `description` 500、`license` 120 字元
- `kinds` 只能取 `bar`、`bar-widget`、`menu`、`overlay`、`panel`、`service`
- 每個 kind 都要有對應的 entry point（`menu` → `entryPoints.menu`），
  且必須是安全的相對路徑、檔案存在

## Plugin.qml（啟動外掛）

商店以外掛型式收錄 Font Mix：`Plugin.qml` 是 `menu` 的進入點。
Omarchy shell 呼叫它的 `open()` 時，它以 Quickshell `Process` 的
`startDetached()` 啟動真正的 `fontmix` 桌面程式（Qt Quick 桌面應用無法
直接放進 `kinds`，商店也不提供 `app` kind，這是「原生桌面程式外掛」的
慣用包裝，同款做法可見 `rohan-patnaik/Solitaire` 的 `menu` 外掛）。
找不到 `fontmix` 或啟動 10 秒內失敗時，會透過 `notify-send` 顯示錯誤。
外掛本身不重新安裝、不寫入、不覆蓋任何設定。

## preview.png

- 格式：PNG（商店接受 `png`、`webp`、`jpg`、`jpeg`、`avif`、`gif`）
- 大小上限：50 MB、單格 40 MP
- 本次使用你上傳的 1247×748 截圖，存於倉庫根目錄 `preview.png`
- 商店會自動裁切產生卡片圖與細節圖，不需要自行調整尺寸

## 安全基線（Automated Security Baseline）

提交後驗證流程會對「已驗證 commit」執行靜態安全掃描，找出這些模式：

- `curl-pipe-shell`：curl/wget 直接 pipe 給 shell
- `cargo-git-unpinned`：`cargo install --git` 未鎖 `--rev`
- `remote-git-execution-unpinned`：外部 git 來源未鎖 commit
- `sudoers-dangerous-passwordless-command`：危險的 NOPASSWD 規則
- `privileged-process-control-from-shared-temp`：從 `/tmp` PID 檔做特權控制

能力偵測（需要審查但不是問題）：`installer`、`package-manager`、
`privilege`（出現 `sudo`/`pkexec`）、`remote-build`、
`bundled-executable-binary`、`service-management`、
`sudoers-modification`。

掃描上限：1000 個相關檔案、8 MiB 相關文字、每檔 512 KiB。

### Font Mix 的檢查結果

- 不執行任何下載後執行；`src/mixer.py` 只呼叫本機 `fc-list`/`fc-cache`
  （寫入使用者的字型目錄，是程式的正常功能）
- 沒有 `sudo`/`pkexec`/`systemctl`/PID 檔，沒有 vendored 二進位
- 預期掃描結果：**passed**，能力集為空；之後在 issue 上應顯示
  `Verified`

## 驗證流程（提交後）

1. 開 issue 後，`validate-submission.yml` 會 clone 你的倉庫、讀根目錄
   `manifest.json`，跑 `checkQmlCompatibility`（Qt 6.12 / Quattro 相容性）
2. 確認只找到一份根目錄 manifest（多份或放在子目錄會回
   `unsupported-repository-layout`）
3. 對「已驗證 commit SHA」跑靜態安全基線，bot 在 issue 上回報
   `passed` / `review-required` / `needs-fixes`
4. 只有 `approved-and-verified` 之後才會上架；對外顯示 `Verified`
5. 之後上游有新的 commit 時會顯示 `Update unverified`，需要再走
   驗證更新流程（`verify-plugin.yml`）

## 提交（CLI / AI 方式，同 SUBMISSION.md）

把本目錄 `docs/marketplace-submission.md` 當作 issue body，
確認全部核取方塊後建立：

```sh
gh issue create \
  --repo omacom/omarchy-plugin-marketplace \
  --title "[Plugin]: Font Mix" \
  --body-file docs/marketplace-submission.md
```

> 注意：依 SUBMISSION.md，AI 必須先把完整 title/body 給作者看過、
> 作者明確同意後才可送出 issue。本流程文件先備好內容，送出前會再給你確認。

## 更新既有上架

改動上游後，用「Verify / Update」表單（`verify-plugin.yml`）選
「Verify and publish a newer upstream commit」，貼上 plugin id
`copy0401.font-mix`、倉庫根 URL、目前 HEAD 的 40 位 SHA。

## 外部依賴

- `qt6-base`、`qt6-declarative`（Qt Quick 視窗，系統套件）
- `qt6-svg`（SVG 圖示引擎）
- `python-fonttools`（`src/mixer.py` 的合併引擎）
- `fontconfig`（`fc-list`、`fc-cache`、spacing=100 掃描規則）
- 這些都是 Arch/Omarchy 基礎套件，依 Omarchy 慣例會寫進
  `omarchy-pkgs` 的 PKGBUILD `depends`/`checkdepends`
