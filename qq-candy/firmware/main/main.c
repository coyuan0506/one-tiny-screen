// QQ 糖 · one-tiny-screen（板子版）
// 网页 docs/pages/qq-samples 的同一个东西，搬到 4 寸屏上：五颗线稿小熊软糖平躺在桌上，
// 轻点压扁弹回；按住半秒化成一滩水，水里浮出水果，3 秒后弹回。
// 左上角点一下：在 黑底夜光 / 浅灰底 之间切换；右上角点一下：外轮廓 / 网格线 切换。
//
// 画法：彩色光晕先画在 1/4 大小的小图上、模糊后放大（和网页一样）；线稿直接画在屏幕上。
// 屏幕：ST7703 720×720 MIPI-DSI；触摸：GT911（I2C 0x5D，GPIO7/8）。

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_ldo_regulator.h"
#include "driver/ledc.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_st7703.h"
#include "esp_cache.h"
#include "esp_lcd_jd9365.h"
#include "driver/gpio.h"
#include "lcd_panel_probe.h"
#include "jd9365_720_720_init.h"

static const char *TAG = "qq_candy";

#define W 720
#define GS 8                 // 光晕小图缩小几倍
#define LW (W / GS)          // 光晕小图的边长（90）
#define LN (LW * LW)
#define PI_F 3.14159265f

// ---------------- 屏幕 ----------------
static esp_lcd_panel_handle_t panel;
static uint16_t *fb[2];
static SemaphoreHandle_t frame_done, fb_switched;
// 屏幕读完一整帧、换到新画面时会调这个：在这之前，旧的那块还在被屏幕读，不能往里画（不然会闪 / 撕裂）
static bool on_fb_complete(esp_lcd_panel_handle_t p, esp_lcd_dpi_panel_event_data_t *e, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(fb_switched, &hp);
    return hp == pdTRUE;
}

static bool on_trans_done(esp_lcd_panel_handle_t p, esp_lcd_dpi_panel_event_data_t *e, void *ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(frame_done, &hp);
    return hp == pdTRUE;
}

static void backlight(int pct, int invert)
{
    ledc_timer_config_t t = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                             .timer_num = 1, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK};
    ledc_timer_config(&t);
    ledc_channel_config_t c = {.gpio_num = 26, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = 1,
                               .timer_sel = 1, .duty = 0, .flags = {.output_invert = invert}};
    ledc_channel_config(&c);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, 1, 1023 * pct / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, 1);
}

#define STEP(x) do { esp_err_t _e = (x); ESP_LOGI(TAG, "%s → %s", #x, esp_err_to_name(_e)); } while (0)
static void display_init(void)
{
    // 照官方 waveshare_boards/esp32_p4_wifi6_touch_lcd_4b：这块板子的屏有两种（ST7703 / JD9365DA），开机先问是哪种
    esp_ldo_channel_handle_t l3 = NULL;
    esp_ldo_channel_config_t c3 = {.chan_id = 3, .voltage_mv = 2500};   // MIPI DSI PHY
    STEP(esp_ldo_acquire_channel(&c3, &l3));

    esp_lcd_dsi_bus_handle_t bus;
    esp_lcd_dsi_bus_config_t bc = {.bus_id = 0, .num_data_lanes = 2, .phy_clk_src = 0, .lane_bit_rate_mbps = 480};
    STEP(esp_lcd_new_dsi_bus(&bc, &bus));
    esp_lcd_panel_io_handle_t io;
    esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    STEP(esp_lcd_new_panel_io_dbi(bus, &dbi, &io));

    // 先手动复位一次（官方：低电平有效），复位完才能读到型号
    gpio_config_t rc = {.pin_bit_mask = 1ULL << 27, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rc);
    gpio_set_level(27, 1); vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(27, 0); vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(27, 1); vTaskDelay(pdMS_TO_TICKS(120));

    waveshare_lcd_panel_kind_t kind = WAVESHARE_LCD_PANEL_UNKNOWN;
    esp_err_t pe = waveshare_lcd_panel_probe(io, &kind);
    ESP_LOGI(TAG, "屏幕型号：%s（%s）", kind == WAVESHARE_LCD_PANEL_ST7703 ? "ST7703" : kind == WAVESHARE_LCD_PANEL_JD9365 ? "JD9365" : "没认出来，按 JD9365 试", esp_err_to_name(pe));

    static esp_lcd_dpi_panel_config_t dpi = ST7703_720_720_PANEL_60HZ_DPI_CONFIG(LCD_COLOR_PIXEL_FORMAT_RGB565);
    dpi.num_fbs = 2;
    esp_lcd_panel_dev_config_t dc = {.bits_per_pixel = 16, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .reset_gpio_num = 27};
    if (kind == WAVESHARE_LCD_PANEL_ST7703) {
        static st7703_vendor_config_t vc; vc = (st7703_vendor_config_t){.flags = {.use_mipi_interface = 1}, .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi}};
        dc.vendor_config = &vc;
        STEP(esp_lcd_new_panel_st7703(io, &dc, &panel));
    } else {
        dpi.dpi_clock_freq_mhz = 240.0f / 7.0f;   // JD9365DA 720×720 的时序（官方）
        dpi.video_timing.hsync_back_porch = 30; dpi.video_timing.hsync_pulse_width = 24; dpi.video_timing.hsync_front_porch = 30;
        dpi.video_timing.vsync_back_porch = 16; dpi.video_timing.vsync_pulse_width = 2; dpi.video_timing.vsync_front_porch = 12;
        static jd9365_vendor_config_t vc; vc = (jd9365_vendor_config_t){
            .init_cmds = waveshare_jd9365_720_720_init_cmds,
            .init_cmds_size = sizeof(waveshare_jd9365_720_720_init_cmds) / sizeof(waveshare_jd9365_720_720_init_cmds[0]),
            .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi, .lane_num = 2}};
        dc.vendor_config = &vc;
        STEP(esp_lcd_new_panel_jd9365(io, &dc, &panel));
    }
    STEP(esp_lcd_panel_reset(panel));
    STEP(esp_lcd_panel_init(panel));
    STEP(esp_lcd_dpi_panel_get_frame_buffer(panel, 2, (void **)&fb[0], (void **)&fb[1]));

    frame_done = xSemaphoreCreateBinary(); fb_switched = xSemaphoreCreateBinary();
    esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_color_trans_done = on_trans_done, .on_frame_buf_complete = on_fb_complete};
    STEP(esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, NULL));
    STEP(esp_lcd_panel_disp_on_off(panel, true));
    // 开机诊断：屏幕自己画彩条（不经过我们的画图），背光两种接法各 3 秒
    backlight(85, 1);
    esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_BAR_VERTICAL);
    ESP_LOGI(TAG, "诊断：竖彩条 2 秒");
    vTaskDelay(pdMS_TO_TICKS(2000));
    esp_lcd_dpi_panel_set_pattern(panel, MIPI_DSI_PATTERN_NONE);
    ESP_LOGI(TAG, "屏幕好了，开始画 QQ 糖");
}

// ---------------- 触摸 GT911 ----------------
static i2c_master_dev_handle_t touch_dev;
static bool touch_ok;

static void touch_init(void)
{
    i2c_master_bus_config_t bc = {.i2c_port = 0, .sda_io_num = 7, .scl_io_num = 8, .clk_source = I2C_CLK_SRC_DEFAULT,
                                  .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true};
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) { ESP_LOGE(TAG, "I2C 打不开"); return; }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x5D, .scl_speed_hz = 400000};
    if (i2c_master_bus_add_device(bus, &dc, &touch_dev) != ESP_OK) return;
    touch_ok = i2c_master_probe(bus, 0x5D, 50) == ESP_OK;
    ESP_LOGI(TAG, "触摸 %s", touch_ok ? "好了" : "没找到");
}

