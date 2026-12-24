# NEC PC-8801mkIISR Emulator for ESP32

[ [English](#english) | [日本語](#日本語) ]

---

<a id="english"></a>
# English

An emulator for the NEC PC-8801mkIISR using ESP32 and the **FabGL** library: VGA output (640x400 at 55.4 Hz, the rate of the real machine with a 24 kHz monitor), PS/2 keyboard, D88 disk images, FM sound (YM2608 / OPNA, as on the PC-8801FA/MA) and a serial-connected joystick.
Technical notes (what is emulated, sound, joystick protocol) are in `TECHNICAL.md`.

> ⚠️ **Notice Regarding Development**
>
> Most of the main source code is built and modified based on AI-generated code. Therefore, the developer does not completely grasp all internal logic and cannot answer detailed questions regarding source code specifications. Thank you for your understanding.

## 🤝 Credits & Acknowledgments

- **Graphics/Audio Engine**: Uses [FabGL](https://github.com/fdivitto/FabGL) by Fabrizio Di Vittorio.
- **Z80 CPU Core**: z80core, written for this collection (MIT License, Copyright Kure Ichiro; `z80core.c` / `z80core.h`), used for both the main CPU and the FDD sub-CPU.
- **FM sound (YM2608 / OPNA), CRTC / DMA, FDC and the rest**: newly written for this project. The hardware behaviour was studied from the source code and documents of **MAME**, **QUASI88** and **M88**. The OPNA rhythm / ADPCM / status flags follow the behaviour and levels of **fmgen** (cisc) as used in M88 and the Common Source Project.

### 📜 Core Licenses
The Z80 core (z80core) is under the **MIT License**; FabGL follows its own license.

## 🛠️ Build Settings

- **Board Manager**: ESP32 by Espressif Systems (**v2.0.5 Recommended**). **Library**: FabGL v1.0.9. **Board**: `ESP32 Dev Module` (TTGO VGA32).
- **PSRAM** (ON = `"Enabled"`, OFF = `"Disabled"`): With PSRAM ON, a software workaround for the chip errata is built in, and the speed drops by about 20%. With PSRAM OFF, the sketch enables PSRAM by itself without the workaround; this needs an ESP32 of chip revision 3 or later, so on other revisions a PSRAM OFF build does not start.
- **SD card pins**: choose MISO / MOSI with the boot menu item `SD` (MISO 2 / MOSI 12 = TTGO VGA32 and similar boards, MISO 35 / MOSI 12 = ORANGE ESPer and similar, MISO 35 / MOSI 2 = Switch Science FabGL board and similar; SCLK 14 and CS 13 on all). The choice is kept in the ESP32 (NVS, shared by all machines) and used from the next reset. If the SD card cannot be read, a pin selection screen appears (keyboard: Left/Right, Enter = save and restart). Until pins are chosen, the pins near the top of the `.ino` are used (TTGO VGA32). On the FabGL board, add jumpers 16 → 35 and 17 → 2.
- **Display rate** (`PC88_VGA_HZ` near the top of `PC88.ino`): `55` (default) = 55.4 Hz; `56` for monitors that do not accept 55.4 Hz (about 1% faster).
- **EmuLauncher** (optional): a ready-built EmuLauncher and the `.BIN` files of all machines are provided as assets on the [Releases](https://github.com/KureIchiro/ESP32-FabGL-EmuLauncher/releases) page, so it can be flashed without building (see the EmuLauncher README). To build it yourself, copy `emu_switch.h` and `partitions.csv` from the `EmuLauncher` folder into this sketch folder (see `EmuLauncher/README.md`).

## 📂 SD Card

```text
/PC88/N88.ROM               N88-BASIC 32KB (required)
/PC88/N88_0.ROM〜N88_3.ROM  N88 extension ROMs 8KB each (V2 / disk BASIC)
/PC88/N80.ROM               N-BASIC 32KB (optional)
/PC88/DISK.ROM              FDD unit ROM 2KB / 8KB (needed for disks)
/PC88/KANJI1.ROM            Kanji ROM level 1, 128KB (also the character font); KANJI2.ROM optional
/PC88/2608_*.WAV            OPNA rhythm samples (BD, SD, TOP, HH, TOM, RIM; the same files as M88; optional)
/PC88/<folders>/*.D88       disk images
```

## 🚀 Boot Menu

| Item | Description |
| :--- | :--- |
| Disk1 / Disk2 | D88 for each drive (and which disk of a multi-disk file) |
| Mode | N88-BASIC V2 / V1(S) / V1(H) / N-BASIC |
| Clock | 4MHz / 8MHz |
| Joy B1〜B3 | Key pressed by joystick buttons 1–3 (Enter → press the key). Default SPACE / RETURN / ESC |
| SD | SD card pins: MISO / MOSI (Left/Right or Enter changes it; kept in the ESP32 and used from the next reset) |
| Next | Machine to start next (EmuLauncher only): Left/Right = choose, Enter = decide (written to the SD card, shown as "(NEXT AFTER RESET)") |
| Run | Start |

The 1P controller also works in the menus (Up/Down, Left/Right = page, button 1 = Enter, button 2 = ESC).

## 🕹️ Controls

- **`[F12]`**: Pause / Resume. **`[Shift] + [F12]`**: Reset (if a written disk is not saved to SD, the first press only warns).
- **While paused `[F10]` / `[F11]`**: change the disk in drive 1 / 2. **`[Shift] + [F10]` / `[Shift] + [F11]`**: write drive 1 / 2 back to the SD card.
- **Joystick**: the converter of the MSX / MarkIII emulators (serial `IO39`). Directions press keypad 8 / 2 / 4 / 6, buttons 1–3 press the keys chosen in the boot menu.
- **PC controllers**: controllers connected to a PC (USB / Bluetooth) also work. PadToSerial, the PC app of this collection, sends them in the same format from the TX of a 3.3 V USB-serial adapter to `IO39` (mode: 2 players, 3 buttons).
- **Bluetooth controllers without a PC**: write PadToSerialESP32, also part of this collection, to a separate ESP32 board and connect its GPIO25 to `IO39` and GND to GND (mode: 2 players, 3 buttons).

Keys that differ from their keytop (Japanese 106 keyboard):

| PC keyboard | PC-8801 |
| :--- | :--- |
| End / ScrollLock | STOP / HELP |
| Left Alt | GRPH |
| Katakana/Hiragana, right Alt / CapsLock | KANA / CAPS (lock keys; the LEDs show them) |
| PageUp / PageDown | ROLL UP / ROLL DOWN |
| BackSpace, Delete / Home | INS/DEL / HOME (Shift: CLR) |
| Ro (`\`) | `_` |
| F6–F9 | nothing (the PC-8801's F6–F10 are Shift + F1–F5) |

## Limitations

- 24 kHz monitor only (no 15 kHz mode); 640x400 monochrome is shown thinned to 200 lines. Mono sound. No CMT / RS-232C / mouse.

## Disclaimer

IN NO EVENT SHALL FABRIZIO DI VITTORIO OR THE DEVELOPER BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL DAMAGES ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE. USE AT YOUR OWN RISK.

---

<a id="日本語"></a>
# 日本語

ESP32 と **FabGL** ライブラリを使った NEC PC-8801mkIISR のエミュレータです。VGA 出力（640×400・55.4Hz。24kHz モニタをつないだ実機と同じ）、PS/2 キーボード、D88 ディスクイメージ、FM 音源（YM2608 / OPNA。PC-8801FA/MA と同じ）、シリアル接続のジョイスティックに対応しています。
技術的な説明（再現しているもの、音、ジョイスティックの通信）は `TECHNICAL.md` にあります。

> ⚠️ **開発に関するご注意**
>
> メインソースコードの大部分は AI 生成コードをベースに構築・改変しているため、開発者もすべてのロジックを完全に把握しているわけではありません。そのため、ソースコードの詳細な仕様や内部ロジックに関する質問にはお答えできかねます。あらかじめご了承ください。

## 🤝 クレジットと謝辞

- **グラフィック/オーディオエンジン**: Fabrizio Di Vittorio 氏による [FabGL](https://github.com/fdivitto/FabGL) を使用。
- **Z80 CPU コア**: このシリーズのために書いた z80core（MIT ライセンス、Copyright Kure Ichiro。`z80core.c`・`z80core.h`）。本体とサブ CPU の両方に使用。
- **FM 音源（YM2608 / OPNA）、CRTC・DMA、FDC など**: 本プロジェクトで新規に作成。実機の動作は **MAME**・**QUASI88**・**M88** のソースコードと資料を突き合わせて調べました。OPNA のリズム・ADPCM・フラグの動きと音量は、M88 や Common Source Project が使っている **fmgen**（cisc 氏）に合わせています。

### 📜 各コアのライセンスについて
Z80 コア（z80core）は **MIT ライセンス**、FabGL はそのライセンスに従います。

## 🛠️ ビルド設定

- **ボードマネージャ**: ESP32 by Espressif Systems（**v2.0.5 推奨**）。**ライブラリ**: FabGL v1.0.9。**ボード**: `ESP32 Dev Module`（TTGO VGA32）。
- **PSRAM**（ON = `"Enabled"`、OFF = `"Disabled"`）: PSRAMをONにするとソフトでのエラッタ対策が入り、20%程度速度が低下します。PSRAMをOFFにするとソフトでPSRAMを有効にし、エラッタ対策は入りません。但し、ESP32のリビジョンが3以降でないと不具合が発生するため、それ以外のリビジョンでは起動しなくしてあります。
- **SD カードのピン**: 起動メニューの「SD」で MISO / MOSI のピン番号を選びます（MISO 2・MOSI 12 = TTGO VGA32 など、MISO 35・MOSI 12 = ORANGE ESPer など、MISO 35・MOSI 2 = スイッチサイエンスの FabGL 開発ボードなど。SCLK 14・CS 13 は共通）。ESP32 の中（NVS。全機種共通）に保存し、次のリセットから使います。SD カードが読めないときはピンを選ぶ画面が出ます（キーボードの ←→、Enter = 保存して再起動）。選ぶまでは `.ino` の先頭近くのピン（TTGO VGA32）を使います。FabGL 開発ボードでは 16 → 35、17 → 2 にジャンパしてください。
- **画面の周波数**（`PC88.ino` の先頭近くの `PC88_VGA_HZ`）: `55`（既定）= 55.4Hz。55.4Hz が映らないモニタは `56`（ソフトが約 1% 速くなる）。
- **EmuLauncher**（使うときだけ）: EmuLauncher は[リリース](https://github.com/KureIchiro/ESP32-FabGL-EmuLauncher/releases)にビルド済みのものと全機種分の `.BIN`（アセット）を用意しているので、ビルドしなくても書き込めます（手順は EmuLauncher の README）。自分でビルドするときは、`EmuLauncher` のフォルダの `emu_switch.h` と `partitions.csv` を、このスケッチのフォルダにコピーします（`EmuLauncher/README.md`）。

## 📂 SD カード

```text
/PC88/N88.ROM               N88-BASIC 32KB（必須）
/PC88/N88_0.ROM〜N88_3.ROM  N88 拡張 ROM 各 8KB（V2・ディスク BASIC）
/PC88/N80.ROM               N-BASIC 32KB（無くてもよい）
/PC88/DISK.ROM              ディスクユニットの ROM 2KB / 8KB（ディスクに必要）
/PC88/KANJI1.ROM            第 1 水準漢字 ROM 128KB（文字のフォントも）。KANJI2.ROM は無くてもよい
/PC88/2608_*.WAV            OPNA のリズム音源の音（BD・SD・TOP・HH・TOM・RIM。M88 と同じファイル。無くてもよい）
/PC88/<フォルダ>/*.D88      ディスクイメージ
```

## 🚀 起動メニュー

| 項目 | 内容 |
| :--- | :--- |
| Disk1 / Disk2 | 各ドライブの D88（複数枚入ったファイルは何枚目か） |
| Mode | N88-BASIC V2 / V1(S) / V1(H) / N-BASIC |
| Clock | 4MHz / 8MHz |
| Joy B1〜B3 | ジョイスティックのボタン 1〜3 で押すキー（Enter のあとキーを押す）。既定は SPACE / RETURN / ESC |
| SD | SD カードのピン: MISO / MOSI（←→ か Enter で変える。ESP32 に保存して次のリセットから使う） |
| Next | 次に起動する機種（EmuLauncher を使うときだけ）: ←→ で選び、Enter で決める（このとき SD カードに書き、「(NEXT AFTER RESET)」と出る） |
| Run | 起動 |

メニューは 1P のコントローラでも操作できます（↑↓、←→ = 1画面送り、ボタン 1 = Enter、ボタン 2 = ESC）。

## 🕹️ 操作方法

- **`[F12]`**: 一時停止 / 再開。**`[Shift] + [F12]`**: リセット（SD に書き戻していないディスクがあるときは、1 回目は警告だけ）。
- **一時停止中に `[F10]` / `[F11]`**: ドライブ 1 / 2 のディスクを入れ替え。**`[Shift] + [F10]` / `[Shift] + [F11]`**: ドライブ 1 / 2 を SD へ書き戻し。
- **ジョイスティック**: MSX・マーク III 版と同じ変換器（シリアル `IO39`）。方向はテンキーの 8 / 2 / 4 / 6、ボタン 1〜3 は起動メニューで決めたキーを押します。
- **PC のコントローラ**: PC につないだコントローラ（USB・Bluetooth）も使えます。このシリーズの PC 用アプリ PadToSerial が、3.3V の USB シリアル変換の TX から `IO39` に同じ形式で送ります（送り方は「2 人・3 ボタン」）。
- **PC なしの Bluetooth コントローラ**: このシリーズの PadToSerialESP32 を別の ESP32 ボードに書き込み、その GPIO25 を `IO39` に、GND を GND につなぐと使えます（送り方は「2人3ボタン」）。

印字と機能が違うキー（日本語 106 キーボード）:

| PC のキーボード | PC-8801 |
| :--- | :--- |
| End / ScrollLock | STOP / HELP |
| 左 Alt | GRPH |
| カタカナひらがな・右 Alt / CapsLock | カナ / CAPS（ロック式。ランプが連動） |
| PageUp / PageDown | ROLL UP / ROLL DOWN |
| BackSpace・Delete / Home | INS/DEL / HOME（Shift で CLR） |
| ろ（`\`） | `_` |
| F6〜F9 | 何もしません（PC-8801 の F6〜F10 は Shift + F1〜F5） |

## できないこと

- 24kHz モニタのみ（15kHz モードなし）。640×400 白黒は 200 ラインに間引いて表示します。音はモノラル。CMT・RS-232C・マウスはありません。

## 免責事項

本ソフトウェアの使用によって生じたいかなる損害についても、FABRIZIO DI VITTORIO 氏および開発者は一切の責任を負いません。自己責任でご利用ください。
