# AyuGram NX — AyuGram for Nintendo Switch

AyuGram NX 是 [AyuGram4A](https://github.com/AyuGram/AyuGram4A) 的 Nintendo Switch 自制软件（homebrew）移植版，
以 `.nro` 形式通过 hbmenu 运行。

AyuGram NX is a Nintendo Switch homebrew port of AyuGram4A: an unofficial Telegram client with
AyuGram's ghost mode, saved message history and message filters, and its own on-screen
keyboard with English / 中文 / 日本語 input.

> 非官方客户端，与 Telegram、AyuGram、任天堂均无关联。幽灵模式等功能本身就是 AyuGram 的
> "ToS breaking features"，使用风险自负。

---

## 这个移植是怎么做的

AyuGram4A 是一个 Android 应用：52 MB 的 Java、Android UI、Android 版 tgnet。这些代码一行都无法在
Switch（libnx / devkitA64，无 JVM、无 Android 框架）上运行，所以移植分成两层：

| 层 | 来源 |
|---|---|
| MTProto 传输、应用层、缓存、通话 | [Sporegram](https://github.com/fungalspores/sporegram)（GPL-3.0）——已在 Switch 实机上跑通的 Telegram 客户端，其底层来自 [AAhead](https://github.com/Memetrix/telegram-3ds)（3DS 客户端） |
| SDL2 + FreeType 界面 | Sporegram 的 `switch/` |
| **AyuGram 功能** | 本目录新写：`include/ayu`、`source/ayu`、控制器钩子、设置页、编辑历史查看器 |
| **屏幕键盘 + 输入法** | 本目录新写：`switch/ime`，接入 Sporegram 自绘的键盘；彻底不再调用系统键盘 `swkbd` |

AyuGram4A 中对应功能的位置（`com.radolyn.ayugram`）与这里的对应关系：

| AyuGram4A | AyuGram NX |
|---|---|
| `AyuConfig.sendReadPackets / sendOnlinePackets / sendUploadProgress` | `ayu::Config`，在 `maybe_send_read_report`、`pump_outgoing_status`、`dispatch_activity` 处生效 |
| `AyuConfig.markReadAfterSend`、`sendOfflinePacketAfterOnline` | `AppController::ayu_after_send` |
| `AyuMessagesController`、`DeletedMessage`、`EditedMessage`（Room 数据库） | `ayu::History`（SD 卡上按账号保存的 TSV），在 `apply_deleted_messages` / `apply_edited_message` 处记录 |
| `AyuMessageCell` 的删除/编辑标记 | 消息时间后的 `deleted` / `edited ×N` 标记，Y 菜单 → 「Edit history」 |
| `AyuFilter`、`RegexFiltersPreferencesActivity` | `ayu::filtered`、设置 → AyuGram → 消息过滤 |
| `AyuGramPreferencesActivity` | 设置 → AyuGram（L/R 切换分区） |

配置文件与 AyuGram4A 用同样的键名：`sdmc:/switch/ayugram-nx/ayugram.ini`。

## 功能

**幽灵模式**（设置 → AyuGram）
- 不发送已读回执（消息只在本机标为已读）
- 不发送"在线"状态，账号始终显示离线；发消息后立即补发离线状态
- 不发送"正在输入 / 正在录音"
- 发消息后对该聊天真正标记已读（可关），因为"回复了却没读"会暴露你
- 语音消息的"已播放"回执同样不发送

**消息历史**
- 任何人删除的消息都保留在本机，以 `deleted` 标记显示在原位置
- 每次编辑都保存被替换的旧文本，`edited ×N` 标记；消息 Y 菜单 → 「Edit history」查看所有版本
- 按账号保存在 `sdmc:/switch/ayugram-nx/ayugram-history/`，清缓存不会丢；设置里 Y 一键清除

**消息过滤**
- ECMAScript 正则，忽略大小写；可选只作用于群组和频道，或包括私聊
- 设置 → AyuGram → 「Add a filter」用屏幕键盘输入；Y 删除最后一条

**屏幕键盘（不使用系统键盘）**

| 语言键 / L3 | 输入方式 | 引擎 |
|---|---|---|
| `EN` | 英文 QWERTY | — |
| `中` | 简体中文拼音，整句候选 | [Google Pinyin IME](vendor/googlepinyin)（AOSP，Apache-2.0） |
| `あ` | 罗马字 → 假名 → 汉字，送假名、逐词转换、片假名 | 自写转换器 + [SKK-JISYO.L](vendor/skk-jisyo)（GPL-2.0+） |
| `RU`、`?12` | 俄文 ЙЦУКЕН、符号 | Sporegram 原有布局 |

输入中文/日文时：A 输入字母 · Y 或 R 上屏当前候选 · ZL/ZR 选候选 · L 向前翻页 · X 删一个字母 ·
B 放弃输入 · 触屏可直接点候选。中/日模式下大写字母直接输入英文，标点自动转全角并先上屏。

云密码和代理设置这类单行输入，也是同一个键盘（以模态方式运行，期间保持 MTProto 连接）。

## 安装

1. 从 Actions 的构建产物（或 Release）取得 `ayugram-nx.nro`，放到 SD 卡 `sdmc:/switch/`。
2. 创建 `sdmc:/switch/ayugram-nx/api.txt`，填入你自己在 <https://my.telegram.org/apps> 申请的
   `api_id` / `api_hash`（第一次启动没有这个文件时会自动生成模板）。**本项目不内置任何 API 密钥。**
3. 在 hbmenu 中启动。建议按住 R 启动游戏进入 hbmenu（获得完整内存），而不是从相册进入。
4. 手机 Telegram → 设置 → 设备 → 扫描二维码登录。

更多细节（代理、多账号、语音、通话）见 [Sporegram 的说明](docs/SPOREGRAM-README.md)。

## 构建

需要 devkitPro（devkitA64 + libnx + portlibs）。最省事的是 Docker：

```sh
git clone --recurse-submodules -b switch-port https://github.com/oswaldlow/AyuGram4A.git
cd AyuGram4A/AyuGramNX
docker run --rm -v "$PWD":/project devkitpro/devkita64 bash -c '
  apt-get update -qq && apt-get install -y -qq cmake ninja-build python3 &&
  dkp-pacman -S --noconfirm --needed switch-sdl2 switch-freetype switch-harfbuzz \
    switch-mbedtls switch-libopus switch-opusfile switch-libogg switch-mpg123 \
    switch-libvorbisidec switch-zlib switch-pkg-config switch-ffmpeg &&
  bash /project/scripts/build-ayugram-nx.sh all'
```

输出：`AyuGramNX/ayugram-nx.nro`。`.github/workflows/ayugram-nx.yml` 在每次推送时做同样的构建，
并在 PC 上用真实词典跑输入法测试（`tests/ime_host_test.cpp`）。

## 许可证

- `AyuGramNX/` 整体：**GPL-3.0**（继承自 Sporegram / AAhead，见 `LICENSE`）。
- 仓库其余部分（Android 版 AyuGram4A）：GPL-2.0，未改动。`AyuGramNX/` 不包含 AyuGram4A 的 Java 代码，
  AyuGram 的功能是参照其行为在 C++ 中重新实现的。
- 第三方：Google Pinyin IME（Apache-2.0）、SKK-JISYO.L（GPL-2.0-or-later）、Sporegram 所附的各组件见 `docs/CREDITS.md`。

## 致谢

- [AyuGram4A](https://github.com/AyuGram/AyuGram4A) — Radolyn 及贡献者（"please, don't forget to mention us"）
- [Sporegram](https://github.com/fungalspores/sporegram) — Switch 端的一切基础
- [AAhead / telegram-3ds](https://github.com/Memetrix/telegram-3ds) — Alex Gakh (Memetrix)
- Android Open Source Project — Google Pinyin IME；Qt Virtual Keyboard 的维护版本
- SKK Development Team — SKK-JISYO