// 有手指返回 true，坐标写进 x,y
static bool touch_read(int *x, int *y)
{
    static bool last = false;
    static int lx, ly;
    if (!touch_ok) return false;
    uint8_t reg[2] = {0x81, 0x4E}, st = 0;
    if (i2c_master_transmit_receive(touch_dev, reg, 2, &st, 1, 20) != ESP_OK) return last;
    if (!(st & 0x80)) { *x = lx; *y = ly; return last; }   // 还没有新数据：保持上一次
    int n = st & 0x0F;
    if (n > 0) {
        uint8_t r2[2] = {0x81, 0x50}, d[4];
        if (i2c_master_transmit_receive(touch_dev, r2, 2, d, 4, 20) == ESP_OK) {
            lx = d[0] | (d[1] << 8);
            ly = d[2] | (d[3] << 8);
        }
    }
    uint8_t clr[3] = {0x81, 0x4E, 0};
    i2c_master_transmit(touch_dev, clr, 3, 20);
    last = n > 0;
    *x = lx; *y = ly;
    return last;
}

// ---------------- 小熊的形状：几个椭球圆滑粘在一起，切片取轮廓线 ----------------
static const float PARTS[9][6] = {
    {0, 0.52f, 0, 0.40f, 0.34f, 0.30f},      // 头
    {0.28f, 0.82f, 0, 0.12f, 0.12f, 0.09f},  // 耳
    {-0.28f, 0.82f, 0, 0.12f, 0.12f, 0.09f},
    {0, 0.45f, 0.26f, 0.13f, 0.09f, 0.07f},  // 鼻头
    {0, -0.12f, 0, 0.42f, 0.48f, 0.32f},     // 身体
    {0.43f, 0.05f, 0.03f, 0.13f, 0.22f, 0.12f},  // 手
    {-0.43f, 0.05f, 0.03f, 0.13f, 0.22f, 0.12f},
    {0.22f, -0.58f, 0.06f, 0.18f, 0.18f, 0.18f}, // 脚
    {-0.22f, -0.58f, 0.06f, 0.18f, 0.18f, 0.18f},
};
static float smin(float a, float b, float k) { float h = fmaxf(k - fabsf(a - b), 0) / k; return fminf(a, b) - h * h * k * 0.25f; }
static float sdf(float x, float y, float z)
{
    float d = 9;
    for (int i = 0; i < 9; i++) {
        const float *p = PARTS[i];
        float qx = (x - p[0]) / p[3], qy = (y - p[1]) / p[4], qz = (z - p[2]) / p[5];
        float mn = fminf(p[3], fminf(p[4], p[5]));
        d = smin(d, (sqrtf(qx * qx + qy * qy + qz * qz) - 1) * mn, 0.1f);
    }
    return d;
}

static float *SEG; static int NSEG, CAPSEG, N_OUT, N_TOP, N_BOT;
static int outline = 2;   // 2 = 线稿（眼睛鼻子耳朵手脚 + 厚度，主人 11/17 给的参考图）   // 1 = 只画外轮廓（默认，主人 11/17）；0 = 一圈圈的网格线。右上角点一下切换
static void push_seg(const float *a, const float *b)
{
    if (NSEG >= CAPSEG) return;
    memcpy(SEG + NSEG * 6, a, 12); memcpy(SEG + NSEG * 6 + 3, b, 12); NSEG++;
}
// mode 0：z 固定的平面（u=x, v=y）；mode 1：y 固定（u=x, v=z）
static void map_pt(int mode, float c, float u, float v, float *o) { if (mode == 0) { o[0] = u; o[1] = v; o[2] = c; } else { o[0] = u; o[1] = c; o[2] = v; } }
static void slice(int mode, float c, float u0, float u1, float v0, float v1, int nu, int nv)
{
    float *g = malloc(sizeof(float) * (nu + 1) * (nv + 1));
    float p[3];
    for (int j = 0; j <= nv; j++) for (int i = 0; i <= nu; i++) {
        map_pt(mode, c, u0 + (u1 - u0) * i / nu, v0 + (v1 - v0) * j / nv, p);
        g[j * (nu + 1) + i] = sdf(p[0], p[1], p[2]);
    }
#define AT(i, j) g[(j) * (nu + 1) + (i)]
    static const int T[16][2][2] = {{{-1}}, {{3, 0}, {-1}}, {{0, 1}, {-1}}, {{3, 1}, {-1}}, {{1, 2}, {-1}}, {{3, 0}, {1, 2}}, {{0, 2}, {-1}}, {{3, 2}, {-1}},
                                    {{2, 3}, {-1}}, {{0, 2}, {-1}}, {{0, 1}, {2, 3}}, {{1, 2}, {-1}}, {{1, 3}, {-1}}, {{0, 1}, {-1}}, {{3, 0}, {-1}}, {{-1}}};
    for (int j = 0; j < nv; j++) for (int i = 0; i < nu; i++) {
        int c4 = (AT(i, j) < 0) | (AT(i + 1, j) < 0) << 1 | (AT(i + 1, j + 1) < 0) << 2 | (AT(i, j + 1) < 0) << 3;
        if (c4 == 0 || c4 == 15) continue;
        // 4 条边：0 下(i,j)-(i+1,j) 1 右 2 上(i,j+1)-(i+1,j+1) 3 左
        int E[4][4] = {{i, j, i + 1, j}, {i + 1, j, i + 1, j + 1}, {i, j + 1, i + 1, j + 1}, {i, j, i, j + 1}};
        float pts[4][3];
        for (int e = 0; e < 4; e++) {
            float a = AT(E[e][0], E[e][1]), b = AT(E[e][2], E[e][3]), t = a / (a - b);
            float ui = E[e][0] + (E[e][2] - E[e][0]) * t, vj = E[e][1] + (E[e][3] - E[e][1]) * t;
            map_pt(mode, c, u0 + (u1 - u0) * ui / nu, v0 + (v1 - v0) * vj / nv, pts[e]);
        }
        for (int k = 0; k < 2; k++) { if (T[c4][k][0] < 0) break; push_seg(pts[T[c4][k][0]], pts[T[c4][k][1]]); }
    }
#undef AT
    free(g);
}
static void build_mesh(void)
{
    CAPSEG = 8000; SEG = heap_caps_malloc(sizeof(float) * 6 * CAPSEG, MALLOC_CAP_SPIRAM);
    // 先放「外轮廓」：中间一刀 = 平躺时从上面看到的外形；再放上表面一圈（淡淡的，表示有厚度）；后面才是密的网格线
    slice(0, 0, -0.72f, 0.72f, -0.86f, 1.0f, 72, 94); N_OUT = NSEG;
    slice(0, 0.2f, -0.72f, 0.72f, -0.86f, 1.0f, 72, 94); N_TOP = NSEG;
    slice(0, -0.2f, -0.72f, 0.72f, -0.86f, 1.0f, 72, 94); N_BOT = NSEG;   // 下表面一圈：只画露在外面的部分（软糖的侧面厚度）
    const float zs[4] = {-0.22f, -0.11f, 0.11f, 0.22f};
    for (int k = 0; k < 4; k++) slice(0, zs[k], -0.72f, 0.72f, -0.86f, 1.0f, 58, 76);
    for (int k = 0; k < 6; k++) slice(1, -0.55f + k * 0.27f, -0.72f, 0.72f, -0.45f, 0.45f, 58, 38);
    ESP_LOGI(TAG, "小熊线稿 %d 段", NSEG);
}

