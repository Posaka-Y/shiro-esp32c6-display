# シロ表示ファーム — Waveshare ESP32-C6-LCD-1.47

白狼シロの顔を 172×320 LCD に表示するファームウェア。瞬きアニメーション付き。
BOOTボタンを押すたびに表情が切り替わる（通常 → 嬉しい → 眠い → びっくり → …）。

## 対象基板（確認済み仕様）

- Waveshare **ESP32-C6-LCD-1.47**（タッチなし版。Touch版は別基板なので注意）
- SoC: ESP32-C6FH4、Flash 4MB、Wi-Fi 6 / BLE 5
- LCD: ST7789、172×320、SPI。表示オフセット X=34（240px RAMの中央に172pxガラス）、色反転あり
- ピン: MOSI=GPIO6 / SCLK=GPIO7 / CS=GPIO14 / DC=GPIO15 / RST=GPIO21 / BL=GPIO22
- BOOTボタン = GPIO9（押下でLow）、RESETボタンあり、WS2812 RGB LED = GPIO8（本ファーム未使用）
- バックライトは Waveshare の注意に従い 50% 以下（本ファームは約40%）

出典: https://docs.waveshare.com/ESP32-C6-LCD-1.47

## 書き込み（AndroidEspTools）

1. スマホに AndroidEspTools を入れる（GitHub: xerootg/AndroidEspTools のリリースAPK）
2. USB OTGケーブルで基板をスマホに接続
3. アプリの Device タブでポートに Connect（チップ検出されるはず）
   - 認識しない場合は BOOT を押しながら RESET をタップしてダウンロードモードへ
4. Flash タブで **`firmware.bin`** を選び、オフセット **`0x0`**（Merged image）で Flash
5. 書き込み後、基板が再起動してシロが表示される

`firmware.bin` は bootloader(0x0) + partition table(0x8000) + app(0x10000) を
esptool merge-bin で1ファイルに結合したもの。単体で 0x0 に書けばよい。

- `firmware.bin` … 結合済み（推奨、289,568 bytes）
- `firmware-app.bin` … アプリ単体。使う場合はオフセット 0x10000（bootloader等が既に入っている場合のみ）

PCから書く場合: `pio run -t upload`（PlatformIO）でも可。

## ビルド

PlatformIO + ESP-IDF（このVMでビルド成功済み、ESP-IDF 6.1.1 / esptool v5.4.0）。

```sh
pio run
# 結合binを作る場合
esptool --chip esp32c6 merge-bin -o firmware.bin --flash-mode dio --flash-size 4MB --flash-freq 80m \
  0x0 .pio/build/esp32-c6/bootloader.bin \
  0x8000 .pio/build/esp32-c6/partitions.bin \
  0x10000 .pio/build/esp32-c6/firmware.bin
```

ソースは `src/main.c` のみ。ベクター描画（楕円・三角形・線）で顔を描いており、画像素材は不要。

## 未検証点（正直に）

- **実機未検証**。ビルド成功と仕様確認まで。表示の向き・色（RGB565のバイト順）・
  オフセット34・色反転は公式仕様と既存作例に基づくが、実物で見ていない。
  - 色がおかしい場合: `src/main.c` の `C()` のバイトスワップを外す
  - 位置がずれる場合: `esp_lcd_panel_set_gap(panel, 34, 0)` を調整
  - 白黒反転する場合: `esp_lcd_panel_invert_color(panel, true)` を false に
- BOOTボタン（GPIO9）の表情切替も実機未検証。
- Wi-Fi/BLE・WS2812 LED・TFカードは未使用。
