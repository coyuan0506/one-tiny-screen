# QQ Candy · QQ 糖

<img src="demo.gif" width="320">

Five line-drawn gummy bears glowing on a tiny screen.
- **Tap** a bear: it squishes and bounces back
- **Hold** for half a second: it melts into a puddle and a fruit pops out; 3 s later it bounces back
- **Tap the top-left corner**: switch between a light background and glow-in-the-dark

五只线稿小熊软糖。轻点压扁弹回；按住半秒化成水、冒出水果，3 秒后弹回；点左上角切换浅色 / 夜光。

## Try it
▶ **[Play in your browser](https://coyuan0506.github.io/one-tiny-screen/qq-candy/web/)** — works on phone too. Press and hold a bear.

▶ **[在浏览器里直接玩](https://coyuan0506.github.io/one-tiny-screen/qq-candy/web/)**（手机也可以），按住小熊试试。

## On the board · 开源固件
[`firmware/`](firmware/) runs on a Waveshare ESP32-P4 4" touch screen (720×720).

- No UI library: the glow is drawn on a small buffer, box-blurred twice and upscaled; outlines are anti-aliased lines drawn straight into the frame
- Both CPU cores draw half the screen each, from two frame buffers taken in turn
- Touch is read from the GT911 over I2C; the panel (ST7703 or JD9365DA) is detected at boot

```bash
cd qq-candy/firmware
idf.py set-target esp32p4
idf.py build flash monitor   # ESP-IDF v5.5.x
```

固件不用 UI 库：光晕画在小图上、模糊两遍再放大，线稿直接画在屏幕帧上；两个核各画半屏。开机自动识别屏幕型号。

Design sketch: [`sketch.png`](sketch.png)