// ---------------- 水果的线稿 ----------------
typedef struct { float p[70][2]; int n; } Poly;
typedef struct { Poly L[12]; int nl; float dots[40][2]; int nd; } Fruit;
static Fruit FR[5];   // 0 草莓 1 葡萄 2 橙子 3 青苹果 4 柠檬（和 BEARS 顺序一样）
static Poly *newp(Fruit *f) { Poly *p = &f->L[f->nl++]; p->n = 0; return p; }
static void addp(Poly *p, float x, float y) { if (p->n < 70) { p->p[p->n][0] = x; p->p[p->n][1] = y; p->n++; } }
static void ring(Fruit *f, float r, float rx, float ry, int n, float ox, float oy)
{
    Poly *p = newp(f);
    for (int i = 0; i <= n; i++) { float a = i / (float)n * 2 * PI_F; addp(p, ox + cosf(a) * r * rx, oy + sinf(a) * r * ry); }
}
static void build_fruits(void)
{
    Fruit *f; Poly *p;
    // 草莓
    f = &FR[0]; p = newp(f);
    for (int i = 0; i <= 48; i++) { float a = i / 48.f * 2 * PI_F; addp(p, 0.36f * sinf(a) * powf((1 + cosf(a)) / 2, 0.42f), 0.4f * cosf(a) - 0.04f); }
    p = newp(f);
    for (int i = 0; i <= 10; i++) { float a = PI_F / 2 + (i / 10.f - 0.5f) * PI_F * 1.25f, r = (i % 2) ? 0.07f : 0.17f; addp(p, cosf(a) * r, 0.33f + sinf(a) * r * 0.55f - 0.02f); }
    for (float y = -0.24f; y < 0.26f; y += 0.1f) for (float x = -0.25f; x < 0.26f; x += 0.1f) {
        float xx = x + ((((int)lroundf(y * 10)) & 1) ? 0.05f : 0), w = 0.33f * powf((1 + (y + 0.04f) / 0.4f) / 2, 0.42f) * 0.78f;
        if (fabsf(xx) < w && f->nd < 40) { f->dots[f->nd][0] = xx; f->dots[f->nd][1] = y; f->nd++; }
    }
    // 葡萄
    f = &FR[1];
    const float gp[6][2] = {{-0.13f, 0.15f}, {0, 0.17f}, {0.13f, 0.15f}, {-0.07f, 0.03f}, {0.07f, 0.03f}, {0, -0.09f}};
    for (int k = 0; k < 6; k++) ring(f, 0.085f, 1, 1, 20, gp[k][0], gp[k][1]);
    p = newp(f); addp(p, 0, 0.26f); addp(p, 0.02f, 0.36f); addp(p, 0.08f, 0.42f);
    // 橙子片
    f = &FR[2]; ring(f, 0.37f, 1, 1, 40, 0, 0); ring(f, 0.31f, 1, 1, 40, 0, 0);
    for (int k = 0; k < 9; k++) {
        float a = k / 9.f * 2 * PI_F; p = newp(f); addp(p, cosf(a) * 0.03f, sinf(a) * 0.03f); addp(p, cosf(a) * 0.29f, sinf(a) * 0.29f);
    }
    f->dots[0][0] = 0; f->dots[0][1] = 0; f->nd = 1;
    // 青苹果
    f = &FR[3]; p = newp(f);
    for (int i = 0; i <= 64 && p->n < 70; i++) {
        float a = i / 64.f * 2 * PI_F, sx = sinf(a), c = cosf(a);
        float dip = c > 0 ? 0.08f * expf(-powf(sx / 0.22f, 2)) * c : 0;
        addp(p, sx * 0.37f * (1 - 0.1f * fmaxf(0, -c)), c * 0.33f - dip);
    }
    p = newp(f); addp(p, 0, 0.26f); addp(p, 0.02f, 0.35f); addp(p, 0.05f, 0.43f);
    p = newp(f); addp(p, 0.04f, 0.37f); addp(p, 0.12f, 0.47f); addp(p, 0.24f, 0.45f); addp(p, 0.15f, 0.37f); addp(p, 0.04f, 0.37f);
    p = newp(f); for (int i = 0; i <= 10; i++) { float a = 2.3f + i / 10.f * 0.8f; addp(p, cosf(a) * 0.25f, sinf(a) * 0.2f); }
    // 柠檬
    f = &FR[4]; p = newp(f);
    for (int i = 0; i <= 56; i++) { float a = i / 56.f * 2 * PI_F, c = cosf(a); addp(p, c * 0.36f * (1 + 0.16f * powf(fabsf(c), 8)), sinf(a) * 0.25f); }
    p = newp(f); addp(p, 0.41f, 0); addp(p, 0.5f, 0.1f); addp(p, 0.62f, 0.12f); addp(p, 0.55f, 0.03f); addp(p, 0.41f, 0);
    p = newp(f); for (int i = 0; i <= 10; i++) { float a = 2.0f + i / 10.f * 0.9f; addp(p, cosf(a) * 0.24f, sinf(a) * 0.15f); }
}

// ---------------- 五颗糖 ----------------
typedef struct { float r, g, b; } Col;
static Col hex(uint32_t h) { return (Col){((h >> 16) & 255) / 255.f, ((h >> 8) & 255) / 255.f, (h & 255) / 255.f}; }
typedef struct { float x, z, yaw; Col deep, light, ink; } Bear;
static Bear B[5];
#define NB 5
static const int ORDER[NB] = {1, 0, 4, 3, 2};   // 按 z 从远到近画
typedef struct { float s, v, wob, wv, held, m, pt; int phase; float rip[8]; int nrip; } St;
static St S[NB];

static const float CY = W * 0.52f, K = W * 0.135f, D = 6, TILT = 1.12f, THICK = 0.33f;
static float CT, ST_;

static void to_screen(float wx, float wy, float wz, float *o)
{
    float y2 = wy * CT + wz * ST_, z2 = wz * CT - wy * ST_, f = D / (D + z2);
    o[0] = W / 2 + wx * K * f; o[1] = CY - y2 * K * f; o[2] = f;
}
typedef struct { float sx, sy, cy, sn, bx, bz; } Proj;
static float yaw_of(int i, float t) { return B[i].yaw + sinf(t * 0.9f + B[i].x * 2.3f) * 0.12f + S[i].wob * 0.35f; }   // 原地轻轻晃（主人 11/17 要幅度大一点）
static Proj make_proj(int i, float t)
{
    Proj p; St *o = &S[i];
    p.sx = 1 + o->s * 0.45f + o->m * 0.9f;
    p.sy = fmaxf(0.05f, (1 - o->s * 0.58f) * (1 - o->m * 0.93f));
    float y = yaw_of(i, t); p.cy = cosf(y); p.sn = sinf(y); p.bx = B[i].x; p.bz = B[i].z;
    return p;
}
static inline void proj(const Proj *p, float x, float y, float z, float *o)
{
    float X = x * p->sx, Y = (z + THICK) * p->sy, Z = -(y - 0.1f) * p->sx;
    to_screen(X * p->cy + Z * p->sn + p->bx, Y, -X * p->sn + Z * p->cy + p->bz, o);
}
static inline void ground(int i, float yaw, float h, float u, float v, float *o)
{
    float cy = cosf(yaw), sn = sinf(yaw);
    to_screen(u * cy + v * sn + B[i].x, h, -u * sn + v * cy + B[i].z, o);
}


// ---------------- 线稿：五官、耳朵、手脚（在小熊自己的平面坐标里画，贴在上表面） ----------------
#define NFEAT 32
static Poly FEAT[NFEAT]; static int NF;
static void arc(float cx, float cy, float rx, float ry, float a0, float a1, int n)
{
    if (NF >= NFEAT) return;
    Poly *p = &FEAT[NF++]; p->n = 0;
    for (int i = 0; i <= n && i < 70; i++) { float a = (a0 + (a1 - a0) * i / n) * PI_F / 180; addp(p, cx + cosf(a) * rx, cy + sinf(a) * ry); }
}

// 外形线段串成一圈有顺序的点（画「竖着的连接线」要知道前后点）
static float *LOOP; static int NLOOP;
#define ZB (-0.24f)   // 下表面放多低 = 软糖多厚
static void build_loop(void)
{
    LOOP = heap_caps_malloc(sizeof(float) * 2 * (N_OUT + 2), MALLOC_CAP_SPIRAM);
    char *used = calloc(N_OUT, 1);
    float cx = SEG[0], cy = SEG[1]; used[0] = 1;
    LOOP[0] = SEG[0]; LOOP[1] = SEG[1]; LOOP[2] = SEG[3]; LOOP[3] = SEG[4]; NLOOP = 2;
    cx = SEG[3]; cy = SEG[4];
    for (int it = 1; it < N_OUT; it++) {
        int best = -1, end = 0; float bd = 1e9f;
        for (int q = 0; q < N_OUT; q++) {
            if (used[q]) continue;
            const float *sg = SEG + q * 6;
            float d0 = fabsf(sg[0] - cx) + fabsf(sg[1] - cy), d1 = fabsf(sg[3] - cx) + fabsf(sg[4] - cy);
            if (d0 < bd) { bd = d0; best = q; end = 0; }
            if (d1 < bd) { bd = d1; best = q; end = 1; }
        }
        if (best < 0 || bd > 0.05f) break;
        used[best] = 1;
        const float *sg = SEG + best * 6;
        cx = end ? sg[0] : sg[3]; cy = end ? sg[1] : sg[4];
        LOOP[NLOOP * 2] = cx; LOOP[NLOOP * 2 + 1] = cy; NLOOP++;
    }
    free(used);
    ESP_LOGI(TAG, "外形一圈 %d 点", NLOOP);
}

