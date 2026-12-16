# TreaderOS 应用宿主 / App host

给 TreaderOS 设备装应用、跑应用服务器部分的宿主，设计见 设计文档 §11。一个端口同时提供设备接口 `/v1` 和管理面板 `/panel`；依赖只有 sharp（转图）、playwright-core（共享浏览器）和 noVNC（远程画面），都打在镜像里。

The host that installs apps for TreaderOS devices and runs their server parts; design in 设计文档 §11. One port serves the device API `/v1` and the panel `/panel`; the only dependencies are sharp (images), playwright-core (the shared browser) and noVNC (the remote screen), all inside the image.

## 在 NAS 上部署 / Deploy on a NAS (x86_64 / arm64)

镜像由 GitHub 自动构建，发布在 `ghcr.io/ismoss/treaderos-host`，NAS 上直接拉，不用编译。同一个标签下有 x86_64（amd64）和
arm64 两种，Docker 自动拉和机器对应的那个（树莓派 4/5 的 64 位系统、ARM 架构的 NAS 和云服务器、苹果 M 系列电脑都是 arm64）。
32 位 ARM 不支持。
The image is built by GitHub and published as `ghcr.io/ismoss/treaderos-host`; the NAS pulls it, no build needed.
The same tags carry x86_64 (amd64) and arm64 builds and Docker picks the one for the machine (64-bit Raspberry Pi 4/5,
ARM NAS boxes and cloud servers, Apple silicon Macs are arm64). 32-bit ARM is not supported.

1. 在 NAS 上建一个专门放宿主的空文件夹（下文叫“宿主文件夹”），位置和名字自己定：群晖一般在 `docker` 共享文件夹下，比如 `/volume1/docker/treaderos-host`（这只是例子，实际路径在 File Station 右键 → 属性里看）；飞牛 fnOS 比如 `/vol1/1000/docker/treaderos-host`（别建在已有别的 `docker-compose.yml` 的文件夹里）；威联通比如 `/share/Container/treaderos-host`；Linux 机器放用户目录下就行。从本仓库 `host/` 下载 `docker-compose.yml` 和 `.env.example` 放进去。/ Make an empty folder on the NAS just for the host (the host folder), wherever you like: on Synology usually under the `docker` shared folder, e.g. `/volume1/docker/treaderos-host` (only an example; File Station → Properties shows the real path); on fnOS e.g. `/vol1/1000/docker/treaderos-host` (not inside a folder holding another `docker-compose.yml`); on QNAP e.g. `/share/Container/treaderos-host`; on Linux anywhere in your home directory. Put `docker-compose.yml` and `.env.example` from `host/` in it.
2. 在宿主文件夹里（SSH 先 `cd` 进去，以后的 `docker compose` 命令也都在这里执行）建 `data` 文件夹，再把 `.env.example` 复制一份，**名字改成 `.env`**（点开头、没有 `.txt` 后缀，和 `docker-compose.yml` 放在一起；宿主从它读设置）：/ In the host folder (over SSH `cd` into it first; run every later `docker compose` command there too) make a `data` folder and copy `.env.example` to a file **named exactly `.env`** (leading dot, no `.txt`, next to `docker-compose.yml`; the host reads its settings from it):

   ```bash
   mkdir data
   cp .env.example .env
   ```

   不用命令行的话：电脑上用记事本打开 `.env.example`，改好后“另存为” `.env`、保存类型选“所有文件”，再用 File Station 传上去；或者在 File Station 里复制、重命名。/ Without a terminal: edit `.env.example` in Notepad, Save As `.env` with the type "All files" and upload it with File Station, or copy and rename it in File Station.

3. 编辑 `.env`，一行一项 `名字=值`，等号两边不加空格、值不加引号。大多数人只改密码：/ Edit `.env`, one `NAME=value` per line with no spaces around `=` and no quotes. Most people only change the password:

   ```ini
   ADMIN_PASSWORD=MyHost2026pass
   HOST_PORT=8090
   PUID=1000
   PGID=1000
   TZ=Asia/Shanghai
   ```

   - `ADMIN_PASSWORD`（必填）：面板密码，建议 12 位以上字母和数字，别用空格、`$`、`#`。/ (required) the panel password; 12+ letters and digits, no spaces, `$` or `#`.
   - `HOST_PORT`：面板端口，默认 8090，被占用才换。/ The panel port, 8090 unless taken.
   - `PUID` / `PGID`：宿主运行用的用户，启动时自动把 `data` 的属主改成它，不用手动改权限；想在 NAS 上直接改 `data` 里的文件就填 `id` 命令显示的 `uid`、`gid`（群晖一般 1026 和 100）。/ The user the host runs as; `data` is handed to it on start. To edit `data` on the NAS yourself, use the `uid` and `gid` from `id` (usually 1026 and 100 on Synology).
   - `TZ`：时区，定时任务和睡眠时段按它算。/ The time zone for schedules and sleep windows.
   - `COMPOSE_PROFILES=tomato`：顺带启动番茄下载器，例子里默认就有；用不到番茄书库就删掉。/ Also starts the Tomato downloader; it is in the example by default, delete it if you do not use the Tomato app.
   - 可选再加：`LAN_ADDRESS=<NAS 局域网 IP>`（局域网直连，见下文）。/ Optional extra: `LAN_ADDRESS=<NAS LAN IP>` (LAN direct, below).

   以后改了 `.env` 要再执行 `docker compose up -d` 才生效。/ After editing `.env` later, run `docker compose up -d` again.

