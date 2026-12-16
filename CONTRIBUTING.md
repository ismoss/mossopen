# 参与 / Contributing

## 投稿一个应用 / Submitting an app

1. **Fork** 这个仓库，新建一个分支。
2. 在 `community/` 下建一个文件夹，名字就是你的应用 `id`（如 `yourname.weather`），放进 `manifest.json`、`app.js`，
   要宿主的再加 `server.js`，再写一份简短的 `README.md`。`manifest.json` 里写上 `description`（应用商店的简介）。要求见 [community/README.md](community/README.md)，写法见
   [应用开发指南](docs/APP_GUIDE.md) 和 [官方应用](apps/README.md)。
3. 本地检查：
   ```
   python tools/tpk.py pack community/<id> -o build/tpk
   ```
   ```
   python tools/check_apps.py community
   ```
   能打出 `.tpk`、检查通过就说明 `manifest` 没问题。最好在真机上装上用一用，100%、130%、200% 三档显示大小都看一眼。
4. 提交 PR 到 `main`，按 PR 模板勾选。自动检查会对 `apps/` 和 `community/` 里每个应用打包，检查 JS 语法和 `description`。
5. 维护者看过代码、试过以后合并。合并后[应用商店](https://ismoss.github.io/mossopen/store.html)自动收录你的应用（简介、权限、`.tpk` 下载），不用另外
   申请。之后改应用照样提 PR，记得升 `version`。

1. **Fork** this repository and create a branch.
2. Add a folder under `community/` named after your app `id` (e.g. `yourname.weather`) with `manifest.json`, `app.js`,
   `server.js` if it needs the host, and a short `README.md`. Put a `description` (the app store blurb) in
   `manifest.json`. Requirements are in [community/README.md](community/README.md);
   see the [app guide](docs/APP_GUIDE.md) and the [official apps](apps/README.md) for how to write one.
3. Check locally:
   ```
   python tools/tpk.py pack community/<id> -o build/tpk
   ```
   ```
   python tools/check_apps.py community
   ```
   A `.tpk` and a passing check mean the manifest is valid. Try it on a real device if you can, at all three display
   sizes.
4. Open a PR against `main` and fill in the template. The automatic check packs every app in `apps/` and
   `community/` and checks the JS syntax and the `description`.
5. A maintainer reviews the code, tries it and merges. The [app store](https://ismoss.github.io/mossopen/store.html) then lists your app (blurb,
   permissions, `.tpk` download) by itself. Later changes come as PRs too; remember to raise `version`.

## 改系统、宿主或文档 / Changing the system, the host or the docs

- 先开一个 issue 说清楚要改什么、为什么，大的改动先讨论再动手。/ Open an issue first saying what and why; discuss large
  changes before starting.
- 固件改了界面的，跑一遍渲染测试（见 [docs/BUILD.md](docs/BUILD.md)）；宿主改了的，跑 `host/` 里的测试。/ Run the render
  tests for firmware UI changes (see [docs/BUILD.md](docs/BUILD.md)) and the tests in `host/` for host changes.
- 代码注释中英双语；提交说明简要写清改了什么。/ Comments are bilingual (Chinese and English); commit messages say briefly
  what changed.

## 许可 / License

提交即同意以 [Apache-2.0](LICENSE) 发布你的贡献。/ By contributing you agree to release your work under
[Apache-2.0](LICENSE).