// 小熊上表面不是平的：头、肚子、鼻吻、手、脚、耳朵各鼓起一块（主人 11/17：要看出五官和手脚是凸起来的）
static const float BUMP[10][5] = {   // 中心 x, y, 半径 rx, ry, 鼓多高
    {0, 0.52f, 0.38f, 0.32f, 0.10f}, {0, -0.15f, 0.40f, 0.44f, 0.10f}, {0, 0.44f, 0.15f, 0.12f, 0.16f},
    {0.43f, 0.03f, 0.13f, 0.21f, 0.13f}, {-0.43f, 0.03f, 0.13f, 0.21f, 0.13f},
    {0.22f, -0.6f, 0.17f, 0.17f, 0.13f}, {-0.22f, -0.6f, 0.17f, 0.17f, 0.13f},
    {0.28f, 0.82f, 0.11f, 0.11f, 0.06f}, {-0.28f, 0.82f, 0.11f, 0.11f, 0.06f}, {0, 0.49f, 0.05f, 0.035f, 0.19f}};
static float surf_h(float x, float y)
{
    float h = 0;
    for (int k = 0; k < 10; k++) {
        const float *b = BUMP[k];
        float u = (x - b[0]) / b[2], v = (y - b[1]) / b[3], r = 1 - u * u - v * v;
        if (r > 0) { float hh = b[4] * sqrtf(r); if (hh > h) h = hh; }
    }
    return 0.2f + h;
}

// 鼓包的「边」：鼓包顶上一圈 + 底下一圈露出来的部分，像小熊身上又压出来一小块（手、脚、鼻吻、耳朵）

static int inside_ellipse_after_lift(const Proj *P, float x, float y, float zb, float zt, const float *e)
{
    float X = x * P->sx, Z = -(y - 0.1f) * P->sx;
    float wx = X * P->cy + Z * P->sn + P->bx, wz = -X * P->sn + Z * P->cy + P->bz;
    wz -= (zt - zb) * P->sy * CT / ST_;
    float rx = wx - P->bx, rz = wz - P->bz;
    float X2 = rx * P->cy - rz * P->sn, Z2 = rx * P->sn + rz * P->cy;
    float u = (X2 / P->sx - e[0]) / e[2], v = (0.1f - Z2 / P->sx - e[1]) / e[3];
    return u * u + v * v < 0.97f;
}
static void build_feat(void)
{
    // 照主人 11/17 给的参考线稿：耳朵里一道弧、眼睛、鼻吻 + 鼻头 + 嘴、下巴、手臂内侧、大腿弧、脚掌圈
    arc(0.285f, 0.815f, 0.065f, 0.06f, -70, 130, 16);  arc(-0.285f, 0.815f, 0.065f, 0.06f, 50, 250, 16);
    arc(0.15f, 0.62f, 0.035f, 0.045f, 0, 360, 14);      arc(-0.15f, 0.62f, 0.035f, 0.045f, 0, 360, 14);
    arc(0.23f, -0.64f, 0.08f, 0.07f, 0, 360, 16);       arc(-0.23f, -0.64f, 0.08f, 0.07f, 0, 360, 16);
    arc(0.43f, 0.03f, 0.13f, 0.21f, 105, 280, 22);      arc(-0.43f, 0.03f, 0.13f, 0.21f, 75, -100, 22);
    arc(0.22f, -0.58f, 0.16f, 0.16f, 95, 215, 18);      arc(-0.22f, -0.58f, 0.16f, 0.16f, 85, -35, 18);
    arc(0, 0.44f, 0.14f, 0.11f, 0, 360, 24);            arc(0, 0.49f, 0.05f, 0.035f, 0, 360, 14);
    if (NF < NFEAT) { Poly *p = &FEAT[NF++]; p->n = 0; addp(p, -0.06f, 0.37f); addp(p, 0.065f, 0.365f); }
    arc(0, 0.52f, 0.40f, 0.34f, 232, 308, 16);
}
// 下表面的点会不会被上表面挡住（从屏幕看过去）
static int hidden_bottom(const Proj *P, float x, float y, float zb, float zt)
{
    float X = x * P->sx, Z = -(y - 0.1f) * P->sx;
    float wx = X * P->cy + Z * P->sn + P->bx, wz = -X * P->sn + Z * P->cy + P->bz;
    float h = ((zt + THICK) - (zb + THICK)) * P->sy;
    wz -= h * CT / ST_;
    float rx = wx - P->bx, rz = wz - P->bz;
    float X2 = rx * P->cy - rz * P->sn, Z2 = rx * P->sn + rz * P->cy;
    return sdf(X2 / P->sx, 0.1f - Z2 / P->sx, 0) < -0.004f;   // 上表面就是外形本身
}
// ---------------- 光晕小图（预乘 RGBA，0..1 存成 0..4096） ----------------
static uint16_t *G0[4], *GA[4], *GB[4], *TMP;
static int32_t *CC;   // 合成好的小图 4 通道
static int glow_every = 2, frame_no = 0;

static void glow_clear(void) { for (int c = 0; c < 4; c++) memset(G0[c], 0, LN * 2); }
// 一团光：径向渐变（中心 1 → 0.55 处 0.8 → 边缘 0），src-over 叠到小图上；坐标是全屏像素
static void glow_blob(float cx, float cy, float rx, float ry, Col c, float a)
{
    cx /= GS; cy /= GS; rx /= GS; ry /= GS;
    if (rx < 0.5f || ry < 0.5f || a < 0.01f) return;
    int x0 = (int)fmaxf(0, cx - rx), x1 = (int)fminf(LW - 1, cx + rx), y0 = (int)fmaxf(0, cy - ry), y1 = (int)fminf(LW - 1, cy + ry);
    for (int y = y0; y <= y1; y++) {
        float dy = (y + 0.5f - cy) / ry;
        for (int x = x0; x <= x1; x++) {
            float dx = (x + 0.5f - cx) / rx, t = sqrtf(dx * dx + dy * dy);
            if (t >= 1) continue;
            float al = (t < 0.55f ? 1 - 0.2f * t / 0.55f : 0.8f * (1 - (t - 0.55f) / 0.45f)) * a;
            int k = y * LW + x; float ia = 1 - al;
            G0[0][k] = (uint16_t)(c.r * al * 4096 + G0[0][k] * ia);
            G0[1][k] = (uint16_t)(c.g * al * 4096 + G0[1][k] * ia);
            G0[2][k] = (uint16_t)(c.b * al * 4096 + G0[2][k] * ia);
            G0[3][k] = (uint16_t)(al * 4096 + G0[3][k] * ia);
        }
    }
}
// 盒子模糊（横竖各一遍），连做 n 次接近高斯
static void box1(const uint16_t *src, uint16_t *dst, int r, int horiz)
{
    int d = 2 * r + 1;
    for (int l = 0; l < LW; l++) {
        int acc = 0;
        for (int k = -r; k <= r; k++) { int q = k < 0 ? 0 : (k >= LW ? LW - 1 : k); acc += horiz ? src[l * LW + q] : src[q * LW + l]; }
        for (int i = 0; i < LW; i++) {
            if (horiz) dst[l * LW + i] = acc / d; else dst[i * LW + l] = acc / d;
            int qa = i + r + 1, qr = i - r;
            qa = qa >= LW ? LW - 1 : qa; qr = qr < 0 ? 0 : qr;
            acc += horiz ? src[l * LW + qa] - src[l * LW + qr] : src[qa * LW + l] - src[qr * LW + l];
        }
    }
}
static void blur(uint16_t **src, uint16_t **dst, int r, int n)
{
    for (int c = 0; c < 4; c++) {
        memcpy(dst[c], src[c], LN * 2);
        for (int k = 0; k < n; k++) { box1(dst[c], TMP, r, 1); box1(TMP, dst[c], r, 0); }
    }
}

