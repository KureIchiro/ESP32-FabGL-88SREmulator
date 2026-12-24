# NEC PC-8801mkIISR Emulator for ESP32: technical notes

## Frame rate

- **55.4 Hz** (55.416 Hz) is the vertical scanning frequency of the real PC-8801 with a 24 kHz (high-resolution) monitor in 25-line mode (448 rasters per frame, 400 displayed). It is not a performance compromise. The "about 60 Hz" often quoted for the PC-8801 is the 15 kHz monitor (approx. 61–62 Hz); this emulator emulates the 24 kHz monitor only.
- VGA output is 640x400 (each PC-8801 line shown twice) at the same 55.4 Hz, and each frame starts at the VGA vertical blank, so the picture never tears.
- `PC88_VGA_HZ`: `55` = 55.4 Hz (same speed as the real machine), `56` = 56.0 Hz (about 1% faster), `60` = the old setting (VGA 60 Hz, emulation timed at 55.4 Hz; the frame boundary can show as a moving tear).

## Emulated

- Main Z80 (4 MHz) + FDD sub-CPU Z80, N88-BASIC V2 / V1(S) / V1(H) / N-BASIC.
- Text (μPD3301 CRTC + μPD8257 DMA, attributes, semigraphics, skip line), 640x200 8-colour graphics with analog palette, ALU / independent plane access.
- YM2608 (OPNA) at ports 44h–47h as on the PC-8801FA/MA: FM 6ch (with LFO, SSG-EG and CSM voice) + SSG 3ch + rhythm (the 2608_*.WAV samples, 16-bit mono PCM; missing ones are silent) + ADPCM with 256KB RAM. Software that only knows the YM2203 sounds the same as on the mkIISR. Beeper and SING (the 1-bit speaker used by pre-SR music).
- μPD765 FDC with D88 images (multi-image files supported). If Disk1 is a multi-disk file and Disk2 is empty, the next disk goes to Disk2 automatically.
- Clock 8MHz: the clock switch of the PC-8801FH and later (port 6Eh); about 1.6× faster than 4MHz, like the real machine with its memory wait.
- Audio: 32768 Hz (`SOUND_RATE` near the top of `PC88.ino`); FM, SSG, rhythm and ADPCM are mixed into the 8-bit DAC.

## How it runs

- Both Z80s run from IRAM with the program counter kept as a memory pointer. Memory is found through a table of 1 KB pages, which is rewritten only when the memory map changes. The disk unit's Z80 is brought up to date at the end of every line and whenever the main Z80 looks at the 8255 between them.
- The three graphic planes are kept together, one 32-bit word per address, so the ALU works on all of them at once. Only the groups of 32 dots whose graphics, text or colours changed are drawn again.

## Not emulated

15 kHz monitor mode, 640x400 monochrome (shown thinned to 200 lines), Sound Board II at A8h–ADh (the OPNA is at 44h–47h instead), stereo, the joystick port, CMT / RS-232C / mouse, memory wait. COPY and the numeric keypad `=` and `,` are not available; Insert, Muhenkan, Henkan and Hankaku/Zenkaku do nothing.

## Joystick

- Same converter and protocol as the MSX / MarkIII emulators: serial `IO39`, 115200 bps, 1 byte per port (b7 = port, b6–b4 = buttons 3–1, b3–b0 = right/left/down/up, active low).
- The SR joystick port (SSG I/O ports) is not emulated (reads as nothing connected): some games read both the port and the keypad with opposite meanings (e.g. keypad 8 = up, lever up = down), so only the key mapping is used.
- Button keys are saved in `/PC88/JOYKEY.CFG`.

---

# NEC PC-8801mkIISR エミュレータ for ESP32: 技術的な説明

## フレームレート

