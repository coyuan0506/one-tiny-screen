# Blooming Subway · 花海地铁

<img src="demo.gif" width="320">

A pair of subway doors on a 4-inch screen.
- **Tap**: the doors slide open, the lights fade in, water flows in from the front, flowers grow row by row, and the train starts moving (seamless loop)
- **Tap the water**: ripples
- **Hold 2 s**: doors close, back to the start

点一下车门：门开、灯亮、水流进来、座位上长出花草，列车开起来；点水面有涟漪；长按 2 秒关门重来。

## How it works
The scene is rendered in Blender and played back from the TF card as MJPEG (`intro.mjpeg` + `loop.mjpeg` in the card's root); the board decodes it in hardware and draws the ripples live on top.