static int dark = 0;   // 默认浅灰底（主人 11/17 选的）
static inline uint16_t rgb565(int r, int g, int b)
{
    r = r > 255 ? 255 : (r < 0 ? 0 : r); g = g > 255 ? 255 : (g < 0 ? 0 : g); b = b > 255 ? 255 : (b < 0 ? 0 : b);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
// 小图模糊两遍 → 合成 → 放大铺满全屏，同时画上底色
static void glow_build(void)
{
    blur(G0, GA, 3, 3);   // 大光晕（网页 blur 26px）
    blur(G0, GB, 1, 2);   // 小光晕（网页 blur 7px）
    const int ka = 3891, kb = 2867;   // 0.95、0.7（×4096）
    for (int k = 0; k < LN; k++) {
        if (dark) {
            for (int c = 0; c < 3; c++) CC[k * 4 + c] = (GA[c][k] * ka + GB[c][k] * kb) >> 12;
            CC[k * 4 + 3] = 0;
        } else {   // B' 叠在 A' 上（都是 src-over）
            int aa = (GA[3][k] * ka) >> 12, ba = (GB[3][k] * kb) >> 12;
            for (int c = 0; c < 3; c++) {
                int ac = (GA[c][k] * ka) >> 12, bc = (GB[c][k] * kb) >> 12;
                CC[k * 4 + c] = bc + ((ac * (4096 - ba)) >> 12);
            }
            CC[k * 4 + 3] = ba + ((aa * (4096 - ba)) >> 12);
        }
    }
}
// 把 90×90 的光晕放大铺满屏幕，同时上底色。光晕本来就很糊，按 2×2 一格算就够了
#define HW (W / 2)
static void glow_paint(uint16_t *out, int y0, int y1)   // y0..y1 是 HW 单位（半屏 = 180 行）
{
    static int ix[HW], wx[HW], init = 0;
    if (!init) {
        for (int i = 0; i < HW; i++) {
            float f = (i + 0.5f) * 2 / GS - 0.5f; if (f < 0) f = 0;
            int i0 = (int)f; if (i0 > LW - 2) i0 = LW - 2;
            ix[i] = i0; wx[i] = (int)((f - i0) * 256); if (wx[i] > 256) wx[i] = 256;
        }
        init = 1;
    }
    const int br = dark ? 4 : 207, bg = dark ? 4 : 207, bb = dark ? 6 : 209;
    int32_t row[LW * 4];
    for (int y = y0; y < y1; y++) {
        const int32_t *r0 = CC + ix[y] * LW * 4, *r1 = r0 + LW * 4; int w1 = wx[y], w0 = 256 - w1;
        for (int i = 0; i < LW * 4; i++) row[i] = (r0[i] * w0 + r1[i] * w1) >> 8;
        uint32_t *o0 = (uint32_t *)(out + (2 * y) * W), *o1 = (uint32_t *)(out + (2 * y + 1) * W);
        for (int x = 0; x < HW; x++) {
            const int32_t *a = row + ix[x] * 4, *b = a + 4; int u1 = wx[x], u0 = 256 - u1;
            int cr = (a[0] * u0 + b[0] * u1) >> 8, cg = (a[1] * u0 + b[1] * u1) >> 8, cb = (a[2] * u0 + b[2] * u1) >> 8;
            int r, g, bl;
            if (dark) { r = br + (cr * 255 >> 12); g = bg + (cg * 255 >> 12); bl = bb + (cb * 255 >> 12); }
            else {
                int ca = (a[3] * u0 + b[3] * u1) >> 8, ia = 4096 - ca;
                r = (cr * 255 + br * ia) >> 12; g = (cg * 255 + bg * ia) >> 12; bl = (cb * 255 + bb * ia) >> 12;
            }
            uint32_t p = rgb565(r, g, bl); p |= p << 16;
            o0[x] = p; o1[x] = p;
        }
    }
}

// ---------------- 线和点（直接画在屏幕上） ----------------
static uint16_t *cur;
// 两个核各画半屏：每个核只往自己那一半写（上半 / 下半）
#ifndef MYCORE
#include "esp_cpu.h"
#define MYCORE() esp_cpu_get_core_id()
#endif
static int CLIP_LO[2] = {0, 0}, CLIP_HI[2] = {W, W};
static inline void plot(int x, int y, Col c, float a)
{
    int cid = MYCORE();
    if ((unsigned)x >= W || y < CLIP_LO[cid] || y >= CLIP_HI[cid] || a <= 0.004f) return;
    if (a > 1) a = 1;
    uint16_t p = cur[y * W + x]; int ia = (int)(a * 256);
    int pr = (p >> 8) & 0xF8, pg = (p >> 3) & 0xFC, pb = (p << 3) & 0xF8;
    int cr = (int)(c.r * 255), cg = (int)(c.g * 255), cb = (int)(c.b * 255);
    pr += ((cr - pr) * ia) >> 8; pg += ((cg - pg) * ia) >> 8; pb += ((cb - pb) * ia) >> 8;
    cur[y * W + x] = (uint16_t)(((pr >> 3) << 11) | ((pg >> 2) << 5) | (pb >> 3));
}
static inline float fpart(float x) { return x - floorf(x); }
// 吴小林抗锯齿线
static void line1(float x0, float y0, float x1, float y1, Col c, float a)
{
    int steep = fabsf(y1 - y0) > fabsf(x1 - x0);
    float t;
    if (steep) { t = x0; x0 = y0; y0 = t; t = x1; x1 = y1; y1 = t; }
    if (x0 > x1) { t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
    float dx = x1 - x0, dy = y1 - y0, gr = dx < 0.001f ? 1 : dy / dx;
    int xs = (int)roundf(x0), xe = (int)roundf(x1);
    if (xe == xs) xe = xs + 1;   // 很短的一小段也至少画一个点（不然转到某些角度线会断掉）
    float y = y0 + gr * (xs - x0);
    for (int x = xs; x < xe; x++) {   // 不画最后一个点：小线段首尾相接时不会重复叠出「虚线」
        int yi = (int)floorf(y); float f = y - yi;
        if (steep) { plot(yi, x, c, a * (1 - f)); plot(yi + 1, x, c, a * f); }
        else { plot(x, yi, c, a * (1 - f)); plot(x, yi + 1, c, a * f); }
        y += gr;
    }
}
static void line(float x0, float y0, float x1, float y1, Col c, float a, float w)
{
    if (w <= 1.6f) { line1(x0, y0, x1, y1, c, a); return; }
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy); if (l < 0.01f) l = 0.01f;
    float nx = -dy / l, ny = dx / l, h = (w - 1) / 2;
    line1(x0, y0, x1, y1, c, a);
    line1(x0 + nx * h, y0 + ny * h, x1 + nx * h, y1 + ny * h, c, a * 0.7f);
    line1(x0 - nx * h, y0 - ny * h, x1 - nx * h, y1 - ny * h, c, a * 0.7f);
}
static void fill_ellipse(float cx, float cy, float rx, float ry, Col c, float a)
{
    for (int y = (int)(cy - ry); y <= (int)(cy + ry) + 1; y++) for (int x = (int)(cx - rx); x <= (int)(cx + rx) + 1; x++) {
        float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry, d = dx * dx + dy * dy;
        if (d < 1) plot(x, y, c, a * fminf(1, (1 - d) * 3));
    }
}
static void soft_ellipse(float cx, float cy, float rx, float ry, Col c, float a)   // 边缘慢慢变淡的椭圆（高光用）
{
    for (int y = (int)(cy - ry); y <= (int)(cy + ry) + 1; y++) for (int x = (int)(cx - rx); x <= (int)(cx + rx) + 1; x++) {
        float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry, d = dx * dx + dy * dy;
        if (d < 1) { float k = 1 - d; plot(x, y, c, a * k * k * (3 - 2 * k)); }   // 平滑过渡，边缘不起棱
    }
}
static void haze_ellipse(float cx, float cy, float rx, float ry, Col c, float a)   // 像雾一样的光：中间也不平，一路慢慢淡
{
    for (int y = (int)(cy - ry); y <= (int)(cy + ry) + 1; y++) for (int x = (int)(cx - rx); x <= (int)(cx + rx) + 1; x++) {
        float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry, d = dx * dx + dy * dy;
        if (d < 1) { float k = 1 - d; plot(x, y, c, a * k * k * k); }
    }
}
static void fill_poly(float (*p)[2], int n, Col c, float a)
{
    float ymin = 1e9, ymax = -1e9;
    for (int i = 0; i < n; i++) { ymin = fminf(ymin, p[i][1]); ymax = fmaxf(ymax, p[i][1]); }
    for (int y = (int)ymin; y <= (int)ymax; y++) {
        float yc = y + 0.5f, xs[80]; int nx = 0;
        for (int i = 0; i < n - 1 && nx < 80; i++) {
            float ay = p[i][1], by = p[i + 1][1];
            if ((ay <= yc && by > yc) || (by <= yc && ay > yc)) xs[nx++] = p[i][0] + (yc - ay) / (by - ay) * (p[i + 1][0] - p[i][0]);
        }
        for (int i = 1; i < nx; i++) { float v = xs[i]; int j = i - 1; while (j >= 0 && xs[j] > v) { xs[j + 1] = xs[j]; j--; } xs[j + 1] = v; }
        for (int i = 0; i + 1 < nx; i += 2) for (int x = (int)roundf(xs[i]); x < (int)roundf(xs[i + 1]); x++) plot(x, y, c, a);
    }
}

// ---------------- 一帧 ----------------
static int64_t t_lines;
static void draw_prep(float t)   // 只在一个核上做：算光晕
{
    Proj P[NB];
    for (int i = 0; i < NB; i++) P[i] = make_proj(i, t);
    const float RS = dark ? 0.86f : 1;
    float o[3];

    // 1. 光（隔一帧才重算）
    if (frame_no % glow_every == 0) {
    glow_clear();
    if (!dark) {   // 浅灰底：糖落在桌上的淡影
        Col sh = hex(0x5A5A64);
        for (int k = 0; k < NB; k++) { int i = ORDER[k]; if (S[i].m > 0.9f) continue;
            for (int q = 0; q < 2; q++) { proj(&P[i], 0, q ? 0.5f : -0.2f, -THICK, o);
                glow_blob(o[0], o[1], 0.6f * K * o[2] * (1 + S[i].s * 0.45f), 0.5f * K * o[2], sh, 0.22f * (1 - S[i].m)); } }
    }
    for (int k = 0; k < NB; k++) {
        int i = ORDER[k]; St *s = &S[i]; float bearA = 1 - s->m, sx = fminf(P[i].sx, 1.5f);
        // 光填满整只熊：身体、头 + 耳朵、手、脚（线稿版外形更完整，主人 11/17）
        const float bl[10][5] = {{0, -0.15f, 0.1f, 0.44f, 0}, {0, 0.52f, 0.1f, 0.38f, 0},
                                 {0.28f, 0.82f, 0, 0.13f, 0}, {-0.28f, 0.82f, 0, 0.13f, 0}, {0.43f, 0.05f, 0, 0.17f, 0}, {-0.43f, 0.05f, 0, 0.17f, 0},
                                 {0.22f, -0.6f, 0, 0.19f, 0}, {-0.22f, -0.6f, 0, 0.19f, 0},
                                 {-0.1f, 0, 0.2f, 0.22f, 1}, {0.08f, 0.6f, 0.2f, 0.16f, 1}};
        if (bearA > 0.02f) for (int q = 0; q < 10; q++) {
            proj(&P[i], bl[q][0], bl[q][1], bl[q][2], o);
            float R = bl[q][3] * RS * K * o[2] * 1.2f * sx;
            glow_blob(o[0], o[1], R, R, bl[q][4] ? B[i].light : B[i].deep, bearA);
        }
        if (s->m > 0.02f) {
            ground(i, yaw_of(i, t), 0, 0, 0, o);
            float r1 = 1.05f * RS * K * o[2] * (0.4f + 0.6f * s->m), r2 = 0.5f * RS * K * o[2] * s->m;
            glow_blob(o[0], o[1], r1, r1 * CT * 1.1f, B[i].deep, s->m * 0.75f);
            glow_blob(o[0], o[1], r2, r2 * CT * 1.1f, B[i].light, s->m * 0.9f);
        }
    }
    }
    if (frame_no++ % glow_every == 0) { glow_build(); esp_cache_msync(CC, (LN * 4 * 4 + 127) & ~127, ESP_CACHE_MSYNC_FLAG_DIR_C2M); }   // 光晕写回内存，另一个核才看得到最新的
    (void)RS; (void)o;
}

static void draw_part(uint16_t *out, float t, int half)   // 两个核各画半屏：铺光晕 + 画线
{
    Proj P[NB];
    for (int i = 0; i < NB; i++) P[i] = make_proj(i, t);
    const float RS = dark ? 0.86f : 1;
    float o[3];
    (void)RS;
    int cid = MYCORE(); CLIP_LO[cid] = half * (W / 2); CLIP_HI[cid] = (half + 1) * (W / 2);
    int64_t t1 = esp_timer_get_time();
    glow_paint(out, half * (HW / 2), (half + 1) * (HW / 2));
    int64_t t2 = esp_timer_get_time();
    static int cnt; if (half == 0 && ++cnt % 30 == 1) ESP_LOGI(TAG, "光晕 %d 毫秒，线 %d 毫秒（半屏）", (int)((t2 - t1) / 1000), (int)(t_lines / 1000));

    // 2. 线
    cur = out;
    const Col gray = hex(0x34343C);
    for (int k = 0; k < NB; k++) {
        int i = ORDER[k]; St *s = &S[i]; Col lc = dark ? B[i].light : gray;
        if (s->m > 0.02f) {
            float yaw = yaw_of(i, t), e = s->m, a0[3], a1[3];
            for (int r = 0; r < 3; r++) {   // 晃动的水边
                float R = (0.62f + r * 0.17f) * (0.35f + 0.65f * e), al = e * (dark ? 0.75f - r * 0.18f : 0.7f - r * 0.17f);
                for (int q = 0; q <= 64; q++) {
                    float th = q / 64.f * 2 * PI_F, wob = 1 + 0.07f * sinf(3 * th + t * 1.6f + r + i) + 0.04f * sinf(5 * th - t * 1.1f);
                    ground(i, yaw, 0, cosf(th) * R * wob * 0.85f, sinf(th) * R * wob * 1.1f, a1);
                    if (q) line(a0[0], a0[1], a1[0], a1[1], lc, al, 1.15f);
                    memcpy(a0, a1, 12);
                }
            }
            for (int r = 0; r < s->nrip; r++) {   // 往外的波纹
                float kk = (t - s->rip[r]) / 2.2f; if (kk < 0 || kk > 1) continue;
                float R = 0.15f + kk * 0.9f;
                for (int q = 0; q <= 48; q++) {
                    float th = q / 48.f * 2 * PI_F; ground(i, yaw, 0, cosf(th) * R * 0.85f, sinf(th) * R * 1.1f, a1);
                    if (q) line(a0[0], a0[1], a1[0], a1[1], lc, e * (1 - kk) * 0.8f, 1.15f);
                    memcpy(a0, a1, 12);
                }
            }
            float grow = fmaxf(0, (e - 0.35f) / 0.65f);   // 水里浮出的水果
            if (grow > 0) {
                Fruit *f = &FR[i]; float sc = 1.3f * grow * (1 + 0.03f * sinf(t * 2.2f + i)), fy = sinf(t * 0.7f + i) * 0.1f - 0.15f;
                float pts[70][2];
                for (int l = 0; l < f->nl; l++) {
                    Poly *p = &f->L[l];
                    for (int q = 0; q < p->n; q++) { ground(i, fy, 0.02f, p->p[q][0] * sc, p->p[q][1] * sc, a1); pts[q][0] = a1[0]; pts[q][1] = a1[1]; }
                    if (l == 0) fill_poly(pts, p->n, B[i].deep, grow * (dark ? 0.25f : 0.53f));
                    for (int q = 1; q < p->n; q++) line(pts[q - 1][0], pts[q - 1][1], pts[q][0], pts[q][1], dark ? B[i].light : B[i].ink, grow, 2.2f);
                }
                for (int d = 0; d < f->nd; d++) {
                    ground(i, fy, 0.02f, f->dots[d][0] * sc, f->dots[d][1] * sc, a1);
                    fill_ellipse(a1[0], a1[1], 2.2f * a1[2], 1.7f * a1[2], dark ? B[i].light : B[i].ink, grow);
                }
            }
        }
        int64_t tl0 = esp_timer_get_time();
        float bearA = powf(1 - s->m, 1.5f);   // 小熊线稿，化水时慢慢淡掉
        if (bearA > 0.02f) {
            float a[3], b[3];
            if (outline == 2) {
                float w = dark ? 0.85f : 0.78f;
                // 高光：每个鼓起来的地方，在它自己身上朝屏幕左上的那一侧放一片柔光 + 一个亮点（大鼓包大、小鼓包小）
                for (int q = 0; q < 10; q++) {
                    const float *e = BUMP[q];
                    float c0[3], cx1[3], cy1[3];
                    proj(&P[i], e[0], e[1], surf_h(e[0], e[1]), c0);
                    proj(&P[i], e[0] + 0.01f, e[1], surf_h(e[0], e[1]), cx1);
                    proj(&P[i], e[0], e[1] + 0.01f, surf_h(e[0], e[1]), cy1);
                    // 屏幕上「左上」对应小熊身上哪个方向
                    float j00 = cx1[0] - c0[0], j10 = cx1[1] - c0[1], j01 = cy1[0] - c0[0], j11 = cy1[1] - c0[1];
                    float det = j00 * j11 - j01 * j10; if (fabsf(det) < 1e-6f) continue;
                    float vx = (j11 * -1 - j01 * -1) / det, vy = (-j10 * -1 + j00 * -1) / det;
                    float nx = vx / e[2], ny = vy / e[3], nn = sqrtf(nx * nx + ny * ny); nx /= nn; ny /= nn;
                    float hx = e[0] + nx * e[2] * 0.42f, hy = e[1] + ny * e[3] * 0.42f;
                    proj(&P[i], hx, hy, surf_h(hx, hy), a);
                    float R = sqrtf(e[2] * e[3]) * K * a[2] * fminf(P[i].sx, 1.5f);
                    if (q != 9) soft_ellipse(a[0], a[1], R * 0.5f, R * 0.4f, hex(0xFFFFFF), bearA * (dark ? 0.2f : 0.3f));
                    float dr = R * 0.14f;
                    if (q == 1) haze_ellipse(a[0], a[1], dr * 8.5f, dr * 6.8f, hex(0xFFFFFF), bearA * 0.24f);        // 肚子：更大、更淡（主人 11/17 第 7 稿）
                    else if (q == 0) haze_ellipse(a[0], a[1], dr * 4.2f, dr * 3.4f, hex(0xFFFFFF), bearA * 0.26f);   // 脸：也改成柔光   // 肚子：大而柔，不要像个白点（主人 11/17）
                    else if (dr >= 1.2f) haze_ellipse(a[0], a[1], dr * 2.6f, dr * 2.1f, hex(0xFFFFFF), bearA * 0.26f);   // 手脚耳鼻：和肚子、脸一样亮（主人 11/17）
                }
                for (int q = 0; q < N_OUT; q++) {   // 上表面外圈：小熊的外形（当成压出来的厚片）
                    const float *sg = SEG + q * 6;
                    proj(&P[i], sg[0], sg[1], 0.2f, a); proj(&P[i], sg[3], sg[4], 0.2f, b);
                    line(a[0], a[1], b[0], b[1], lc, bearA * w, 1.6f);
                }
                for (int q = 0; q < N_OUT; q++) {   // 下表面外圈：同一个外形放低一点，只画没被挡住的 = 侧面的厚度
                    const float *sg = SEG + q * 6;
                    if (hidden_bottom(&P[i], (sg[0] + sg[3]) / 2, (sg[1] + sg[4]) / 2, ZB, 0.2f)) continue;
                    proj(&P[i], sg[0], sg[1], ZB, a); proj(&P[i], sg[3], sg[4], ZB, b);
                    line(a[0], a[1], b[0], b[1], lc, bearA * w, 1.6f);
                }
                {   // 竖着的连接线：上下两圈在侧面拐弯的地方连起来，才看得出是一块有厚度的软糖
                    float pt[3], pb[3], prev_c = 0; int have = 0;
                    for (int k = 0; k < NLOOP; k += 2) {
                        int k0 = (k - 2 + NLOOP) % NLOOP, k1 = (k + 2) % NLOOP;
                        float t0[3], t1[3];
                        proj(&P[i], LOOP[k0 * 2], LOOP[k0 * 2 + 1], 0.2f, t0); proj(&P[i], LOOP[k1 * 2], LOOP[k1 * 2 + 1], 0.2f, t1);
                        proj(&P[i], LOOP[k * 2], LOOP[k * 2 + 1], 0.2f, pt); proj(&P[i], LOOP[k * 2], LOOP[k * 2 + 1], ZB, pb);
                        float dx = pb[0] - pt[0], dy = pb[1] - pt[1], tx = t1[0] - t0[0], ty = t1[1] - t0[1];
                        float c = tx * dy - ty * dx;
                        if (have && (c > 0) != (prev_c > 0) && !hidden_bottom(&P[i], LOOP[k * 2], LOOP[k * 2 + 1], -0.02f, 0.2f))
                            line(pt[0], pt[1], pb[0], pb[1], lc, bearA * w, 1.6f);
                        prev_c = c; have = 1;
                    }
                }
                for (int f = 0; f < NF; f++) {   // 五官、手脚
                    Poly *pl = &FEAT[f];
                    for (int q = 1; q < pl->n; q++) {
                        proj(&P[i], pl->p[q - 1][0], pl->p[q - 1][1], surf_h(pl->p[q - 1][0], pl->p[q - 1][1]), a); proj(&P[i], pl->p[q][0], pl->p[q][1], surf_h(pl->p[q][0], pl->p[q][1]), b);
                        line(a[0], a[1], b[0], b[1], lc, bearA * w * 0.85f, 1.3f);
                    }
                }
            }
            int n = outline == 2 ? 0 : outline ? N_TOP : NSEG;
            for (int q = (outline ? 0 : N_BOT); q < n; q++) {
                const float *sg = SEG + q * 6;
                proj(&P[i], sg[0], sg[1], sg[2], a); proj(&P[i], sg[3], sg[4], sg[5], b);
                if (outline) {
                    if (q < N_OUT) line(a[0], a[1], b[0], b[1], lc, bearA * (dark ? 0.9f : 0.8f), 2.0f);   // 外轮廓：粗一点、清楚
                    else line1(a[0], a[1], b[0], b[1], lc, bearA * 0.3f);                                 // 上表面：淡淡一圈
                } else if (dark) line1(a[0], a[1], b[0], b[1], lc, bearA * 0.85f);
                else line1(a[0], a[1], b[0], b[1], lc, bearA * 0.68f);
            }
        }
        if (k == 0) t_lines = 0;
        t_lines += esp_timer_get_time() - tl0;
    }
}
static void draw_frame(uint16_t *out, float t)   // 一个核依次画两半（电脑上预览用）
{
    draw_prep(t); draw_part(out, t, 0); draw_part(out, t, 1);
    int cid = MYCORE(); CLIP_LO[cid] = 0; CLIP_HI[cid] = W;
}

// ---------------- 按 / 松 ----------------
static int active = -1, down = 0;
static float T = 0;
static void add_rip(St *s, float t0) { if (s->nrip < 8) s->rip[s->nrip++] = t0; }
static int pick(float px, float py)
{
    int best = 4; float bd = 1e9, o[3];
    for (int i = 0; i < NB; i++) { to_screen(B[i].x, 0, B[i].z, o); float d = hypotf(px - o[0], py - o[1]) / o[2]; if (d < bd) { bd = d; best = i; } }
    return best;
}
static void press(int i)
{
    down = 1; active = i; St *o = &S[i]; o->held = 0;
    if (o->phase) { o->pt = 0; add_rip(o, T); return; }
    for (int j = 0; j < NB; j++) if (j != i) S[j].wv += (j % 2 ? 1 : -1) * 0.8f;
}
static void release(void)
{
    if (!down) return;
    down = 0;
    St *o = &S[active];
    if (o->phase) { o->pt = 0; return; }
    o->wv += 1.4f;
    for (int j = 0; j < NB; j++) if (j != active) S[j].v -= 1.2f * o->s;
}
static void step1(float rdt, float dt);
static void step(float rdt)
{
    if (rdt > 0.25f) rdt = 0.25f;
    int n = (int)ceilf(rdt / 0.012f); if (n < 1) n = 1;
    for (int k = 0; k < n; k++) step1(rdt / n, rdt / n);
}
static void step1(float rdt, float dt)
{
    T += dt;
    for (int i = 0; i < NB; i++) {
        St *o = &S[i]; int held = down && i == active;
        if (held && !o->phase) {
            o->held += rdt; float target = fminf(0.6f, 0.25f + o->held * 0.5f);
            o->s += (target - o->s) * fminf(1, dt * 10); o->v = 0;
            if (o->held > 0.45f) { o->phase = 1; o->pt = 0; add_rip(o, T + 0.25f); }
        } else { o->v += (-260 * o->s - 9 * o->v) * dt; o->s += o->v * dt; }
        if (o->phase) {
            if (!held) o->pt += rdt;
            if (o->pt > 3.2f) { o->phase = 0; o->s = -0.25f; o->v = 0; }
        }
        float mt = o->phase ? 1 : 0; o->m += (mt - o->m) * fminf(1, dt * (o->phase ? 3.2f : 4.5f));
        o->wv += (-90 * o->wob - 6 * o->wv) * dt; o->wob += o->wv * dt;
        int n = 0; for (int r = 0; r < o->nrip; r++) if (T - o->rip[r] < 2.2f) o->rip[n++] = o->rip[r]; o->nrip = n;
    }
}

static SemaphoreHandle_t job_go, job_done;
static int dual = DUAL;   // 1 = 两个核一起画
static uint16_t *volatile job_out; static volatile float job_t;
static void flush_half(uint16_t *out, int half)   // 把这个核画好的半屏从缓存写回内存，屏幕才读得到
{
    esp_cache_msync(out + half * (W / 2) * W, (W / 2) * W * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
}
static void worker(void *arg)   // 第二个核：画下半屏
{
    while (1) { xSemaphoreTake(job_go, portMAX_DELAY);
        esp_cache_msync(CC, (LN * 4 * 4 + 127) & ~127, ESP_CACHE_MSYNC_FLAG_DIR_M2C);   // 丢掉自己缓存里旧的光晕
        draw_part(job_out, job_t, 1); flush_half(job_out, 1); xSemaphoreGive(job_done); }
}

void app_main(void)
{
    CT = cosf(TILT); ST_ = sinf(TILT);
    B[0] = (Bear){-1.2f, 1.3f, 0.45f, hex(0xFF3355), hex(0xFF9AAE), hex(0xC8102E)};   // 红 → 草莓
    B[1] = (Bear){1.15f, 1.35f, -2.7f, hex(0xA98BFF), hex(0xE6DCFF), hex(0x5B3FC4)};       // 透明淡紫 → 葡萄
    B[2] = (Bear){-1.65f, -0.85f, -0.3f, hex(0xFF8A1F), hex(0xFFCF9A), hex(0xC25A00)};   // 橙 → 橙子
    B[3] = (Bear){1.65f, -0.65f, 2.3f, hex(0x7EE04A), hex(0xD9F9B8), hex(0x2E8A12)};     // 绿 → 青苹果
    B[4] = (Bear){0.0f, -0.1f, 1.2f, hex(0xFFC928), hex(0xFFF1A6), hex(0x9A7000)};       // 黄 → 柠檬

    for (int c = 0; c < 4; c++) {
        // 小图放在芯片内部的快内存里（外部内存按列读很慢，上一版光晕要 257 毫秒）
        G0[c] = heap_caps_malloc(LN * 2, MALLOC_CAP_INTERNAL); GA[c] = heap_caps_malloc(LN * 2, MALLOC_CAP_INTERNAL); GB[c] = heap_caps_malloc(LN * 2, MALLOC_CAP_INTERNAL);
    }
    TMP = heap_caps_malloc(LN * 2, MALLOC_CAP_INTERNAL);
    CC = heap_caps_aligned_alloc(128, (LN * 4 * 4 + 127) & ~127, MALLOC_CAP_SPIRAM);   // 这个按顺序读，放外部内存就行（放内部会不够，上一版因此开机就崩）
    ESP_LOGI(TAG, "内存：G0 %p CC %p", G0[0], CC);
    for (int c = 0; c < 4; c++) if (!G0[c] || !GA[c] || !GB[c]) { ESP_LOGE(TAG, "内部内存不够，光晕改用外部内存"); G0[c] = G0[c] ? G0[c] : heap_caps_malloc(LN * 2, MALLOC_CAP_SPIRAM); GA[c] = GA[c] ? GA[c] : heap_caps_malloc(LN * 2, MALLOC_CAP_SPIRAM); GB[c] = GB[c] ? GB[c] : heap_caps_malloc(LN * 2, MALLOC_CAP_SPIRAM); }
    if (!TMP) TMP = heap_caps_malloc(LN * 2, MALLOC_CAP_SPIRAM);
    build_mesh();
    build_feat();
    build_loop();
    build_fruits();
    display_init();
    touch_init();

    if (!fb[0] || !fb[1]) { ESP_LOGE(TAG, "没拿到屏幕的帧缓冲，停在这里"); while (1) vTaskDelay(1000); }
    job_go = xSemaphoreCreateBinary(); job_done = xSemaphoreCreateBinary();
    ESP_LOGI(TAG, "画图：%s", dual ? "两个核" : "一个核");
    if (dual) xTaskCreatePinnedToCore(worker, "draw1", 16384, NULL, uxTaskPriorityGet(NULL), NULL, 1);
    int back = 0, frames = 0; int64_t last = esp_timer_get_time(), fps_t = last;
    while (1) {
        int64_t now = esp_timer_get_time(); float rdt = (now - last) / 1e6f; last = now;
        int tx = 0, ty = 0; bool td = touch_read(&tx, &ty);
        if (td && !down) {
            ESP_LOGI(TAG, "按下 x=%d y=%d", tx, ty);
            if (tx < 110 && ty < 110) { dark ^= 1; down = 1; active = -1; }   // 左上角：换底色
            else if (tx > 610 && ty < 110) { outline = (outline + 1) % 3; down = 1; active = -1; dark = dark; }   // 右上角：换线的画法
            else press(pick(tx, ty));
        } else if (!td && down) { if (active >= 0) release(); else down = 0; }
        step(rdt);
        static int last_dark = -1, still = 0;
        int busy = 1;   // 小熊一直在轻轻晃，所以一直重画
        (void)last_dark;
        for (int i = 0; i < NB && !busy; i++) {
            St *o = &S[i];
            if (fabsf(o->s) > 0.002f || fabsf(o->v) > 0.01f || fabsf(o->wob) > 0.002f || fabsf(o->wv) > 0.01f || o->phase || o->m > 0.002f || o->nrip) busy = 1;
        }
        still = busy ? 0 : still + 1;
        last_dark = dark;
        if (still > 2) { vTaskDelay(pdMS_TO_TICKS(16)); continue; }   // 画面不变：不重画
        draw_prep(T);
        job_out = fb[back]; job_t = T;
        if (dual) xSemaphoreGive(job_go);
        else { draw_part(fb[back], T, 0); draw_part(fb[back], T, 1); int c = MYCORE(); CLIP_LO[c] = 0; CLIP_HI[c] = W; }
        if (dual) { draw_part(fb[back], T, 0); flush_half(fb[back], 0); xSemaphoreTake(job_done, portMAX_DELAY); }
        esp_err_t de = esp_lcd_panel_draw_bitmap(panel, 0, 0, W, W, fb[back]);
        static int de_logged; if (de != ESP_OK && de_logged++ < 3) ESP_LOGE(TAG, "送屏失败 %s", esp_err_to_name(de));
        xSemaphoreTake(frame_done, pdMS_TO_TICKS(100));
        xSemaphoreTake(fb_switched, 0);                       // 丢掉之前的旧信号
        xSemaphoreTake(fb_switched, pdMS_TO_TICKS(40));       // 等屏幕真的换到新画面，再去画另一块
        back ^= 1; frames++;
        if (now - fps_t > 3000000) { ESP_LOGI(TAG, "%.1f 帧/秒", frames * 1e6f / (now - fps_t)); frames = 0; fps_t = now; }
    }
}
