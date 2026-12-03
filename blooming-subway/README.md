# Blooming Subway · 花海地铁

<img src="demo.gif" width="320">

A pair of subway doors on a 4-inch screen.
- **Tap**: the doors slide open, the lights fade in, water flows in from the front, flowers grow row by row, and the train starts moving (seamless loop)
- **Tap the water**: ripples
- **Hold 2 s** (on the board) / **Close the doors** (on the web): back to the start

点一下车门：门开、灯亮、水流进来、座位上长出花草，列车开起来；点水面有涟漪。

## Try it
▶ **[Play in your browser](https://coyuan0506.github.io/one-tiny-screen/blooming-subway/web/)** — works on phone too.

▶ **[在浏览器里直接玩](https://coyuan0506.github.io/one-tiny-screen/blooming-subway/web/)**（手机也可以），点一下车门试试。

## How it works
The scene is rendered in Blender: one clip for the lights coming on and the flowers growing, one 3-second seamless loop for the moving train. The doors and the ripples are drawn live on top. On the board, the clips play from the TF card as MJPEG with hardware decoding. (Firmware not published.)
