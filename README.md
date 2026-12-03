# one-tiny-screen · 一块小屏

One 4-inch touch screen (ESP32-P4, 720×720), one small idea at a time. Every work has a GIF and a web demo you can play right in the browser; a few are fully open-source, firmware included.

同一块 4 寸 ESP32 触摸屏，每次做一个小东西。每个作品都有 GIF 和可以直接在浏览器里玩的网页 demo；其中一两个完整开源（含板子固件）。

| | Work | What it does | Open source |
|---|---|---|---|
| <img src="qq-candy/demo.gif" width="200"> | [QQ Candy · QQ 糖](qq-candy/) · [▶ play](https://coyuan0506.github.io/one-tiny-screen/qq-candy/web/) | Tap a gummy bear and it squishes; hold it and it melts back into fruit. Tap the corner to switch to glow-in-the-dark. | ✅ web + firmware |
| <img src="blooming-subway/demo.gif" width="200"> | [Blooming Subway · 花海地铁](blooming-subway/) · [▶ play](https://coyuan0506.github.io/one-tiny-screen/blooming-subway/web/) | Tap the doors: they slide open, lights fade in, water flows in and flowers grow along the seats. Tap the water for ripples. | web demo |

## Hardware
- Waveshare ESP32-P4-WIFI6-Touch-LCD-4B (4" 720×720, ST7703 or JD9365DA panel, GT911 touch)
- ESP-IDF v5.5.x

## License
- My code (web demos and firmware): MIT (see LICENSE).
- Display drivers under `*/firmware/components/` are third-party (Waveshare / Espressif) and keep their own licenses, found in each folder.
- Images, GIFs and the drawings themselves: CC BY-NC 4.0 — look and enjoy, but not for sale.

Made by [@coyuan0506](https://github.com/coyuan0506) · 小红书 @coyuan