- **55.4Hz**（55.416Hz）は、24kHz（高解像度）モニタをつないだ実機の垂直走査周波数です（25 行モード、1 フレーム 448 ラスタ・表示 400 ラスタ）。性能の都合で下げた値ではありません。PC-8801 が「約 60Hz」と言われるのは 15kHz モニタのとき（約 61〜62Hz）で、このエミュレータは 24kHz モニタのみを再現しています。
- VGA には 640×400（PC-8801 の 1 ラインを 2 回表示）を同じ 55.4Hz で出し、フレームの始まりを VGA の垂直帰線に合わせているので、絵が裂けません。
- `PC88_VGA_HZ`: `55` = 55.4Hz（実機と同じ速さ）、`56` = 56.0Hz（約 1% 速い）、`60` = 以前の設定（VGA は 60Hz、エミュレーションは時間で 55.4Hz。フレームの境目が流れて見えることがある）。

## 再現しているもの

- 本体 Z80（4MHz）＋ FDD のサブ CPU（Z80）、N88-BASIC V2 / V1(S) / V1(H) / N-BASIC。
- テキスト（μPD3301 CRTC ＋ μPD8257 DMA、属性、セミグラフィック、スキップライン）、640×200 8 色グラフィックとアナログパレット、ALU・独立アクセス。
- YM2608（OPNA。PC-8801FA/MA と同じく 44h〜47h）: FM 6ch（LFO・SSG-EG・CSM 音声合成を含む）＋ SSG 3ch ＋ リズム音源（2608_*.WAV。16 ビット・モノラルの PCM。無い音は鳴らない）＋ ADPCM（RAM 256KB）。YM2203 しか知らないソフトは mkIISR と同じ音。ビープと SING（SR より前のソフトの音楽に使われた 1 ビットの音）。
- μPD765 FDC と D88 イメージ（1 ファイルに複数枚入った D88 も可）。Disk1 に複数枚入ったファイルを選び Disk2 が空なら、次の 1 枚を自動で Disk2 に入れます。
- Clock 8MHz: PC-8801FH 以降のクロックの切り替えスイッチ（ポート 6Eh）。実機と同じくメモリウェイトの分を差し引いて 4MHz の約 1.6 倍。
- サウンド: 32768Hz（`PC88.ino` の先頭近くの `SOUND_RATE`）。FM・SSG・リズム・ADPCM を混ぜて 8bit DAC に出力します。

## 動かし方

- 本体とディスクユニットの Z80 は、プログラムカウンタをメモリのポインタで持ち、IRAM で実行します。メモリは 1KB ごとの表で引き、表はメモリの切り替えがあったときだけ書き換えます。ディスクユニットの Z80 は、1 ラインの終わりと、本体の Z80 が間の 8255 を読み書きするたびに、本体の時刻まで進めます。
- グラフィックの 3 プレーンは同じ番地を 1 つの 32 ビットの語にまとめて持ち、ALU は 3 プレーンを一度に扱います。描き直すのは、グラフィック・テキスト・色のどれかが変わった 32 ドットの組だけです。

## 再現していないもの

15kHz モニタ、640×400 白黒（200 ラインに間引いて表示）、A8h〜ADh のサウンドボード II（OPNA は 44h〜47h）、ステレオ、ジョイスティック端子、CMT・RS-232C・マウス、メモリウェイト。COPY とテンキーの `=`・`,` はありません。Insert・無変換・変換・半角/全角 は何もしません。

## ジョイスティック

- MSX・マーク III 版と同じ変換器・同じ通信仕様: シリアル `IO39`、115200bps、ポートごとに 1 バイト（b7 = ポート、b6〜b4 = ボタン 3〜1、b3〜b0 = 右/左/下/上、0 = 押下）。
- SR のジョイスティック端子（SSG の I/O ポート）は再現しません（何もつないでいない扱い）。端子とテンキーを両方読み、上下の意味が逆のゲームがあるためです（テンキー 8 = 上、レバー上 = 下など）。
- ボタンのキー割り当ては `/PC88/JOYKEY.CFG` に保存します。
