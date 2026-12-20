# 天気+時計ディスプレイ v2 — Waveshare ESP32-C6-LCD-1.47

172×320 LCD に天気と時計を表示するファームウェア（v1のシロ顔表示から置き換え）。

- **メイン画面**: 大きな時刻（HH:MM）・秒・日付、現在の気温・天気・最高/最低気温、湿度・風速
- **BOOT短押し**で画面切替: メイン → 天気詳細（今後6時間の時間別予報・降水確率）→ 時刻/情報詳細（日付・曜日・秒・NTP同期状態・Wi-Fi状態/IP/RSSI・位置・稼働時間）→ メイン
- 詳細画面は **10秒無操作でメイン画面に自動で戻る**
- **BOOT長押し（2秒以上）**: 保存済みWi-Fi設定を消去して再起動（セットアップからやり直し）

天気は Open-Meteo（APIキー不要）、位置は IPジオロケーション（ip-api.com）で概算、
失敗時は名古屋（35.18, 136.91）にフォールバック。時刻は NTP（pool.ntp.org）、Asia/Tokyo。
天気は30分ごとに更新。表示は英語表記（自前5x7フォント＋7セグ風数字、外部素材なし）。

## 対象基板

- Waveshare **ESP32-C6-LCD-1.47**（タッチなし版）
- SoC: ESP32-C6FH8（実機確認済み、Flash 8MB。本ファームは4MB想定イメージで問題なし）
- LCD: ST7789、172×320、SPI。表示オフセット X=34、色反転あり
- ピン: MOSI=GPIO6 / SCLK=GPIO7 / CS=GPIO14 / DC=GPIO15 / RST=GPIO21 / BL=GPIO22
- BOOTボタン = GPIO9（押下でLow）、バックライト約40%（Waveshare推奨50%以下）

出典: https://docs.waveshare.com/ESP32-C6-LCD-1.47

## 書き込み（AndroidEspTools）

1. スマホに AndroidEspTools を入れる（GitHub: xerootg/AndroidEspTools のリリースAPK）
2. USB OTGケーブルで基板をスマホに接続
3. アプリの Device タブでポートに Connect（Monitorタブは開かない。開くと接続が移ってFlashできない）
4. Flash タブで **`firmware.bin`** を選び、オフセット **`0x0`**（Merged image）で Flash
   - ⚠️ オフセットが 0x10000 のままだと起動しない（v1で実際に踏んだ）。必ず 0x0
5. 書き込み後、基板が再起動してセットアップ画面になる

`firmware.bin` は bootloader(0x0) + partition table(0x8000) + app(0x10000) の結合イメージ。

- `firmware.bin` … 結合済み（推奨、1,260,624 bytes）
- `firmware-app.bin` … アプリ単体（1,195,088 bytes）。オフセット 0x10000 用（bootloader等が既に入っている場合のみ）

## 初回Wi-Fiセットアップ

1. 基板に「WI-FI SETUP」画面が出る
2. スマホのWi-Fi設定で **`Shiro-Setup`** に接続（パスワードなし）
3. ブラウザで **`http://192.168.4.1`** を開く
4. 自宅Wi-FiのSSIDとパスワードを入力して「Save & Restart」
5. 基板が再起動し、保存したWi-Fiに自動接続 → NTP同期 → 天気が表示される

設定はNVSに保存され、次回以降は自動接続。接続に失敗した場合は
（約50秒試行後）再びセットアップAPが立つ。Wi-Fiを変えたいときは BOOT長押しで消去。

注意: 2.4GHz帯のSSIDを使うこと（ESP32-C6は5GHz不可）。

## ビルド

PlatformIO + ESP-IDF 6.1.1 / esptool v5.4.0 でビルド成功済み。
RAM 46.0%（150,856 / 327,680 bytes）、Flash 38.0%（1,194,420 / 3,145,728 bytes、factoryパーティション3MB）。

```sh
pio run
esptool --chip esp32c6 merge-bin -o firmware.bin --flash-mode dio --flash-size 4MB --flash-freq 80m \
  0x0 .pio/build/esp32-c6/bootloader.bin \
  0x8000 .pio/build/esp32-c6/partitions.bin \
  0x10000 .pio/build/esp32-c6/firmware.bin
```

ソースは `src/main.c` のみ。パーティションは `partitions.csv`（factory 3MB）。
ESP-IDF 6.1にはcJSONが同梱されないため、JSONは自前の軽量抽出でパースしている。

## 未検証点（正直に）

- **v2は実機未テスト**（v1で表示・BOOTボタン・0x0書き込みは実機確認済み。描画基盤は流用）。
- Wi-FiセットアップAP・Webフォーム・NVS保存・再接続は未検証。
- NTP同期、IPジオロケーション、Open-Meteo取得（HTTPS証明書バンドル含む）は未検証。
- 天気アイコン・レイアウトの見た目は実機で未確認。文字がはみ出す画面があるかも。
- 接続失敗時のAPフォールバック、BOOT長押しリセットは未検証。
