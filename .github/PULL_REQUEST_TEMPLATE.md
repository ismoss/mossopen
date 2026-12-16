## 改了什么 / What changed

<!-- 一两句话。投稿应用的话写应用 id、做什么、需不需要宿主。/ One or two sentences. For an app: its id, what it does,
whether it needs the host. -->

## 检查 / Checklist

- [ ] 应用放在 `community/<id>/`，文件夹名和 `manifest.json` 里的 `id` 一致 / The app is in `community/<id>/` and the
      folder matches the manifest `id`
- [ ] `python tools/tpk.py pack community/<id>` 能打包 / It packs with `tools/tpk.py`
- [ ] `manifest.json` 写了 `description`（应用商店的简介，合并后自动上架）/ `manifest.json` has a `description` (the
      app store blurb; the app is listed automatically once merged)
- [ ] 有 `README.md`：做什么、需不需要宿主、要填哪些设置 / It has a `README.md`: what it does, host needs, settings
- [ ] 外网只走 `ctx.fetch`，`server.hosts` 如实列出所有域名 / Internet access only via `ctx.fetch`, every domain listed
      in `server.hosts`
- [ ] 不收集用户数据，代码里没有密钥和账号 / No user data collected, no keys or accounts in the code
- [ ] 在真机或渲染测试里看过 100%、130%、200% 三档显示大小 / Checked the 100%, 130% and 200% display sizes on a device or in the render tests
- [ ] 改了已有应用的话升了 `version` / Raised `version` when changing an existing app