4. 拉镜像并启动：/ Pull and start:

   ```bash
   docker compose pull
   docker compose up -d
   ```

   群晖也可以用 Container Manager → 项目 → 新增 → 选宿主文件夹（会读到 `docker-compose.yml`）。飞牛 fnOS 用 Docker 应用 → Compose → 新增项目，路径选宿主文件夹，用文件夹里已有的 `docker-compose.yml`；以后改 `.env` 或升级在项目上点“构建”。/ On Synology, Container Manager → Project → Create → pick the host folder. On fnOS, Docker app → Compose → 新增项目, choose the host folder and keep its `docker-compose.yml`; later, after editing `.env` or to upgrade, use 构建 (build) on the project.

5. 浏览器打开 `http://<NAS 地址>:8090/panel/`，用 `ADMIN_PASSWORD` 登录。/ Open the panel and sign in.

应用的设置在面板“应用 › 设置”；有自己面板页的应用（小红书、微博、X）点“面板”：登录、关注列表、用量、备份，以及宿主按时自动拉内容的定时任务（下次时间、上次结果、立即运行）。定时任务和睡眠时段按 `.env` 里的 `TZ` 算。/ App settings are under Apps › Settings; apps with their own page (Xiaohongshu, Weibo, X) have a Panel button for sign-in, follows, usage, backup and the scheduled pulls (next run, last result, run now). Schedules and sleep windows follow `TZ` in `.env`.

升级宿主：再执行一次 `docker compose pull` 和 `docker compose up -d`，`data` 和 `.env` 不动。/ To upgrade, run the same two commands again; `data` and `.env` stay.

### 在中国大陆 / In mainland China

国内直连 GitHub 拉镜像很慢，第 1 步改用国内版 [`docker-compose.cn.yml`](docker-compose.cn.yml)，**存成 `docker-compose.yml`**，其余步骤完全一样。它由 `tools/gen_compose_cn.py` 从官方版生成，只差镜像地址：宿主走 `ghcr.nju.edu.cn`（南京大学开源镜像站），番茄下载器走 `dockerproxy.cool`（Docker Hub 代理）。打不开 raw.githubusercontent.com 时，两个文件从网页下载：

Pulling from GitHub is slow in mainland China. In step 1 use the China edition [`docker-compose.cn.yml`](docker-compose.cn.yml), **saved as `docker-compose.yml`**; every other step is the same. `tools/gen_compose_cn.py` generates it from the official file and only the image addresses differ: the host through `ghcr.nju.edu.cn` (Nanjing University's open-source mirror) and the Tomato downloader through `dockerproxy.cool` (a Docker Hub mirror). When raw.githubusercontent.com does not open, fetch both files from the site:

```bash
curl -fsSL -o docker-compose.yml https://ismoss.github.io/mossopen/host/docker-compose.cn.yml
curl -fsSL -o .env.example https://ismoss.github.io/mossopen/host/.env.example
```

这两个都是第三方公益镜像，偶尔可能限速或打不开；拉不动时给 Docker 配上代理，再改用官方版。第一次要下载约 500 MB（大部分是浏览器和字体），以后升级通常只下载几十 MB 的更新部分。改了官方 `docker-compose.yml` 要运行 `python tools/gen_compose_cn.py` 重新生成国内版，CI 会检查两份是否同步。

Both are third-party public mirrors and may be slow or down at times; if a pull stalls, set up a proxy for Docker and use the official file. The first pull is about 500 MB (mostly the browser and fonts); later upgrades usually fetch only a few dozen MB. After changing the official `docker-compose.yml`, run `python tools/gen_compose_cn.py` to regenerate the China edition; CI checks that the two are in sync.

## 在安卓手机上运行 / Run on an Android phone

**没有 NAS 或服务器时，装一个 App 就能把安卓手机（arm64，Android 8+）变成宿主**：App 里跑的是同一份宿主代码，内置番茄下载器，手机开热点让设备连上就能用；小红书、微博、X 用手机自带的 WebView 当浏览器，登录在手机上进行，X 在手机上只能导入 Cookie 登录；没有 Python、远程画面和外网隧道。见 [android/README.md](android/README.md) 和网页教程 [安卓宿主](https://ismoss.github.io/mossopen/android.html)。

**Without a NAS or server, one app turns an Android phone (arm64, Android 8+) into the host**: it runs the same host code with the Tomato downloader built in, and the device joins the phone's hotspot. Xiaohongshu, Weibo and X use the phone's own WebView as the browser with sign-in on the phone, and X signs in there only by importing cookies; there is no Python, remote screen or tunnel. See [android/README.md](android/README.md) and the [Android host](https://ismoss.github.io/mossopen/android.html) guide.

## 外网访问（可选）/ Outside access (optional)

怎么选：Cloudflare 隧道在中国大陆可能连接不稳定；Tailscale Funnel（见下一节）需要自己有 Tailscale 账号（用 Google、Microsoft、GitHub 等账号登录 tailscale.com 注册），免费账号就够用。/ Which one: a Cloudflare tunnel may be unstable in mainland China; Tailscale Funnel (next section) needs your own Tailscale account (sign up at tailscale.com with Google, Microsoft, GitHub and the like), and the free plan is enough.

宿主镜像自带 `cloudflared`（固定版本），在面板的“外网”页里设置，不用另起容器：

- **快速隧道**：不用 Cloudflare 账号，马上给一个 `https://…trycloudflare.com` 的临时地址；宿主重启地址就变。
- **我的隧道**：在 Cloudflare Zero Trust › 网络 › 隧道 新建隧道，加一个公网主机名，服务填 `http://localhost:8090`，把“安装连接器”里的令牌贴进面板。地址固定。令牌只存在宿主的 `data/host/tunnel.json`，面板不再显示。
- 隧道只放行设备接口（`/v1/`）和 `/healthz`：从隧道进来的请求打不开面板，面板只能在局域网用。
- 以前在 `.env` 里填过 `TUNNEL_TOKEN` 的，升级后第一次启动会自动变成“我的隧道”；原来的 `cloudflared` 容器可以删掉（新的 compose 文件里已经没有）。
- 设备上的“宿主地址”换成外网地址后要重新配对一次（配对和地址绑在一起）。

## Tailscale Funnel（可选）/ Tailscale Funnel (optional)

不需要公网 IP、域名、frp 或 Cloudflare：宿主用你的 Tailscale 账号（免费套餐就行）加入你的 tailnet，经 Tailscale Funnel 得到一个固定的公网地址 `https://treaderos-host.<你的 tailnet>.ts.net`。Docker 宿主（0.4.5 起）和安卓宿主（**0.1.12 起**，更早的安卓版在手机上连不通）都支持，面板和步骤一样，固件不用改。

### 第一步：Tailscale 后台打开 HTTPS 证书（只做一次）

1. 浏览器打开 [login.tailscale.com/admin](https://login.tailscale.com/admin)，用你的 Tailscale 账号登录。
2. 点上方的 **DNS**。
3. 找到 **MagicDNS**，没开就点 **Enable MagicDNS**。
4. 往下找到 **HTTPS Certificates**，点 **Enable HTTPS**，在弹出的说明里确认。
5. 这一页能看到你的 tailnet 名（形如 `tail1234ab.ts.net`），宿主的外网地址就是 `https://treaderos-host.` 加上它。

打开 HTTPS 证书不影响现有设备之间怎么连。要知道的是：设备申请证书时，它的名字和 tailnet 名会写进公开的证书透明度日志，只有名字，不是地址，也不代表别人能连进来。

### 第二步：在访问策略里允许 Funnel（只做一次）

1. 点上方的 **Access controls**。
2. 切到 **JSON editor**（策略文件的文本编辑，有的界面叫 Edit file）。
3. 在最外层大括号里、和 `"grants"` / `"acls"` 平级的位置加上下面这段（文件允许尾随逗号；已经有 `"nodeAttrs"` 就把中间那一项加进它的方括号里）：

   ```json
   // 允许设备用 Tailscale Funnel 把服务开到公网。
   "nodeAttrs": [
     {
       "target": ["autogroup:member"],
       "attr":   ["funnel"],
     },
   ],
   ```

4. 点 **Save**。格式不对页面会提示，改好再存。

`autogroup:member` 表示你账号下的设备都可以用 Funnel，但只是“允许”，哪台设备自己不开 Funnel 就什么都不会公开。想只给宿主一台：先在 `"tagOwners"` 里定义一个标签（如 `"tag:treaderos": ["autogroup:admin"]`），在后台 Machines 里给 `treaderos-host` 加上这个标签，再把上面的 `"autogroup:member"` 换成 `"tag:treaderos"`。

### 第三步：在宿主面板里开启

1. 局域网里打开宿主面板，点 **外网**，选 **Tailscale Funnel（地址固定，不用域名和公网 IP）**，点 **保存并应用**。
2. 状态卡片里出现 **打开登录链接，用你的 Tailscale 账号批准**，点开批准（谁先打开这个链接，宿主就加入谁的 tailnet，别发给别人）。
3. 状态变成 **已连接**，下面显示 **外网地址：https://treaderos-host.xxx.ts.net**。第一步、第二步没做好时状态里会写缺什么（HTTPS 没开、`funnel` 属性没设），去后台改好后十几秒内自己连上，不用重启宿主。
4. 回到后台 **Machines**，找到 `treaderos-host`，点右边的 **⋯ › Disable key expiry**。不关的话设备密钥 180 天后过期，Funnel 会断、要重新登录。

### 第四步：设备上填地址

1. 先用手机流量（不连家里 Wi-Fi，也别开 Tailscale App）在浏览器打开 `https://treaderos-host.xxx.ts.net/healthz`，看到 `{"ok":true,...}` 就通了。第一次打开要等 Tailscale 签发证书，可能要一两分钟，超时就过一会儿再刷新。
2. 设备（小纸 Pico 或 Metalio E-Ink4-Plus）：**设置 › 桌面 › 宿主**，地址填 `https://treaderos-host.xxx.ts.net`（不用写端口），重新配对。

在家时设备照样会走局域网直连（见下一节），出门才走 Funnel。

### 管理和关闭

| 想做什么 | 在哪做 |
| --- | --- |
| 暂停 Funnel（地址立刻失效，以后再开地址不变、不用重新登录） | 面板 › 外网 › 选“关闭” › 保存并应用 |
| 退出登录（清掉宿主上的 Tailscale 登录，再开要重新登录） | 面板 › 外网 › 退出 Tailscale 登录 |
| 改名、删除这台、关闭密钥过期 | Tailscale 后台 › Machines › `treaderos-host` |
| 整个 tailnet 都不许用 Funnel | 访问策略里删掉上面那段 `nodeAttrs` |

- 地址固定：只要设备名 `treaderos-host` 和 tailnet 名不变就一直不变。退出登录后重新登录前，先在 Machines 里删掉旧的 `treaderos-host`，不然新登录的会被叫成 `treaderos-host-1`，地址跟着变。
- Funnel 只放行设备接口 `/v1/` 和 `/healthz`，面板等其它路径一律 404；宿主也认得 Funnel 来的请求，面板照旧只能在局域网打开。
- 装了 Tailscale 的电脑或手机（开着 Tailscale）访问这个地址会走 tailnet 内部，连不上，这是正常的（Funnel 只收公网来的）；测试用不装 Tailscale 的网络。
- 流量经 Tailscale 的服务器转发，速度和 Cloudflare 隧道差不多；Tailscale 对 Funnel 有不公开的带宽限制。
- 实现：宿主里的 `tos-funnel`（`host/tsfunnel`，用 Tailscale 的 tsnet 库写的小程序）在进程里加入 tailnet，不要 TUN、不要 root；安卓上不占 VPN，和手机上的 Tailscale App 互不影响。登录状态存在 `data/host/tailscale/`。

The host joins your tailnet with your (free) Tailscale account and gets a fixed public address
`https://treaderos-host.<tailnet>.ts.net` through Tailscale Funnel: no public IP, domain, frp or Cloudflare, and no
firmware change. The Docker host has it from 0.4.5 and the Android host from **0.1.12** (earlier Android builds cannot get
through on a phone), with the same panel and steps. Once in the admin console: **DNS** › enable MagicDNS and **Enable HTTPS** under HTTPS Certificates;
**Access controls** › JSON editor › add the `nodeAttrs` block above (`"attr": ["funnel"]`) and save. Then in the panel's
外网 tab pick Tailscale Funnel, approve the login link, and in **Machines** › `treaderos-host` › **Disable key expiry**.
Check `https://treaderos-host.<tailnet>.ts.net/healthz` from a network without Tailscale (the first request waits for
the certificate), then set that address on the device and pair again. Switch to 关闭 to pause (same address later),
log out in the panel, or delete the machine in the admin console. Only `/v1/` and `/healthz` are forwarded; machine and
tailnet names appear in public certificate transparency logs. `tos-funnel` (host/tsfunnel, built on tsnet) needs no
TUN or root and no VPN slot on Android; its state lives in `data/host/tailscale/`.

## 局域网直连（可选）/ LAN direct (optional)

设备和宿主在同一个 Wi-Fi 时，设备直接连宿主的局域网地址，不绕外网隧道：每个请求从几百毫秒降到几十毫秒，看图、刷缩略图快很多。设备的“宿主地址”照旧填外网地址，不用改。

- 宿主在局域网端口 8091 另开一个 HTTPS（只有设备接口），证书是宿主自己生成的，存在 `data/host/lan.json`。设备经外网拿到局域网地址和这张证书，只认这一张，所以局域网里别的机器冒充不了宿主。
- **Docker**：在 `.env` 里写 `LAN_ADDRESS=<NAS 或电脑的局域网 IP>`（比如 `192.168.1.20`，几个用逗号隔开），compose 里要有 `8091:8091` 端口（新的 compose 文件里已经有）。不写 `LAN_ADDRESS` 就一直走外网隧道（容器自己看到的地址设备连不到）。端口改 `LAN_PORT`。
- **安卓宿主**：自动用手机当前的 Wi-Fi / 热点地址，换网络跟着变，不用设置。
- 设备只在和宿主地址同一网段时去试，试通了才换过去；局域网连不上（出了门、宿主关了）那个请求马上改走外网重发，十分钟后再试局域网；换了 Wi-Fi 重新判断。设备固件 0.0.22 起。

Devices on the same Wi-Fi as the host connect to its LAN address directly instead of going round the tunnel (tens of
milliseconds per request instead of hundreds). The host opens HTTPS on LAN port 8091 (device API only) with a
self-signed certificate kept in `data/host/lan.json`; devices fetch the addresses and this certificate over the tunnel
and trust that certificate alone. Docker: set `LAN_ADDRESS` in `.env` to the NAS / computer LAN IP and publish
`8091:8091` (already in the new compose files); without it devices keep using the tunnel. The Android host uses the
phone's current Wi-Fi / hotspot address by itself. A device tries only addresses on its own subnet, falls back to the
tunnel at once when the LAN fails, and tries the LAN again ten minutes later or after a Wi-Fi change. Firmware 0.0.22
on.

The host image bundles a pinned `cloudflared`, configured in the panel's 外网 tab with no extra container: a quick
tunnel (a temporary trycloudflare.com address, no account) or your own tunnel token (fixed address; public hostname
service `http://localhost:8090`). The token stays in `data/host/tunnel.json`. The tunnel carries only the device API
`/v1/` and `/healthz`; the panel stays LAN only. A `TUNNEL_TOKEN` from an old `.env` becomes "my tunnel" on the first
start, and the old `cloudflared` container can go. Changing the device's host address to the outside one needs a new
pairing.

## 番茄下载器（可选）/ Tomato downloader (optional)

“番茄书库”应用（`apps/tomato.books`）要一个 [Tomato-Novel-Downloader](https://github.com/zhongbai2333/Tomato-Novel-Downloader)。两种用法：

- **跟宿主一起起**（默认）：`.env` 里有 `COMPOSE_PROFILES=tomato`（例子里默认就有；以前照旧例子建的 `.env` 没有这行，要自己加），再 `docker compose up -d`，会顺带拉官方镜像。下载器只在 compose 内部网络里，不对外开端口；书存在 `data/tomato/books`。应用设置里的地址默认就是 `http://tomato-downloader:18423`，不用改。下载器默认跟官方最新版，升级宿主时的 `docker compose pull` 会一起更新它；想固定版本，在 `.env` 里写 `DOWNLOADER_VERSION=v2.5.1-musl` 这样的标签。下载器和宿主用同一个用户（`PUID:PGID`）跑：新版下载器要求 `config.yml` 的属主就是运行它的用户，以前的 compose 用 root 跑，升级后会一直重启、日志里是 “config permissions do not match the private policy”，应用提示“找不到番茄下载器”。换成新的 `docker-compose.yml`（或者给 `tomato-downloader` 加一行 `user: "1000:1000"`）再 `docker compose up -d` 就好。
- **用已有的**：比如 Treader 那套番茄服务器，就把 `.env` 里的 `COMPOSE_PROFILES=tomato` 删掉。在面板“应用 › 番茄书库 › 设置”里把地址改成它的地址（连 Treader 的 hub 就再填 hub 的密码）。这样 Treader、安卓 App 和 TreaderOS 共用一个书库。下载器 2.5 起只认白名单里的主机名：地址用 IP 不用管；用主机名或域名的，要在下载器的 `TOMATO_WEB_ALLOWED_HOSTS` 里加上它（不带端口），否则应用会提示“番茄下载器不认这个地址”。

The Tomato app (`apps/tomato.books`) needs a Tomato-Novel-Downloader. Either start one with the host (the default):
`COMPOSE_PROFILES=tomato` in `.env` (in the example by default; an `.env` made from the older example lacks it, so add
it), then `docker compose up -d`, which also
pulls the official image; it stays inside the compose network with no published port and keeps books in
`data/tomato/books`, and the app's default address `http://tomato-downloader:18423` needs no change. It follows the
official latest release, so the `docker compose pull` of a host upgrade updates it too; to pin one, set a tag such as
`DOWNLOADER_VERSION=v2.5.1-musl` in `.env`. Or use one you
already run, such as Treader's Tomato server: delete `COMPOSE_PROFILES=tomato` from `.env` and set its address (plus the hub password for
Treader's hub) under Apps › Tomato › Settings in the panel, so Treader, the Android app and TreaderOS share one
library. From 2.5 the downloader accepts only listed host names: an IP address needs nothing, but a host or domain
name must be added to the downloader's `TOMATO_WEB_ALLOWED_HOSTS` (without the port), or the app reports that the
downloader does not accept the address.
The downloader runs as the same user as the host (`PUID:PGID`): newer downloaders require `config.yml` to belong to
the user running them, so under the older compose, which ran it as root, an upgrade leaves it restarting with "config
permissions do not match the private policy" and the app reports that it cannot find the downloader. Use the new
`docker-compose.yml` (or add `user: "1000:1000"` to `tomato-downloader`) and run `docker compose up -d`.

## 共享浏览器和远程画面 / Shared browser and remote screen

宿主只提供通用能力（浏览器、VNC 远程画面、Python、图片处理、后台任务、HTTP），具体功能都在应用包里。镜像里带一个 Chromium，有界面地跑在虚拟屏幕上；每个应用用自己的资料（`Apps/<id>/browser/`），登录状态互不影响、长期保存。第一次有应用要用时才打开，空闲 15 分钟关掉。面板“远程画面”能看到并操作这块屏幕；有的网站（比如 X）看到调试端口就不让登录，所以登录走“登录模式”：应用提示要登录时点“去登录”，在画面里登录好点“登录好了”。远程画面只在登录面板后能看，不经过设备接口。

The image carries a Chromium (about 400 MB more compressed) running with a window on a virtual screen, its profile in
`data/browser/profile`; apps such as Xiaohongshu, Weibo and X share it and their sign-ins persist. It opens when an
app first needs it and closes after 15 idle minutes. The panel's remote screen shows and controls that screen; some
sites (X, for one) refuse sign-in with a debugging port open, so sign-ins use login mode: press "sign in" when an app
asks, sign in on the screen, then press "done". The remote screen needs the panel sign-in and never goes through the
device API.

## 面板能做什么 / What the panel does

- **应用**：上传 `.tpk` 安装或升级（同一个 id 的新版本就是升级，保留最近 3 个版本）；回退、停用、卸载（可选保留数据）；按 manifest 的 `settings` 声明填设置（`secret` 类型只存在宿主、不发给设备）；看每个应用的日志。 官方应用的最新安装包在 [Releases](https://github.com/ismoss/mossopen/releases) 的 `-apps.zip` 里。
- **应用商店**（0.4.12 起）：列出[项目网页应用商店](https://ismoss.github.io/mossopen/store.html)里的全部应用，点“安装”直接装到宿主（会核对内容哈希，社区应用装之前先列出它的权限和会访问的域名）。右上角“检查更新”只在点的时候进行，宿主不会自己去查：宿主上装着、商店里也有（按 id）的应用，商店版本更高才更新；宿主上的版本更高（自己传的开发版）不降级，版本一样但内容不同（改过的）不覆盖，商店里没有的应用完全不动。旧版本照样保留 3 个、可以回退。装好或更新后，设备上点“从宿主同步应用”。商店地址默认是项目网页，国内打不开时可以在标签底部换成同样布局的镜像（地址下要有 `store/apps.json`），存在 `host/appstore.json`。手动上传 `.tpk` 照常可用，两条路装的应用没有区别。
- **设备**：设备发起配对后，面板里出现 6 位配对码，核对一致再批准；已配对的设备可以改名、解除配对（令牌立即失效）。
- **日志**：宿主自己的日志和每个应用的日志。
- **语言**（0.4.13 起）：页眉和登录框右边选中文、English、日本語、한국어，记在浏览器里（第一次按浏览器语言选）。面板文字、宿主的报错和做了翻译的应用的设置、面板页都跟着换；给设备的报错按设备的系统语言。

- **Apps**: upload `.tpk` to install or upgrade (same id = upgrade, last 3 versions kept); roll back, disable, uninstall (optionally keeping data); fill settings declared in the manifest (`secret` values stay on the host); per-app logs. The latest official packages are in `-apps.zip` on [Releases](https://github.com/ismoss/mossopen/releases).
- **App store** (from 0.4.12): lists every app in the [project's app store](https://ismoss.github.io/mossopen/store.html); Install puts it straight onto the host (the content hash is checked; a community app first shows its permissions and the domains it reaches). Check for updates (top right) runs only when clicked, never on its own: installed apps whose id is in the store are updated when the store's version is higher; a higher version on the host (your own build) is never downgraded, the same version with different content (your own change) is not overwritten, and apps not in the store are never touched. The last 3 versions stay for rollback. Afterwards, tap Sync apps from host on the device. The store address defaults to the project site and can be changed at the bottom of the tab to a mirror with the same layout (it must serve `store/apps.json`); it is kept in `host/appstore.json`. Manual `.tpk` uploads work as before, and apps installed either way are the same.
- **Devices**: approve pairing requests after checking the 6-digit code; rename or unpair (the token stops working at once).
- **Logs**: the host's own log and each app's log.
- **Language** (from 0.4.13): pick Chinese, English, Japanese or Korean at the right of the header or the sign-in box; it is kept in the browser (first chosen from the browser language). Panel text, host errors and the settings and panel pages of translated apps follow it; errors for devices follow the device's system language.

## 数据目录 / Data directory

每个应用一个文件夹，和设备 TF 卡上的 `Apps/<id>/` 对应；备份、搬家或彻底删掉一个应用都只动这一个文件夹。宿主自己的东西在 `host/`。0.2 以前的布局（`apps/`、`appdata/`、`settings/`、`logs/`）第一次启动时自动搬过来，只改名不删东西。

One folder per app, matching `Apps/<id>/` on the device's TF card; backing up, moving or removing an app touches that
folder alone. The host's own files are under `host/`. The pre-0.3 layout (`apps/`, `appdata/`, `settings/`, `logs/`)
moves over on first start, by renaming only.

```
data/
  Apps/<id>/
    code/                 各版本的包和解开的代码、state.json（宿主管）/ packages, unpacked code, state.json (host-managed)
    data/                 应用的数据：kv.json、files/、blobs/ / the app's data
    settings.json         面板里填的设置（含密钥）/ settings from the panel (with secrets)
    logs/app.log          这个应用的日志 / this app's log
    browser/              这个应用自己的浏览器资料（登录状态）/ this app's browser profile (its sign-ins)
    python/               Python 虚拟环境（按 requirements.txt 建，可删了重建）/ Python venv (rebuildable)
  host/
    devices.json          已配对设备（只存令牌哈希）/ paired devices (token hashes only)
    keys/                 宿主签名私钥 / host signing key
    logs/                 宿主和浏览器的日志 / host and browser logs
  tomato/                 番茄下载器（打开 tomato 才有）/ the Tomato downloader (with tomato on)
```

卸载时选“保留数据”只删 `code/` 和 `python/`，其余都留着，以后装回来接着用；不保留就整个 `Apps/<id>/` 删掉。备份就是备份整个 `data`；`host/keys/` 和各应用的 `settings.json`、`browser/` 里有密钥和登录，不要放到公开的地方。

Uninstalling with "keep data" removes only `code/` and `python/`; otherwise the whole `Apps/<id>/` goes. Back up the
whole `data` folder; `host/keys/`, each app's `settings.json` and `browser/` hold secrets and sign-ins, so keep them
private.

## 备份和搬到新机器 / Backup and moving to a new machine

宿主的全部状态都在宿主文件夹里：`.env`、`docker-compose.yml` 和 `data/`（签名私钥、已配对设备、外网隧道设置和
Tailscale 登录、各应用的代码、数据、设置和浏览器登录、番茄下载器）。整个文件夹搬过去，设备不用重新配对，外网地址也不变。

1. 旧机器上，在宿主文件夹里先停再打包（运行中打包可能拷到写了一半的文件；`data/` 属于 PUID 用户、有些文件只有它能读，所以用 `sudo`）：

   ```bash
   sudo docker compose down
   sudo tar czpf ~/treaderos-host-backup.tgz .
   ```

2. 把备份拷到新机器，解进一个空文件夹（选法同部署第 1 步）：

   ```bash
   mkdir -p ~/treaderos-host && cd ~/treaderos-host
   sudo tar xzpf ~/treaderos-host-backup.tgz
   ```

3. 按新机器改 `.env`：`PUID` / `PGID` 换成新机器的用户（启动时 `data/` 的属主会自动改过去）；填了 `LAN_ADDRESS` 的改成新机器的局域网 IP。新旧机器 CPU 架构不同（x86_64 和 arm64）时删掉 `data/Apps/*/python/`，宿主会重建。

4. `sudo docker compose up -d`，打开面板确认应用、设备和外网都在。

- 新旧两台不要同时运行：同一个隧道令牌或 Tailscale 登录会同时在两处上线，设备的请求时好时坏。确认新机器正常后再删掉旧机器上的文件夹。
- 外网用的是 Cloudflare 临时地址（quick）时，地址本来每次启动都会变，和搬家无关；固定地址的令牌隧道和 Tailscale Funnel 搬过去地址不变。
- 平时的备份就是定期备份整个宿主文件夹（最好先停宿主，或在没人用的时候），恢复方法同上面第 2–4 步。备份里有私钥、令牌和登录，不要放到公开的地方。

The host's whole state is in the host folder: `.env`, `docker-compose.yml` and `data/` (signing key, paired devices,
tunnel settings and the Tailscale sign-in, each app's code, data, settings and browser sign-ins, the Tomato downloader).
Move the whole folder and devices keep their pairing and the outside address stays the same.

1. On the old machine, inside the host folder, stop and then pack (packing while running can catch half-written files;
   `data/` belongs to the PUID user and some files only it can read, hence `sudo`): `sudo docker compose down`, then
   `sudo tar czpf ~/treaderos-host-backup.tgz .`.
2. Copy the archive to the new machine and unpack it into an empty folder (chosen as in step 1 of the deployment):
   `sudo tar xzpf ~/treaderos-host-backup.tgz`.
3. Edit `.env` for the new machine: `PUID` / `PGID` for its user (`data/` is handed over on start) and `LAN_ADDRESS`, if
   set, for its LAN IP. When the CPU architecture changes (x86_64 and arm64), delete `data/Apps/*/python/`; the host
   rebuilds it.
4. `sudo docker compose up -d`, then check apps, devices and outside access in the panel.

- Never run both machines at once: the same tunnel token or Tailscale sign-in would be online in two places and device
  requests would fail at random. Remove the old folder once the new machine works.
- A Cloudflare quick tunnel changes address on every start anyway; a token tunnel and Tailscale Funnel keep their address
  after the move.
- Routine backup is a periodic copy of the whole host folder (preferably stopped, or when idle), restored with steps
  2–4. It holds keys, tokens and sign-ins; keep it private.

## 写应用的服务器部分 / Writing an app's server part

包里放 `server.js`，导出的函数就是设备能调的远程函数（还要在 manifest 的 `remote.functions` 里列出）。每个函数拿到 `(ctx, args)`：

Put `server.js` in the package; exported functions listed in `manifest.remote.functions` are what devices can call. Each receives `(ctx, args)`:

| `ctx` | 说明 / Meaning |
| --- | --- |
| `ctx.settings()` / `ctx.secret(key)` | 面板里填的设置 / settings from the panel |
| `ctx.fetch(url, opts)` | 重定向自动跟（每一跳都查主机）；只能访问 manifest `server.hosts` 里的域名，以及 `server.settingHosts` 列出的设置项里填的网址的主机（用户自己的服务器）；`hosts` 里写 `"*"` 的应用能访问任何网站（0.4.14 起，面板标“任何网站”）/ only hosts in `server.hosts`, plus the hosts of URLs held by the settings named in `server.settingHosts` (the user's own servers); an app whose `hosts` include `"*"` may reach any site (from 0.4.14, marked “any website” in the panel) |
| `ctx.kv.get/set/delete/keys` | 本应用的键值存储 / the app's key-value store |
| `ctx.files.read/write/list/remove` | 本应用的文件 / the app's files |
| `ctx.blob.put(data, type)` / `ctx.blob.remove(ref)` | 存二进制，返回设备下载用的引用（设备用 `remote.save` 存到卡上）；不用了就删 / store binary data, returning the device reference (devices save it to the card with `remote.save`); remove it when no longer needed |
| `ctx.image.gray(data, {width, height, fit, quality})` | 转灰度 JPEG（sharp）/ to a gray JPEG (sharp) |
| `ctx.image.size(data)` | 图的宽高 / an image's size |
| `ctx.image.stripPager({width, height, quality})` | 竖长条漫画按分镜空白切成一屏一页：`feed(图)`、`finish()` 得到每页 JPEG / cut tall comic strips into one page per screen in the gutters: `feed(image)`, `finish()` gives each page as a JPEG |
| `ctx.zip(files)` | 打不压缩的 ZIP（CBZ）/ pack an uncompressed ZIP (CBZ) |
| `ctx.background(key, fn)` / `ctx.isRunning(key)` | 调用返回后接着跑的后台任务（同一个 key 同时一个），跑的时候 worker 不会因为空闲被关掉 / a background task that keeps running after the call returns (one per key); the worker is not closed for idleness meanwhile |
| `ctx.browser.use(async (page, context) => …)` | 共享浏览器（Playwright 页面）：一次只有一个应用在用，排队（面板应用卡片上的“用浏览器排队的优先级”：高的插到低的前面，同级先来先用，正在用的不打断，默认低）；用完自动关标签页 / the shared browser (a Playwright page): one app at a time, queued (the app card's browser queue priority: higher goes ahead of lower, equal ones keep arrival order, the current user is never cut off; low by default); the tab closes afterwards |
| `ctx.browser.needHuman(原因, {loginUrl})` / `ctx.browser.done()` | 在面板“远程画面”上提示要人来做事，给了 loginUrl 就有“去登录” / ask for a person on the panel's remote screen; with loginUrl it offers a sign-in |
| `ctx.python.run(脚本, 参数, {input})` / `ctx.python.json(脚本, 数据)` | 跑包里的 Python 脚本，工作目录是应用的 `data/files`；包里有 `requirements.txt` 就在 `Apps/<id>/python/` 建虚拟环境装依赖（内容变了才重装）/ run a Python script from the package in the app's `data/files`; a `requirements.txt` gets its own venv under `Apps/<id>/python/` (reinstalled only when it changes) |
| `ctx.device` | 调用的设备：id、名字、语言、显示大小 / calling device |
| `ctx.log(...)` / `ctx.warn(...)` | 写到面板的日志 / to the panel log |

一次调用最多 60 秒；超时的 worker 会被重启。worker 不是安全沙箱：`server.hosts` 只管 `ctx.fetch`，管不到 `server.js` 直接用 Node 联网，也管不到 Python 脚本和共享浏览器（见 docs/APP_GUIDE.md 4.1），宿主只该运行你自己信任的应用包。
A call may take 60 seconds at most; a worker that times out is restarted. Workers are not a security sandbox: `server.hosts` only governs `ctx.fetch`, not Node networking used directly by `server.js`, Python scripts or the shared browser (see docs/APP_GUIDE.md 4.1); install only packages you trust.

## 开发 / Development

```bash
npm test                                   # 测试 / tests
DATA_DIR=./data ADMIN_PASSWORD=dev-password node src/main.js
```
