#include "wifi_board.h"
#include "cores3_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "config.h"
#include "power_save_timer.h"
#include "i2c_device.h"
#include "axp2101.h"
#include "mcp_server.h"
#include "settings.h"
#include <algorithm>
#include <cerrno>
#include <new>

#include <esp_log.h>
#include <esp_heap_caps.h>
#include <driver/i2c_master.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_ili9341.h>
#include <esp_timer.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "esp_sntp.h"
#include "esp_video.h"
#include "lvgl.h"
#include "SCSCL.h"
#include "task_monitor_panel.h"
#include "task_monitor_policy.h"
#include "task_monitor_events.h"
#include "task_link.h"
// Task panel protocol level announced to the Mac: 2 = SC2 frames, Q stage, signed Wi-Fi.
#define TASK_PANEL_PROTO "2.2.15"  // 2.2.13: Q stage; 2.2.15: SN1 care nudges.
#include "touch_guard.h"
#include "care_nudge.h"
#include "cute_face.h"
#include "audio/wake_words/wake_gate.h"
#include "web_config.h"
#include "web_admin.h"
#include <esp_app_desc.h>
#include <wifi_manager.h>
#include "assets/lang_config.h"
#include <lwip/sockets.h>
#include <esp_netif.h>
#include <freertos/queue.h>
#include "volume_swipe.h"
#include "volume_overlay.h"
#include <mutex>
#include <driver/usb_serial_jtag.h>
#include "i2c_bus.h"
#include "bmi270_api.h"
#include "bmi2.h"

// BMI270 SDK 在 .a 里有这些 public 符号但头文件未暴露——自己声明用来绕过 bmi270_sensor_create 硬编码 0x68 的限制
extern "C" {
    int8_t bmi270_init(struct bmi2_dev *dev);
    extern const uint8_t bmi270_config_file[];
}

// BMI270 自定义 I2C read/write（地址 0x69）
static int8_t Bmi270I2cRead(uint8_t reg_addr, uint8_t *data, uint32_t len, void *intf_ptr) {
    auto dev = (i2c_master_dev_handle_t)intf_ptr;
    return i2c_master_transmit_receive(dev, &reg_addr, 1, data, len, 200) == ESP_OK ? 0 : -1;
}

static int8_t Bmi270I2cWrite(uint8_t reg_addr, const uint8_t *data, uint32_t len, void *intf_ptr) {
    static uint8_t big_buf[8300];  // BMI270 config blob ~8KB
    if (len + 1 > sizeof(big_buf)) return -1;
    auto dev = (i2c_master_dev_handle_t)intf_ptr;
    big_buf[0] = reg_addr;
    memcpy(big_buf + 1, data, len);
    return i2c_master_transmit(dev, big_buf, len + 1, 500) == ESP_OK ? 0 : -1;
}

static void Bmi270DelayUs(uint32_t period_us, void *intf_ptr) {
    if (period_us < 1000) {
        esp_rom_delay_us(period_us);
    } else {
        vTaskDelay(pdMS_TO_TICKS((period_us + 999) / 1000));
    }
}

#define TAG "M5StackCoreS3Board"

class FaceTracker;

// Whether the local hour is in [from, to) (web_config::InQuiet rules). False until the
// clock is synced, so nothing time-based happens on a wrong clock.
static bool LocalHourIn(int from, int to) {
    time_t t = time(nullptr);
    struct tm tm_now;
    localtime_r(&t, &tm_now);
    if (tm_now.tm_year + 1900 < 2025) return false;
    return web_config::InQuiet(tm_now.tm_hour, from, to);
}

static bool SaveHoursNow() {
    auto& cfg = web_config::Shared();
    return LocalHourIn(cfg.Get(web_config::SaveFrom), cfg.Get(web_config::SaveTo));
}

class StackChanServo {
public:
    bool Begin() {
        if (!bus_.begin(UART_NUM_1, 1000000, 6, 7)) {
            ESP_LOGE("Servo", "SCS bus begin failed");
            return false;
        }
        ESP_LOGI("Servo", "SCS bus init OK on UART1 GPIO6/7 @1Mbps");
        MoveTo(0, 30, 1500);

        esp_timer_create_args_t args = {};
        args.callback = &StackChanServo::IdleScanCb;
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "servo_idle";
        args.skip_unhandled_events = true;
        esp_timer_create(&args, &idle_timer_);
        scan_running_ = true;
        ScheduleNextScan();
        return true;
    }

    void MoveTo(int yaw_deg, int pitch_deg, int time_ms) {
        if (yaw_deg < -45) yaw_deg = -45;
        if (yaw_deg > 45) yaw_deg = 45;
        if (pitch_deg < 5) pitch_deg = 5;
        if (pitch_deg > 60) pitch_deg = 60;
        int yaw_pos = 460 + yaw_deg * 16 / 5;
        int pitch_pos = 620 + pitch_deg * 16 / 5;
        bus_.WritePos(1, yaw_pos, time_ms, 0);
        bus_.WritePos(2, pitch_pos, time_ms, 0);
        last_move_ms_ = (uint32_t)(esp_timer_get_time() / 1000) + (uint32_t)time_ms;
    }

    // End time (ms since boot) of the latest commanded move.
    uint32_t LastMoveMs() const { return last_move_ms_.load(); }

    void PauseScan() {
        if (scan_running_ && idle_timer_) {
            esp_timer_stop(idle_timer_);
            scan_running_ = false;
        }
    }

    void ResumeScan() {
        if (!scan_running_ && idle_timer_) {
            scan_running_ = true;
            ScheduleNextScan();
        }
    }

    void Center() { MoveTo(0, 30, 600); }

    void SetFaceTracker(FaceTracker* ft) { tracker_ = ft; }

    void Nod();
    void Shake();
    void Tilt();

    bool IsAnimating() const { return anim_running_; }

private:
    // Idle glance: one random head move every N..2N s (N = 15 by default, web page "scan_sec").
    void ScheduleNextScan() {
        const int min_ms = web_config::Shared().Get(web_config::ScanSeconds) * 1000;
        uint64_t delay_us = (uint64_t)(min_ms + rand() % (min_ms + 1)) * 1000;
        esp_timer_stop(idle_timer_);
        esp_timer_start_once(idle_timer_, delay_us);
    }

    static void IdleScanCb(void* arg) {
        auto* self = static_cast<StackChanServo*>(arg);
        // A paused scan may still fire once if it raced with PauseScan(); ignore it.
        if (!self->scan_running_) return;
        if (web_config::Shared().Get(web_config::ScanOn) && !SaveHoursNow()) {
            int yaw = (rand() % 51) - 25;
            int pitch = 25 + (rand() % 11);
            self->MoveTo(yaw, pitch, 1500);
        }
        if (self->scan_running_) self->ScheduleNextScan();
    }

    SCSCL bus_;
    esp_timer_handle_t idle_timer_ = nullptr;
    FaceTracker* tracker_ = nullptr;
    volatile bool scan_running_ = false;
    volatile bool anim_running_ = false;
    std::atomic<uint32_t> last_move_ms_{0};
};

class FaceTracker {
    static constexpr int DS_W = 40;
    static constexpr int DS_H = 30;
public:
    void Start(EspVideo* camera, StackChanServo* servo) {
        camera_ = camera;
        servo_ = servo;
        if (!camera_ || !servo_) return;

        memset(prev_frame_, 0, sizeof(prev_frame_));
        paused_ = true;
        xTaskCreatePinnedToCore(TaskFunc, "face_track", 4096, this, 1, &task_, 1);
        ESP_LOGI("FaceTrack", "Started (paused until conversation)");
    }

    void Pause(bool resume_scan = true) {
        if (!paused_) {
            paused_ = true;
            tracking_ = false;
            if (resume_scan) servo_->ResumeScan();
            ESP_LOGI("FaceTrack", "Paused (scan=%d)", resume_scan);
        }
    }

    void Resume() {
        if (paused_) {
            paused_ = false;
            has_prev_ = false;
            servo_->PauseScan();
            ESP_LOGI("FaceTrack", "Resumed");
        }
    }

    bool IsPaused() const { return paused_; }
    // Called (from the tracker task) when someone moves in front of the camera while idle.
    void SetPresenceCallback(std::function<void()> fn) { on_presence_ = std::move(fn); }
    float GetYaw() const { return yaw_; }
    float GetPitch() const { return pitch_; }

private:
    static void TaskFunc(void* arg) {
        auto* self = static_cast<FaceTracker*>(arg);
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (!self->camera_->IsOk()) continue;
            if (self->paused_) {
                if (self->on_presence_ && ++self->presence_tick_ >= 10) {
                    self->presence_tick_ = 0;
                    self->CheckPresence();
                }
                continue;
            }
            self->presence_has_prev_ = false;
            self->Track();
        }
    }

    // Once a second while idle: frame difference on a 40x30 grid. Ignores the robot's own
    // head moves, whole-image light changes and single-frame noise.
    void CheckPresence() {
        const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if ((int32_t)(now - servo_->LastMoveMs()) < 3000) {
            presence_has_prev_ = false;
            presence_hits_ = 0;
            return;
        }
        uint8_t cur[DS_W * DS_H];
        bool ok = camera_->PeekFrame([&](const uint8_t* data, size_t len, uint16_t w, uint16_t h) {
            if (w == 0 || h == 0) return;
            int sx = w / DS_W, sy = h / DS_H;
            for (int dy = 0; dy < DS_H; dy++) {
                for (int dx = 0; dx < DS_W; dx++) {
                    size_t off = (size_t)(dy * sy * w + dx * sx) * 2;
                    cur[dy * DS_W + dx] = off < len ? data[off] : 0;
                }
            }
        });
        if (!ok) return;
        int changed = 0;
        if (presence_has_prev_) {
            for (int i = 0; i < DS_W * DS_H; i++)
                if (abs((int)cur[i] - (int)presence_prev_[i]) > 25) changed++;
        }
        memcpy(presence_prev_, cur, sizeof(presence_prev_));
        if (!presence_has_prev_) { presence_has_prev_ = true; return; }
        const int total = DS_W * DS_H;
        const bool motion = changed >= total * 2 / 100 && changed <= total / 2;
        presence_hits_ = motion ? presence_hits_ + 1 : 0;
        if (presence_hits_ >= 2) wake_gate::Shared().Mark(now);  // Lowers the wake threshold.
        if (presence_hits_ >= 2 && (int32_t)(now - last_presence_ms_) > 5000) {
            presence_hits_ = 0;
            last_presence_ms_ = now;
            on_presence_();
        }
    }

    void Track() {
        uint8_t cur_frame[DS_W * DS_H];
        int sum_x = 0, sum_y = 0, count = 0;

        bool ok = camera_->PeekFrame([&](const uint8_t* data, size_t len, uint16_t w, uint16_t h) {
            if (w == 0 || h == 0) return;
            int sx = w / DS_W;
            int sy = h / DS_H;
            for (int dy = 0; dy < DS_H; dy++) {
                for (int dx = 0; dx < DS_W; dx++) {
                    int src_offset = (dy * sy * w + dx * sx) * 2;
                    if ((size_t)src_offset >= len) { cur_frame[dy * DS_W + dx] = 0; continue; }
                    cur_frame[dy * DS_W + dx] = data[src_offset];
                }
            }

            if (!has_prev_) return;

            for (int dy = 3; dy < DS_H - 1; dy++) {
                for (int dx = 1; dx < DS_W - 1; dx++) {
                    int idx = dy * DS_W + dx;
                    uint8_t brightness = cur_frame[idx];
                    if (brightness > 200) continue;
                    int diff = abs((int)cur_frame[idx] - (int)prev_frame_[idx]);
                    if (diff > 20) {
                        sum_x += dx;
                        sum_y += dy;
                        count++;
                    }
                }
            }
        });

        memcpy(prev_frame_, cur_frame, sizeof(prev_frame_));
        if (!has_prev_) { has_prev_ = true; return; }
        if (!ok) return;

        int total_pixels = (DS_W - 2) * (DS_H - 4);
        if (count < 3 || count > total_pixels / 3) {
            no_move_count_++;
            if (no_move_count_ > 6 && tracking_) {
                tracking_ = false;
            }
            return;
        }

        no_move_count_ = 0;
        if (!tracking_) {
            servo_->PauseScan();
            tracking_ = true;
        }

        float cx = (float)sum_x / count;
        float cy = (float)sum_y / count;
        float target_x = (cx - DS_W / 2.0f) / (DS_W / 2.0f);
        float target_y = (cy - DS_H / 2.0f) / (DS_H / 2.0f);

        smooth_x_ = smooth_x_ * 0.3f + target_x * 0.7f;
        smooth_y_ = smooth_y_ * 0.3f + target_y * 0.7f;

        if (fabsf(smooth_x_) < 0.03f) smooth_x_ = 0;
        if (fabsf(smooth_y_) < 0.03f) smooth_y_ = 0;

        yaw_ -= smooth_x_ * 6.0f;
        pitch_ -= smooth_y_ * 4.0f;
        if (yaw_ < -45) yaw_ = -45;
        if (yaw_ > 45) yaw_ = 45;
        if (pitch_ < 5) pitch_ = 5;
        if (pitch_ > 60) pitch_ = 60;

        servo_->MoveTo((int)yaw_, (int)pitch_, 150);
    }

    EspVideo* camera_ = nullptr;
    StackChanServo* servo_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool paused_ = false;
    bool tracking_ = false;
    bool has_prev_ = false;
    int no_move_count_ = 0;
    float yaw_ = 0.0f;
    float pitch_ = 30.0f;
    float smooth_x_ = 0.0f;
    float smooth_y_ = 0.0f;
    uint8_t prev_frame_[DS_W * DS_H];
    std::function<void()> on_presence_;
    uint8_t presence_prev_[DS_W * DS_H] = {};
    bool presence_has_prev_ = false;
    int presence_tick_ = 0, presence_hits_ = 0;
    uint32_t last_presence_ms_ = 0;
};

struct ServoAnimCtx {
    StackChanServo* servo;
    int base_yaw;
    int base_pitch;
    bool tracking = false;  // Face tracking was on before the animation.
};

void StackChanServo::Nod() {
    if (anim_running_) return;
    anim_running_ = true;
    auto* ctx = new ServoAnimCtx{this,
        tracker_ ? (int)tracker_->GetYaw() : 0,
        tracker_ ? (int)tracker_->GetPitch() : 30,
        tracker_ && !tracker_->IsPaused()};
    if (tracker_) tracker_->Pause(false);
    xTaskCreatePinnedToCore([](void* arg) {
        auto* c = static_cast<ServoAnimCtx*>(arg);
        auto* s = c->servo;
        int y = c->base_yaw, p = c->base_pitch;
        s->MoveTo(y, p - 10, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y, p + 5, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y, p - 8, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y, p, 300);
        vTaskDelay(pdMS_TO_TICKS(300));
        s->anim_running_ = false;
        if (s->tracker_ && c->tracking) s->tracker_->Resume();
        delete c;
        vTaskDelete(nullptr);
    }, "nod", 2048, ctx, 2, nullptr, 1);
}

void StackChanServo::Shake() {
    if (anim_running_) return;
    anim_running_ = true;
    auto* ctx = new ServoAnimCtx{this,
        tracker_ ? (int)tracker_->GetYaw() : 0,
        tracker_ ? (int)tracker_->GetPitch() : 30,
        tracker_ && !tracker_->IsPaused()};
    if (tracker_) tracker_->Pause(false);
    xTaskCreatePinnedToCore([](void* arg) {
        auto* c = static_cast<ServoAnimCtx*>(arg);
        auto* s = c->servo;
        int y = c->base_yaw, p = c->base_pitch;
        s->MoveTo(y - 15, p, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y + 15, p, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y - 10, p, 200);
        vTaskDelay(pdMS_TO_TICKS(250));
        s->MoveTo(y, p, 300);
        vTaskDelay(pdMS_TO_TICKS(300));
        s->anim_running_ = false;
        if (s->tracker_ && c->tracking) s->tracker_->Resume();
        delete c;
        vTaskDelete(nullptr);
    }, "shake", 2048, ctx, 2, nullptr, 1);
}

void StackChanServo::Tilt() {
    if (anim_running_) return;
    anim_running_ = true;
    auto* ctx = new ServoAnimCtx{this,
        tracker_ ? (int)tracker_->GetYaw() : 0,
        tracker_ ? (int)tracker_->GetPitch() : 30,
        tracker_ && !tracker_->IsPaused()};
    if (tracker_) tracker_->Pause(false);
    xTaskCreatePinnedToCore([](void* arg) {
        auto* c = static_cast<ServoAnimCtx*>(arg);
        auto* s = c->servo;
        int y = c->base_yaw, p = c->base_pitch;
        s->MoveTo(y + 10, p - 10, 400);
        vTaskDelay(pdMS_TO_TICKS(1500));
        s->MoveTo(y, p, 500);
        vTaskDelay(pdMS_TO_TICKS(500));
        s->anim_running_ = false;
        if (s->tracker_ && c->tracking) s->tracker_->Resume();
        delete c;
        vTaskDelete(nullptr);
    }, "tilt", 2048, ctx, 2, nullptr, 1);
}

static bool EnableServoPowerViaPy32(i2c_master_bus_handle_t i2c_bus) {
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x6F,
        .scl_speed_hz = 100000,
        .scl_wait_us = 0,
        .flags = { .disable_ack_check = 0 },
    };
    i2c_master_dev_handle_t dev = nullptr;
    esp_err_t err = i2c_master_bus_add_device(i2c_bus, &dev_cfg, &dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PY32: failed to add device: %s", esp_err_to_name(err));
        return false;
    }

    for (int i = 0; i < 10; i++) {
        vTaskDelay(pdMS_TO_TICKS(200));
        uint8_t reg = 0x02;
        uint8_t ver = 0;
        err = i2c_master_transmit_receive(dev, &reg, 1, &ver, 1, 200);
        if (err == ESP_OK && ver != 0 && ver != 0xFF) {
            ESP_LOGI(TAG, "PY32 found! version=%d, enabling VM_EN", ver);
            uint8_t buf[2];
            reg = 0x03; i2c_master_transmit_receive(dev, &reg, 1, &buf[1], 1, 200);
            buf[0] = 0x03; buf[1] |= 0x01; i2c_master_transmit(dev, buf, 2, 200);
            reg = 0x09; i2c_master_transmit_receive(dev, &reg, 1, &buf[1], 1, 200);
            buf[0] = 0x09; buf[1] |= 0x01; i2c_master_transmit(dev, buf, 2, 200);
            reg = 0x05; i2c_master_transmit_receive(dev, &reg, 1, &buf[1], 1, 200);
            buf[0] = 0x05; buf[1] |= 0x01; i2c_master_transmit(dev, buf, 2, 200);
            ESP_LOGI(TAG, "Servo power enabled (VM_EN)");
            return true;
        }
        ESP_LOGD(TAG, "PY32 attempt %d: err=%s ver=0x%02X", i, esp_err_to_name(err), ver);
    }

    ESP_LOGW(TAG, "PY32 not found after 10 attempts");
    i2c_master_bus_rm_device(dev);
    return false;
}

namespace shizhou_avatar {

using cute_face::Emotion;

// Draws cute_face shapes into the layer LVGL is rendering.
class LvglPainter : public cute_face::Painter {
public:
    // Draws into an LVGL layer, with the face's (0, 0) at screen point (ox, oy).
    LvglPainter(lv_layer_t* layer, int32_t ox, int32_t oy) : layer_(layer), ox_(ox), oy_(oy) {}
    void Clear(cute_face::Color) override {}  // The face object's own black background covers it.
    void Circle(float x, float y, float r, cute_face::Color c, float a) override {
        if (r <= 0 || a < 0.02f) return;
        Rect(x - r, y - r, 2 * r, 2 * r, LV_RADIUS_CIRCLE, c, a);
    }
    void RoundRect(float x, float y, float w, float h, float r, cute_face::Color c, float a) override {
        if (w <= 0 || h <= 0 || a < 0.02f) return;
        Rect(x, y, w, h, (int32_t)lroundf(r), c, a);
    }
    void Arc(float x, float y, float r, float a0, float a1, float w, cute_face::Color c, float a) override {
        if (r <= 0 || a < 0.02f) return;
        lv_draw_arc_dsc_t d;
        lv_draw_arc_dsc_init(&d);
        d.color = Col(c);
        d.opa = Opa(a);
        d.width = std::max<int32_t>(1, lroundf(w));
        d.center.x = lroundf(x) + ox_;
        d.center.y = lroundf(y) + oy_;
        d.radius = (uint16_t)lroundf(r + w / 2);  // LVGL's radius is the outer edge.
        d.start_angle = Deg(a0);
        d.end_angle = Deg(a1);
        d.rounded = 1;
        lv_draw_arc(layer_, &d);
    }
    void Line(float x1, float y1, float x2, float y2, float w, cute_face::Color c, float a) override {
        if (a < 0.02f) return;
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.color = Col(c);
        d.opa = Opa(a);
        d.width = std::max<int32_t>(1, lroundf(w));
        d.round_start = 1;
        d.round_end = 1;
        d.p1.x = x1 + ox_; d.p1.y = y1 + oy_;
        d.p2.x = x2 + ox_; d.p2.y = y2 + oy_;
        lv_draw_line(layer_, &d);
    }
    void Triangle(float x0, float y0, float x1, float y1, float x2, float y2, cute_face::Color c, float a) override {
        if (a < 0.02f) return;
        lv_draw_triangle_dsc_t d;
        lv_draw_triangle_dsc_init(&d);
        d.p[0].x = x0 + ox_; d.p[0].y = y0 + oy_;
        d.p[1].x = x1 + ox_; d.p[1].y = y1 + oy_;
        d.p[2].x = x2 + ox_; d.p[2].y = y2 + oy_;
        d.color = Col(c);
        d.opa = Opa(a);
        lv_draw_triangle(layer_, &d);
    }

private:
    static lv_color_t Col(cute_face::Color c) { return lv_color_make(c.r, c.g, c.b); }
    static lv_opa_t Opa(float a) { return (lv_opa_t)std::max(0, std::min(255, (int)lroundf(a * 255))); }
    static int32_t Deg(float d) {
        int v = (int)lroundf(d) % 360;
        return v < 0 ? v + 360 : v;
    }
    void Rect(float x, float y, float w, float h, int32_t radius, cute_face::Color c, float a) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.bg_color = Col(c);
        d.bg_opa = Opa(a);
        d.radius = radius;
        d.border_width = 0;
        const int32_t x0 = lroundf(x) + ox_, y0 = lroundf(y) + oy_;
        lv_area_t area = {x0, y0, x0 + std::max<int32_t>(1, lroundf(w)) - 1, y0 + std::max<int32_t>(1, lroundf(h)) - 1};
        lv_draw_rect(layer_, &d, &area);
    }
    lv_layer_t* layer_;
    int32_t ox_, oy_;
};

// The face on the robot's screen. The look lives in cute_face.h; this feeds it the device state and
// the loudness of what is playing. Every 50 ms it works out the next frame and the few rectangles
// where it differs from the one on screen; LVGL redraws and sends only those, straight from its
// small screen buffers in internal RAM.
class LvglAvatar {
public:
    LvglAvatar() = default;
    ~LvglAvatar() { Destroy(); }

    bool Init(lv_obj_t* parent, int w, int h) {
        if (obj_) return true;
        w_ = w; h_ = h;
        for (auto& f : frames_buf_) {
            if (f) continue;
            void* mem = heap_caps_malloc(sizeof(cute_face::FrameRecord), MALLOC_CAP_SPIRAM);
            if (!mem) return false;
            f = new (mem) cute_face::FrameRecord();
        }
        obj_ = lv_obj_create(parent);
        lv_obj_remove_style_all(obj_);
        lv_obj_set_size(obj_, w, h);
        lv_obj_set_style_bg_color(obj_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(obj_, LV_OPA_COVER, 0);
        lv_obj_align(obj_, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_remove_flag(obj_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(obj_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(obj_, &LvglAvatar::DrawCb, LV_EVENT_DRAW_MAIN, this);
        lv_obj_move_background(obj_);
        if (lv_display_t* disp = lv_obj_get_display(obj_)) {
            lv_display_add_event_cb(disp, &LvglAvatar::RefreshCb, LV_EVENT_REFR_START, this);
            lv_display_add_event_cb(disp, &LvglAvatar::RefreshCb, LV_EVENT_REFR_READY, this);
        }
        timer_ = lv_timer_create(&LvglAvatar::TimerCb, 50, this);
        last_tick_ms_ = lv_tick_get();
        report_at_ms_ = last_tick_ms_ + kReportMs;
        Prepare();
        return true;
    }

    void Destroy() {
        if (timer_) { lv_timer_delete(timer_); timer_ = nullptr; }
        if (obj_) {
            if (lv_display_t* disp = lv_obj_get_display(obj_)) {
                lv_display_remove_event_cb_with_user_data(disp, &LvglAvatar::RefreshCb, this);
            }
            lv_obj_delete(obj_);
            obj_ = nullptr;
        }
        for (auto& f : frames_buf_) {
            if (f) { f->~FrameRecord(); heap_caps_free(f); f = nullptr; }
        }
    }

    bool IsReady() const { return obj_ != nullptr; }

    void SetEmotion(Emotion e) { face_.SetEmotion(e); }
    void Pet() { face_.Pet(lv_tick_get()); }

    // The task panel's mood: A = waiting for approval, F/E = failed, D/C = done, T = working.
    void SetTaskFocus(char focus) {
        if (task_focus_ == focus) return;
        task_focus_ = focus;
        if (obj_) lv_obj_set_y(obj_, focus ? -36 : 0);
        Emotion mood = Emotion::Confident;
        switch (focus) {
            case 'A': mood = Emotion::Confused; break;
            case 'F': case 'E': mood = Emotion::Sad; break;
            case 'D': case 'C': mood = Emotion::Relaxed; break;
            case 'T': mood = Emotion::Thinking; break;
            default: break;
        }
        face_.SetOverride(focus != 0, mood);
    }

private:
    static constexpr uint32_t kReportMs = 60000;
    static constexpr int kMaxBoxes = 8;

    static void TimerCb(lv_timer_t* t) {
        static_cast<LvglAvatar*>(lv_timer_get_user_data(t))->OnTick();
    }
    static void DrawCb(lv_event_t* e) {
        static_cast<LvglAvatar*>(lv_event_get_user_data(e))->OnDraw(e);
    }
    // Times whole screen refreshes (drawing and sending to the panel) that included a face change.
    static void RefreshCb(lv_event_t* e) {
        auto* self = static_cast<LvglAvatar*>(lv_event_get_user_data(e));
        const int64_t now = esp_timer_get_time();
        if (lv_event_get_code(e) == LV_EVENT_REFR_START) {
            self->refr_start_us_ = self->face_dirty_ ? now : 0;
            self->face_dirty_ = false;
        } else if (self->refr_start_us_) {
            const uint32_t us = (uint32_t)(now - self->refr_start_us_);
            self->refr_us_ += us;
            self->refr_max_us_ = std::max(self->refr_max_us_, us);
            self->refreshes_++;
            self->refr_start_us_ = 0;
        }
    }

    // Loudness for the lip sync: peak of what was played since the last frame, against a
    // slowly falling recent maximum so quiet and loud voices both move the mouth.
    float MouthLevel(bool speaking) {
        const uint16_t peak = CoreS3AudioCodec::OutputPeak().exchange(0, std::memory_order_relaxed);
        if (!speaking) { voice_ = 0; return 0; }
        loudest_ = std::max<float>(peak, loudest_ * 0.985f);
        const float rel = peak / std::max(2500.0f, loudest_);
        voice_ = std::max(rel, voice_ * 0.55f);
        return std::max(0.0f, std::min(1.1f, (voice_ - 0.12f) / 0.75f));
    }

    void OnTick() {
        const uint32_t now = lv_tick_get();
        const uint32_t dt = std::max<uint32_t>(10, std::min<uint32_t>(200, now - last_tick_ms_));
        last_tick_ms_ = now;
        const auto state = Application::GetInstance().GetDeviceState();
        face_.SetMode(state == kDeviceStateSpeaking ? cute_face::Mode::Speak
                    : state == kDeviceStateListening ? cute_face::Mode::Listen
                    : cute_face::Mode::Idle);
        face_.SetMouthLevel(MouthLevel(state == kDeviceStateSpeaking));
        face_.Tick(now, dt);
        Prepare();
        if ((int32_t)(now - report_at_ms_) >= 0) {
            const unsigned ticks = (unsigned)(changed_ + skipped_);
            if (ticks) {
                ESP_LOGI("Face", "%u frames: %u changed, %u unchanged; screen refresh avg=%uus max=%uus, draw avg=%uus, area sent avg=%u%%",
                         ticks, (unsigned)changed_, (unsigned)skipped_,
                         (unsigned)(refreshes_ ? refr_us_ / refreshes_ : 0), (unsigned)refr_max_us_,
                         (unsigned)(changed_ ? draw_us_ / changed_ : 0),
                         (unsigned)(changed_ ? dirty_px_ * 100 / ((uint64_t)changed_ * w_ * h_) : 0));
            }
            changed_ = skipped_ = refreshes_ = 0;
            refr_us_ = draw_us_ = dirty_px_ = 0;
            refr_max_us_ = 0;
            report_at_ms_ = now + kReportMs;
        }
    }

    // Records the next frame and asks LVGL to redraw only the parts that differ from the frame on
    // screen; an unchanged frame is not redrawn at all.
    void Prepare() {
        if (!obj_ || !frames_buf_[0] || !frames_buf_[1]) return;
        cute_face::FrameRecord& next = *frames_buf_[shown_ ^ 1];
        face_.Draw(next);
        cute_face::Box boxes[kMaxBoxes];
        const int n = have_shown_ ? next.DirtyBoxes(*frames_buf_[shown_], w_, h_, boxes, kMaxBoxes) : -1;
        if (n == 0) {
            skipped_++;
            return;
        }
        shown_ ^= 1;
        have_shown_ = true;
        changed_++;
        face_dirty_ = true;
        if (n < 0) {
            lv_obj_invalidate(obj_);
            dirty_px_ += (uint64_t)w_ * h_;
            return;
        }
        lv_area_t at;
        lv_obj_get_coords(obj_, &at);
        for (int i = 0; i < n; i++) {
            const lv_area_t a = {at.x1 + boxes[i].x1, at.y1 + boxes[i].y1, at.x1 + boxes[i].x2, at.y1 + boxes[i].y2};
            lv_obj_invalidate_area(obj_, &a);
            dirty_px_ += boxes[i].Area();
        }
    }

    // Called by LVGL for each strip of the screen it redraws.
    void OnDraw(lv_event_t* e) {
        if (!have_shown_) return;
        const int64_t t0 = esp_timer_get_time();
        lv_area_t at;
        lv_obj_get_coords(obj_, &at);
        LvglPainter painter(lv_event_get_layer(e), at.x1, at.y1);
        const cute_face::FrameRecord& frame = *frames_buf_[shown_];
        if (frame.complete()) frame.Replay(painter);
        else face_.Draw(painter);  // Too many shapes to record: draw directly.
        draw_us_ += (uint64_t)(esp_timer_get_time() - t0);
    }

    lv_obj_t* obj_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    int w_ = 320, h_ = 240;
    cute_face::Face face_;
    char task_focus_ = 0;
    uint32_t last_tick_ms_ = 0, report_at_ms_ = 0;
    float loudest_ = 0, voice_ = 0;
    cute_face::FrameRecord* frames_buf_[2] = {nullptr, nullptr};  // In PSRAM: the frame on screen and the next.
    int shown_ = 0;
    bool have_shown_ = false;
    // Statistics for the once-a-minute log line.
    bool face_dirty_ = false;
    int64_t refr_start_us_ = 0;
    uint64_t refr_us_ = 0, draw_us_ = 0, dirty_px_ = 0;
    uint32_t refr_max_us_ = 0, refreshes_ = 0, changed_ = 0, skipped_ = 0;
};

static Emotion MapEmotion(const char* e) { return cute_face::EmotionFromName(e); }

}  // namespace shizhou_avatar

class M5StackAvatarDisplay : public SpiLcdDisplay {
public:
    M5StackAvatarDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                          int width, int height, int offset_x, int offset_y,
                          bool mirror_x, bool mirror_y, bool swap_xy)
        : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy),
          canvas_w_(width), canvas_h_(height) {
        esp_timer_create_args_t args = {};
        args.callback = &M5StackAvatarDisplay::InitTimerCallback;
        args.arg = this;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "avatar_init";
        args.skip_unhandled_events = true;
        esp_timer_create(&args, &avatar_init_timer_);
        esp_timer_start_periodic(avatar_init_timer_, 500000);

        esp_timer_create_args_t idle_args = {};
        idle_args.callback = &M5StackAvatarDisplay::IdleTimerCallback;
        idle_args.arg = this;
        idle_args.dispatch_method = ESP_TIMER_TASK;
        idle_args.name = "avatar_idle";
        idle_args.skip_unhandled_events = true;
        esp_timer_create(&idle_args, &idle_timer_);
    }

    void SetFaceTracker(FaceTracker* ft) { face_tracker_ = ft; }
    void SetServo(StackChanServo* s) { servo_ = s; }
    void SetLedUpdater(std::function<void(const char*)> fn) { led_updater_ = std::move(fn); }

    char PanelFocus() const { return panel_focus_.load(); }

    // Short reminder across the top of the screen, above every other view.
    void ShowBanner(const char* text, uint32_t color, int ms) {
        DisplayLockGuard lock(this);
        if (!banner_) {
            banner_ = lv_obj_create(lv_layer_top());
            lv_obj_remove_style_all(banner_);
            lv_obj_remove_flag(banner_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(banner_, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(banner_, 304, 46);
            lv_obj_align(banner_, LV_ALIGN_TOP_MID, 0, 6);
            lv_obj_set_style_radius(banner_, 12, 0);
            lv_obj_set_style_bg_color(banner_, lv_color_hex(0x142235), 0);
            lv_obj_set_style_bg_opa(banner_, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(banner_, 2, 0);
            banner_label_ = lv_label_create(banner_);
            lv_obj_set_width(banner_label_, 284);
            lv_label_set_long_mode(banner_label_, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_color(banner_label_, lv_color_hex(0xf2f7ff), 0);
            lv_obj_center(banner_label_);
            esp_timer_create_args_t a = {};
            a.callback = [](void* p) {
                auto* self = static_cast<M5StackAvatarDisplay*>(p);
                DisplayLockGuard lock(self);
                if (self->banner_) lv_obj_add_flag(self->banner_, LV_OBJ_FLAG_HIDDEN);
            };
            a.arg = this;
            a.name = "banner";
            a.skip_unhandled_events = true;
            esp_timer_create(&a, &banner_timer_);
        }
        lv_obj_set_style_border_color(banner_, lv_color_hex(color), 0);
        lv_label_set_text(banner_label_, text);
        lv_obj_remove_flag(banner_, LV_OBJ_FLAG_HIDDEN);
        if (banner_timer_) {
            esp_timer_stop(banner_timer_);
            esp_timer_start_once(banner_timer_, (uint64_t)ms * 1000);
        }
    }

    // Pomodoro countdown pill in the bottom-right corner; seconds < 0 hides it.
    void SetPomodoro(int seconds) {
        DisplayLockGuard lock(this);
        if (seconds < 0) {
            if (pomo_) lv_obj_add_flag(pomo_, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (!pomo_) {
            pomo_ = lv_obj_create(lv_layer_top());
            lv_obj_remove_style_all(pomo_);
            lv_obj_remove_flag(pomo_, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(pomo_, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(pomo_, 118, 30);
            lv_obj_align(pomo_, LV_ALIGN_BOTTOM_RIGHT, -4, -4);
            lv_obj_set_style_radius(pomo_, 15, 0);
            lv_obj_set_style_bg_color(pomo_, lv_color_hex(0xc0392b), 0);
            lv_obj_set_style_bg_opa(pomo_, LV_OPA_COVER, 0);
            pomo_label_ = lv_label_create(pomo_);
            lv_obj_set_style_text_color(pomo_label_, lv_color_hex(0xffffff), 0);
            lv_obj_center(pomo_label_);
        }
        lv_label_set_text_fmt(pomo_label_, "专注 %02d:%02d", seconds / 60, seconds % 60);
        lv_obj_remove_flag(pomo_, LV_OBJ_FLAG_HIDDEN);
    }

    void ShowVolume(int value, bool released) {
        DisplayLockGuard lock(this);
        volume_overlay_.Show(value, released);
    }

    bool AllowsPanelInput() {
        if (!Lock(10)) return false;
        bool allowed = CanShowPanelLocked();
        Unlock();
        return allowed;
    }

    // A failed lock leaves the previous frame intact. Retry on the next poll.
    void UpdateTasks(const task_monitor::Receiver& rx, bool enabled, int page) {
        if (!Lock(10)) return;
        char focus = rx.Focus();
        auto view = task_monitor::SelectView(enabled, CanShowPanelLocked(), false, focus, page);
        if (view == task_monitor::View::Quota) {
            avatar_.SetTaskFocus(0);
            char tint = panel_.ShowQuota(rx.limits(), page);
            if (focus == 'I') focus = tint;
        } else if (view == task_monitor::View::Tasks) {
            panel_.Show(rx.rows());
            avatar_.SetTaskFocus(focus);
        } else {
            focus = 0;
            HideTasksLocked();
        }
        panel_focus_ = focus;
        Unlock();
    }

    void OnPetted() {
        if (!avatar_.IsReady()) return;
        DisplayLockGuard lock(this);
        avatar_.Pet();
        SetActiveLocked(true);
        BumpIdleTimerLocked();
        if (servo_) servo_->Tilt();
    }

    void SetEmotion(const char* emotion) override {
        SpiLcdDisplay::SetEmotion(emotion);
        DisplayLockGuard lock(this);
        HideEmojiBoxLocked();
        if (!avatar_.IsReady()) return;
        avatar_.SetEmotion(shizhou_avatar::MapEmotion(emotion));
        if (emotion && strcmp(emotion, "sleepy") == 0) {
            HideTasksLocked();
            SetActiveLocked(false);
            if (face_tracker_) face_tracker_->Pause(false);
            if (servo_) servo_->PauseScan();
        }
        // 非 sleepy 不再无条件 Resume face_tracker——它现在跟设备状态走，由 SetStatus 控制
        if (servo_ && emotion && !servo_->IsAnimating()) {
            if (!strcmp(emotion, "happy") || !strcmp(emotion, "loving") ||
                !strcmp(emotion, "laughing") || !strcmp(emotion, "confident") ||
                !strcmp(emotion, "winking") || !strcmp(emotion, "delicious")) {
                servo_->Nod();
            } else if (!strcmp(emotion, "sad") || !strcmp(emotion, "confused") ||
                       !strcmp(emotion, "angry") || !strcmp(emotion, "shocked")) {
                servo_->Shake();
            }
        }
        // 情绪灯联动
        if (led_updater_) led_updater_(emotion);
    }

    void SetPreviewImage(std::unique_ptr<LvglImage> image) override {
        const bool opening = !!image;
        SpiLcdDisplay::SetPreviewImage(std::move(image));
        DisplayLockGuard lock(this);
        if (opening) HideTasksLocked();
        HideEmojiBoxLocked();
    }

    void SetChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::SetChatMessage(role, content);
        DisplayLockGuard lock(this);
        if (!avatar_.IsReady()) return;
        bool meaningful = role && content && content[0] != '\0'
            && (strcmp(role, "user") == 0 || strcmp(role, "assistant") == 0);
        if (meaningful) {
            SetActiveLocked(true);
            BumpIdleTimerLocked();
        }
    }

    void SetStatus(const char* status) override {
        SpiLcdDisplay::SetStatus(status);
        if (!status || !avatar_.IsReady()) return;
        DisplayLockGuard lock(this);
        auto state = Application::GetInstance().GetDeviceState();
        if (state == kDeviceStateListening || state == kDeviceStateSpeaking) {
            if (face_tracker_) face_tracker_->Resume();
        } else if (state == kDeviceStateIdle) {
            if (face_tracker_) face_tracker_->Pause();
        }
        bool is_active = (strstr(status, "聆听")
                       || strstr(status, "说话")
                       || strstr(status, "思考")
                       || strstr(status, "连接")
                       || strstr(status, "Listening")
                       || strstr(status, "Speaking")
                       || strstr(status, "Thinking")
                       || strstr(status, "Connecting"));
        if (is_active) {
            SetActiveLocked(true);
            BumpIdleTimerLocked();
        }
    }

private:
    shizhou_avatar::LvglAvatar avatar_;
    task_monitor::Panel panel_;
    stackchan::VolumeOverlay volume_overlay_;

    std::atomic<char> panel_focus_{0};
    lv_obj_t* banner_ = nullptr;
    lv_obj_t* banner_label_ = nullptr;
    esp_timer_handle_t banner_timer_ = nullptr;
    lv_obj_t* pomo_ = nullptr;
    lv_obj_t* pomo_label_ = nullptr;

    bool CanShowPanelLocked() {
        auto visible = [](lv_obj_t* obj) { return obj && !lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN); };
        return avatar_.IsReady() && Application::GetInstance().GetDeviceState() == kDeviceStateIdle
            && !active_mode_ && !visible(low_battery_popup_) && !visible(preview_image_);
    }

    void HideTasksLocked() {
        panel_focus_ = 0;
        if (!panel_.visible()) return;
        panel_.Hide();
        avatar_.SetTaskFocus(0);
    }

    FaceTracker* face_tracker_ = nullptr;
    StackChanServo* servo_ = nullptr;
    std::function<void(const char*)> led_updater_;
    esp_timer_handle_t avatar_init_timer_ = nullptr;
    esp_timer_handle_t idle_timer_ = nullptr;
    bool active_mode_ = false;
    int canvas_w_ = 320;
    int canvas_h_ = 240;
    static constexpr uint64_t IDLE_TIMEOUT_US = 8 * 1000 * 1000;

    void HideEmojiBoxLocked() {
        if (avatar_.IsReady() && emoji_box_) {
            lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    void SetActiveLocked(bool active) {
        if (active) HideTasksLocked();
        if (active == active_mode_) return;
        active_mode_ = active;
        if (active) {
            if (top_bar_)    lv_obj_remove_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            if (status_bar_) lv_obj_remove_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
            if (face_tracker_) face_tracker_->Resume();
        } else {
            if (top_bar_)    lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
            if (status_bar_) lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    void BumpIdleTimerLocked() {
        if (!idle_timer_) return;
        esp_timer_stop(idle_timer_);
        esp_timer_start_once(idle_timer_, IDLE_TIMEOUT_US);
    }

    static void IdleTimerCallback(void* arg) {
        auto self = static_cast<M5StackAvatarDisplay*>(arg);
        DisplayLockGuard lock(self);
        self->SetActiveLocked(false);
        // face_tracker 由 SetStatus 跟设备状态联动控制，这里只管 UI 顶栏隐藏
    }

    static void InitTimerCallback(void* arg) {
        auto self = static_cast<M5StackAvatarDisplay*>(arg);
        self->TryInitAvatar();
    }

    void TryInitAvatar() {
        DisplayLockGuard lock(this);
        if (avatar_.IsReady()) return;
        lv_obj_t* screen = lv_screen_active();
        if (screen == nullptr) return;
        if (container_ == nullptr) return;

        bool ok = avatar_.Init(screen, canvas_w_, canvas_h_);
        if (!ok) return;

        lv_obj_set_style_bg_opa(container_, LV_OPA_TRANSP, 0);
        if (content_) lv_obj_set_style_bg_opa(content_, LV_OPA_TRANSP, 0);
        if (emoji_box_) {
            lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        }
        if (top_bar_)    lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
        if (status_bar_) lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);

        if (avatar_init_timer_) {
            esp_timer_stop(avatar_init_timer_);
            esp_timer_delete(avatar_init_timer_);
            avatar_init_timer_ = nullptr;
        }
    }
};

class Pmic : public Axp2101 {
public:
    // Power Init
    Pmic(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : Axp2101(i2c_bus, addr) {
        uint8_t data = ReadReg(0x90);
        data |= 0b10110100;
        WriteReg(0x90, data);
        WriteReg(0x99, (0b11110 - 5));
        WriteReg(0x97, (0b11110 - 2));
        WriteReg(0x69, 0b00110101);
        WriteReg(0x30, 0b111111);
        WriteReg(0x90, 0xBF);
        WriteReg(0x94, 33 - 5);
        WriteReg(0x95, 33 - 5);
    }

    // AXP2101: status 0x00/0x01, ADC 0x34 VBAT / 0x38 VBUS / 0x3A VSYS (14-bit mV),
    // 0x16 input current limit, 0x18 charger control (bit1 = charge enable), 0x62 charge current.
    void LogPower() {
        uint8_t s0 = ReadReg(0x00), s1 = ReadReg(0x01);
        auto adc = [this](uint8_t reg) { return ((ReadReg(reg) & 0x3F) << 8) | ReadReg(reg + 1); };
        static const char* states[] = {"trickle", "pre", "cc", "cv", "done", "off", "?", "?"};
        static const char* dirs[] = {"standby", "charging", "discharging", "?"};
        ESP_LOGI("Power", "battery %d%% vbat=%dmV vbus=%dmV vsys=%dmV vbus_good=%d bat=%d %s/%s "
                 "iin_lim=0x%02X chg_ctrl=0x%02X icc=0x%02X",
                 ReadReg(0xA4), adc(0x34), adc(0x38), adc(0x3A), (s0 >> 5) & 1, (s0 >> 3) & 1,
                 dirs[(s1 >> 5) & 3], states[s1 & 7], ReadReg(0x16), ReadReg(0x18), ReadReg(0x62));
    }

    void SetBrightness(uint8_t brightness) {
        brightness = ((brightness + 641) >> 5);
        WriteReg(0x99, brightness);
    }
};

class CustomBacklight : public Backlight {
public:
    CustomBacklight(Pmic *pmic) : pmic_(pmic) {}

    void SetBrightnessImpl(uint8_t brightness) override {
        pmic_->SetBrightness(target_brightness_);
        brightness_ = target_brightness_;
    }

private:
    Pmic *pmic_;
};

class Aw9523 : public I2cDevice {
public:
    // Exanpd IO Init
    Aw9523(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        WriteReg(0x02, 0b00000111);  // P0
        WriteReg(0x03, 0b10001111);  // P1
        WriteReg(0x04, 0b00011000);  // CONFIG_P0
        WriteReg(0x05, 0b00001100);  // CONFIG_P1
        WriteReg(0x11, 0b00010000);  // GCR P0 port is Push-Pull mode.
        WriteReg(0x12, 0b11111111);  // LEDMODE_P0
        WriteReg(0x13, 0b11111111);  // LEDMODE_P1
    }

    void ResetAw88298() {
        ESP_LOGI(TAG, "Reset AW88298");
        WriteReg(0x02, 0b00000011);
        vTaskDelay(pdMS_TO_TICKS(10));
        WriteReg(0x02, 0b00000111);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    void ResetIli9342() {
        ESP_LOGI(TAG, "Reset IlI9342");
        WriteReg(0x03, 0b10000001);
        vTaskDelay(pdMS_TO_TICKS(20));
        WriteReg(0x03, 0b10000011);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
};

class Ft6336 : public I2cDevice {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };
    
    Ft6336(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        uint8_t chip_id = ReadReg(0xA3);
        ESP_LOGI(TAG, "Get chip ID: 0x%02X", chip_id);
        read_buffer_ = new uint8_t[6]();
    }

    ~Ft6336() {
        delete[] read_buffer_;
    }

    // Returns false when the read failed; the last good point is then left untouched and
    // must not be used for this poll. Short timeout: this runs on ESP_TIMER_TASK.
    bool UpdateTouchPoint() {
        if (!ReadRegs(0x02, read_buffer_, 6, 20)) return false;
        const int num = read_buffer_[0] & 0x0F;
        if (num > 2) return false;  // FT6336 reports at most two points: corrupt read.
        tp_.num = num;
        tp_.x = ((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2];
        tp_.y = ((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4];
        return true;
    }

    inline const TouchPoint_t& GetTouchPoint() {
        return tp_;
    }

private:
    uint8_t* read_buffer_ = nullptr;
    TouchPoint_t tp_;
};

class M5StackCoreS3Board : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Pmic* pmic_;
    Aw9523* aw9523_;
    Ft6336* ft6336_;
    LcdDisplay* display_ = nullptr;
    EspVideo* camera_;
    StackChanServo servo_;
    FaceTracker face_tracker_;
    esp_timer_handle_t touchpad_timer_;
    touch_guard::Guard touch_guard_;  // Only touched by PollTouchpad (ESP_TIMER_TASK).
    esp_timer_handle_t batt_timer_ = nullptr;
    PowerSaveTimer* power_save_timer_;
    bool py32_found_ = false;
    // ---- PY32 持久 I2C 设备句柄（控 LED + 其他扩展）----
    i2c_master_dev_handle_t py32_dev_ = nullptr;
    std::atomic<int> manual_color_{-1};
    std::atomic<uint16_t> emotion_color_{0};
    std::atomic<bool> sleeping_{false};
    std::mutex led_mutex_;
    int displayed_color_ = -1;
    task_monitor::Receiver tasks_;
    task_monitor::Dashboard dashboard_;
    task_monitor::EventDetector events_;
    bool had_link_ = false;
    esp_timer_handle_t tasks_timer_ = nullptr;
    // Wi-Fi copy of the USB frames: the UDP task checks each datagram (pairing key, replay
    // counter), queues the frame inside it, and PollTasks parses it. USB wins while both
    // links deliver: Wi-Fi frames are ignored for kUsbPriorityMs after a USB frame.
    static constexpr uint16_t kUdpPort = 47829;
    static constexpr int64_t kUsbPriorityMs = 3000;
    struct UdpPacket { uint8_t len; char data[95]; };
    QueueHandle_t udp_queue_ = nullptr;
    task_monitor::Receiver udp_rx_;
    task_link::KeyLine key_line_;           // USB pairing lines (PollTasks only).
    care::Line care_line_;                  // Sit/water nudges, USB and Wi-Fi (PollTasks only).
    task_link::UdpAuth udp_auth_;           // Guarded by udp_auth_mutex_.
    std::mutex udp_auth_mutex_;
    int64_t last_usb_frame_ms_ = -kUsbPriorityMs;
    int64_t last_usb_ack_ms_ = 0;
    TaskHandle_t udp_task_ = nullptr;
    std::mutex events_mutex_;               // EventDetector: PollTasks and the main task.
    web_admin::Server web_admin_;           // Started and stopped by the UDP task only.
    std::atomic<int> requested_ps_{-1};     // Last PowerSaveLevel the application asked for.
    std::atomic<bool> wifi_saving_{false};
    bool save_hours_last_ = false;          // UDP task: detects the power-save hours edges.
    int64_t next_web_try_ms_ = 0;
    int64_t next_reminder_ms_ = 0;
    std::atomic<bool> flashing_{false};
    // Pomodoro state: start/stop (MCP, main task) and the 1 s tick (ESP_TIMER_TASK) change it
    // under pomodoro_mutex_, so a stop or restart can never be undone by a tick in flight.
    std::mutex pomodoro_mutex_;
    std::atomic<int64_t> pomodoro_end_ms_{0};
    std::atomic<int> pomodoro_minutes_{0};
    std::atomic<int> pomodoro_done_{0};   // Minutes of a finished pomodoro not yet announced.
    esp_timer_handle_t pomodoro_timer_ = nullptr;

    // Both touch polling and this callback run on ESP_TIMER_TASK.
    void PollTasks() {
        char bytes[128];
        int n = usb_serial_jtag_read_bytes(bytes, sizeof(bytes), 0);
        const int64_t now = esp_timer_get_time() / 1000;
        bool received = false;
        // A new frame can arrive on the very poll that crosses the timeout.
        if (had_link_ && !tasks_.Connected(now)) dashboard_.Update(
            now, false, false, tasks_.rows(), tasks_.limits(), 'I');
        bool usb_frame = false;
        for (int i = 0; i < n; ++i) {
            usb_frame |= tasks_.Feed(bytes[i], now);
            uint8_t key[16];
            if (key_line_.Feed(bytes[i], key)) StoreUdpKey(key);
            RaiseCare(care_line_.Feed(bytes[i]), now);
        }
        if (usb_frame) {
            received = true;
            last_usb_frame_ms_ = now;
            // Tell the Mac which firmware it talks to (it only sends 2.2.13 stages to 2.2.13+).
            if (now - last_usb_ack_ms_ >= 10000) {
                static const char ack[] = "SCA1 " TASK_PANEL_PROTO "\n";
                usb_serial_jtag_write_bytes(ack, sizeof(ack) - 1, 0);
                last_usb_ack_ms_ = now;
            }
        }
        UdpPacket pkt;
        while (udp_queue_ && xQueueReceive(udp_queue_, &pkt, 0) == pdTRUE) {
            bool ok = false;
            for (int i = 0; i < pkt.len; ++i) {
                ok |= udp_rx_.Feed(pkt.data[i], now);
                RaiseCare(care_line_.Feed(pkt.data[i]), now);
            }
            if (ok && now - last_usb_frame_ms_ >= kUsbPriorityMs) {
                tasks_.Adopt(udp_rx_, now);
                received = true;
            }
        }
        {
            std::lock_guard<std::mutex> lock(events_mutex_);
            if (received) events_.Update(tasks_.rows(), tasks_.limits(), now);
            else if (had_link_ && !tasks_.Connected(now)) events_.Reset();
        }
        ShowNextReminder(now);
        const bool connected = tasks_.Connected(now);
        auto* screen = static_cast<M5StackAvatarDisplay*>(display_);
        const bool wake = dashboard_.Update(now, connected, received, tasks_.rows(),
                                            tasks_.limits(), tasks_.Focus());
        if (wake && Application::GetInstance().GetDeviceState() == kDeviceStateIdle)
            power_save_timer_->WakeUp();
        if (!connected && !had_link_ && !screen->PanelFocus()) return;
        had_link_ = connected;
        if (dashboard_.pressing() && !screen->AllowsPanelInput()) dashboard_.Cancel();
        if (sleeping_ && !screen->PanelFocus()) return;
        screen->UpdateTasks(tasks_, connected && dashboard_.enabled() && !sleeping_, dashboard_.page());
        ApplyRing();
    }

    void InitializeTasks() {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        if (usb_serial_jtag_is_driver_installed() || usb_serial_jtag_driver_install(&cfg) != ESP_OK) {
            ESP_LOGW(TAG, "USB RX unavailable, task display disabled");
            return;
        }
        esp_timer_create_args_t t = {};
        t.callback = [](void* p) { static_cast<M5StackCoreS3Board*>(p)->PollTasks(); };
        t.arg = this;
        t.name = "task_panel";
        t.skip_unhandled_events = true;
        if (esp_timer_create(&t, &tasks_timer_) != ESP_OK ||
            esp_timer_start_periodic(tasks_timer_, 250000) != ESP_OK) {
            ESP_LOGW(TAG, "Task display timer unavailable");
            usb_serial_jtag_driver_uninstall();
        }
    }

    static bool QuietHours() {
        auto& cfg = web_config::Shared();
        return LocalHourIn(cfg.Get(web_config::QuietFrom), cfg.Get(web_config::QuietTo));
    }

    // One reminder at a time, only while idle (never during a conversation), spaced so
    // banners, ring flashes and sounds do not pile up. Reminders raised meanwhile wait in
    // the queue; the queue drops those that are no longer true (approval given, quota
    // reset, task end older than 10 minutes). Runs on ESP_TIMER_TASK.
    void ShowNextReminder(int64_t now) {
        if (now < next_reminder_ms_ ||
            Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return;
        if (const int minutes = pomodoro_done_.exchange(0)) {  // Own timer first.
            next_reminder_ms_ = now + 6000;
            Application::GetInstance().Schedule([this, minutes]() { ShowPomodoroDone(minutes); });
            return;
        }
        task_monitor::Reminder r;
        {
            std::lock_guard<std::mutex> lock(events_mutex_);
            if (!events_.Next(now, &r)) return;
        }
        if (!ReminderEnabled(r.kind)) return;  // Switched off on the web page: dropped.
        next_reminder_ms_ = now + 6000;
        Application::GetInstance().Schedule([this, r]() { ShowReminder(r); });
    }

    static bool ReminderEnabled(task_monitor::Kind kind) {
        using task_monitor::Kind;
        auto& cfg = web_config::Shared();
        switch (kind) {
            case Kind::Approval: return cfg.Get(web_config::RemindApproval);
            case Kind::LowQuota: return cfg.Get(web_config::RemindQuota);
            case Kind::Care: return cfg.Get(web_config::RemindCare);
            default: return cfg.Get(web_config::RemindDone);
        }
    }

    // Runs on the main task. Silent during quiet hours (banner and light only).
    void RaiseCare(care::Nudge n, int64_t now) {
        if (n == care::Nudge::None) return;
        std::lock_guard<std::mutex> lock(events_mutex_);
        events_.RaiseCare(n == care::Nudge::Water, now);
    }

    void ShowReminder(task_monitor::Reminder r) {
        using task_monitor::Kind;
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() != kDeviceStateIdle) {  // A chat started meanwhile: later.
            std::lock_guard<std::mutex> lock(events_mutex_);
            events_.Requeue(r);
            return;
        }
        static const char* names[3] = {"Claude", "Codex", "Antigravity"};
        auto* screen = static_cast<M5StackAvatarDisplay*>(display_);
        std::string_view sound;
        char text[80];
        power_save_timer_->WakeUp();
        switch (r.kind) {
            case Kind::Approval:
                snprintf(text, sizeof(text), "%s 在等你授权", names[r.index]);
                screen->ShowBanner(text, 0xffbb44, 12000);
                FlashRing(Rgb888To565(255, 140, 0), 4);
                if (servo_ok_ && !servo_.IsAnimating()) servo_.MoveTo(0, 40, 500);  // Look up at you.
                sound = Lang::Sounds::OGG_POPUP;
                break;
            case Kind::Error:
            case Kind::Finished: {
                const bool ok = r.kind == Kind::Finished;
                snprintf(text, sizeof(text), ok ? "%s 的任务完成了" : "%s 的任务出错了", names[r.index]);
                screen->ShowBanner(text, ok ? 0x64decd : 0xff646d, 10000);
                if (servo_ok_ && !servo_.IsAnimating()) ok ? servo_.Nod() : servo_.Shake();
                sound = ok ? Lang::Sounds::OGG_SUCCESS : Lang::Sounds::OGG_EXCLAMATION;
                break;
            }
            case Kind::LowQuota:
                snprintf(text, sizeof(text), "%s %s额度只剩 %d%%", names[r.index / 2],
                         r.index % 2 ? "每周" : "5 小时", r.percent);
                screen->ShowBanner(text, 0xff914d, 15000);
                FlashRing(Rgb888To565(255, 90, 0), 3);
                sound = Lang::Sounds::OGG_EXCLAMATION;
                break;
            case Kind::Care:  // Gentle: soft colour, two blinks, a small nod, quiet chime.
                snprintf(text, sizeof(text), "%s", r.index ? "该喝口水啦" : "坐很久啦，起来活动一下吧");
                screen->ShowBanner(text, r.index ? 0x5fb8ff : 0x7ee0a1, 15000);
                FlashRing(r.index ? Rgb888To565(60, 150, 255) : Rgb888To565(90, 220, 140), 2);
                if (servo_ok_ && !servo_.IsAnimating()) servo_.Nod();
                sound = Lang::Sounds::OGG_POPUP;
                break;
        }
        ESP_LOGI(TAG, "Reminder: %s", text);
        if (!QuietHours()) app.PlaySound(sound);
    }

    // Blink the ring a few times, then hand it back to ApplyRing. Respects "light off".
    void FlashRing(uint16_t color, int times) {
        if (!py32_dev_ || manual_color_ == 0 || flashing_.exchange(true)) return;
        struct Ctx { M5StackCoreS3Board* board; uint16_t color; int times; };
        auto* ctx = new Ctx{this, color, times};
        if (xTaskCreatePinnedToCore([](void* arg) {
                auto* c = static_cast<Ctx*>(arg);
                uint16_t on[12], off[12] = {};
                for (auto& v : on) v = c->color;
                for (int i = 0; i < c->times; ++i) {
                    { std::lock_guard<std::mutex> l(c->board->led_mutex_); c->board->Py32SetLedFrame(on, 12); }
                    vTaskDelay(pdMS_TO_TICKS(250));
                    { std::lock_guard<std::mutex> l(c->board->led_mutex_); c->board->Py32SetLedFrame(off, 12); }
                    vTaskDelay(pdMS_TO_TICKS(250));
                }
                { std::lock_guard<std::mutex> l(c->board->led_mutex_); c->board->displayed_color_ = -1; }
                c->board->flashing_ = false;
                c->board->ApplyRing();
                delete c;
                vTaskDelete(nullptr);
            }, "ring_flash", 2560, ctx, 1, nullptr, 1) != pdPASS) {
            delete ctx;
            flashing_ = false;
        }
    }

    static bool PrivateAddr(uint32_t a) {  // Host byte order.
        return (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8 || (a >> 24) == 127;
    }

    // Once a minute with the power line: heap trend for long-running stability checks.
    void LogMemory() {
        ESP_LOGI(TAG, "Mem: internal free=%u min=%u largest=%u psram free=%u min=%u udp_stack=%u reminders=%d",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
                 udp_task_ ? (unsigned)uxTaskGetStackHighWaterMark(udp_task_) : 0u,
                 events_.pending());
    }

    void InitializeUdpTasks() {
        udp_queue_ = xQueueCreate(6, sizeof(UdpPacket));
        if (!udp_queue_) return;
        {
            Settings settings("taskmon", false);
            uint8_t key[16] = {};
            const std::string hex = settings.GetString("udpkey");
            if (hex.size() == 32 && task_link::ParseHex(hex.c_str(), 32, key)) {
                std::lock_guard<std::mutex> lock(udp_auth_mutex_);
                udp_auth_.SetKey(key);
            }
            ESP_LOGI(TAG, "Task panel Wi-Fi pairing: %s", udp_auth_.paired() ? "paired" : "not paired");
        }
        xTaskCreatePinnedToCore([](void* arg) {
            static_cast<M5StackCoreS3Board*>(arg)->UdpLoop();
            vTaskDelete(nullptr);
        }, "task_udp", 4096, this, 1, &udp_task_, 0);
    }

    // From PollTasks (ESP_TIMER_TASK): apply now, persist on the main task.
    void StoreUdpKey(const uint8_t key[16]) {
        {
            std::lock_guard<std::mutex> lock(udp_auth_mutex_);
            udp_auth_.SetKey(key);
        }
        char hex[33] = {};
        for (int i = 0; i < 16; ++i) snprintf(hex + i * 2, 3, "%02x", key[i]);
        std::string value(hex);
        bool unpair = value == std::string(32, '0');
        Application::GetInstance().Schedule([value, unpair]() {
            Settings settings("taskmon", true);
            settings.SetString("udpkey", unpair ? "" : value);
            ESP_LOGI(TAG, "Task panel key %s", unpair ? "cleared" : "saved");
        });
    }

    static uint32_t CurrentIp() {
        esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
        esp_netif_ip_info_t ip = {};
        return netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK ? ip.ip.addr : 0;
    }

    // Survives Wi-Fi loss, IP changes and socket errors: the socket is rebuilt with a
    // growing pause (2 s .. 30 s) instead of spinning. Only private/loopback senders are
    // considered; when paired, only datagrams signed with the key and a newer counter.
    // Web admin page (web_admin.h): runs while the robot has a Wi-Fi address, never during
    // Wi-Fi setup mode. Called from the UDP task every few seconds at most.
    void CheckWebAdmin(bool have_ip) {
        if (const bool in = SaveHoursNow(); in != save_hours_last_) {
            save_hours_last_ = in;
            ESP_LOGI(TAG, "Power-save hours %s", in ? "started" : "ended");
            ReapplyPowerSave();
        }
        const bool setup = Application::GetInstance().GetDeviceState() == kDeviceStateWifiConfiguring;
        if (web_admin_.running()) {
            if (setup || !have_ip) web_admin_.Stop();
            return;
        }
        const int64_t now = esp_timer_get_time() / 1000;
        if (setup || !have_ip || now < next_web_try_ms_) return;
        next_web_try_ms_ = now + 30000;
        web_admin::Hooks hooks;
        hooks.fill_status = [this](cJSON* st) { FillWebStatus(st); };
        hooks.get_output = [this](int* volume, int* brightness) {
            if (auto* codec = GetAudioCodec()) *volume = codec->output_volume();
            if (auto* bl = GetBacklight()) *brightness = bl->brightness();
        };
        hooks.set_output = [this](int volume, int brightness) {
            Application::GetInstance().Schedule([this, volume, brightness]() {
                if (volume >= 0) if (auto* codec = GetAudioCodec()) codec->SetOutputVolume(volume);
                if (brightness >= 0) if (auto* bl = GetBacklight()) bl->SetBrightness(brightness, true);
            });
        };
        hooks.applied = [this]() { ApplyWebSettings(); };
        hooks.run_main = [](std::function<void()> job) { Application::GetInstance().Schedule(std::move(job)); };
        hooks.show_pin = [this](const std::string& pin) {
            Application::GetInstance().Schedule([this, pin]() {
                power_save_timer_->WakeUp();
                std::string text = "网页管理 PIN：" + pin;
                static_cast<M5StackAvatarDisplay*>(display_)->ShowBanner(text.c_str(), 0x8fb8ff, 20000);
            });
        };
        hooks.reboot = []() {
            Application::GetInstance().Schedule([]() {
                vTaskDelay(pdMS_TO_TICKS(800));  // Let the HTTP reply go out first.
                esp_restart();
            });
        };
        web_admin_.Start(std::move(hooks));
    }

    // The application asks for PERFORMANCE during a conversation and LOW_POWER when idle.
    // Idle Wi-Fi power save follows the web page: the switch, or the power-save hours.
    void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) power_save_timer_->WakeUp();  // Conversation.
        requested_ps_ = (int)level;
        const bool idle_level = level != PowerSaveLevel::PERFORMANCE;
        const bool save = web_config::WifiSaving(web_config::Shared().Get(web_config::WifiSave), SaveHoursNow());
        wifi_saving_ = idle_level && save;
        WifiBoard::SetPowerSaveLevel(idle_level && !save ? PowerSaveLevel::PERFORMANCE : level);
    }

    // Re-applies the last requested level on the main task (settings or the hour changed).
    void ReapplyPowerSave() {
        if (requested_ps_ < 0) return;  // Wi-Fi not started yet.
        Application::GetInstance().Schedule([this]() {
            if (requested_ps_ >= 0) SetPowerSaveLevel((PowerSaveLevel)requested_ps_.load());
        });
    }

    // Pushes the saved web settings into the parts that keep their own copy.
    void ApplyWebSettings() {
        ReapplyPowerSave();
        auto& cfg = web_config::Shared();
        wake_gate::Shared().SetLimits(cfg.Get(web_config::WakeNear), cfg.Get(web_config::WakeFar),
                                      cfg.Get(web_config::WakeWindow));
        wake_gate::Shared().SetEnabled(cfg.Get(web_config::WakeOn));
        std::lock_guard<std::mutex> lock(events_mutex_);
        events_.SetLowPercent(cfg.Get(web_config::QuotaLow));
    }

    void FillWebStatus(cJSON* st) {
        const esp_app_desc_t* app = esp_app_get_description();
        cJSON_AddStringToObject(st, "version", app->version);
        cJSON_AddNumberToObject(st, "uptime_s", (double)(esp_timer_get_time() / 1000000));
        cJSON_AddNumberToObject(st, "state", (int)Application::GetInstance().GetDeviceState());
        int level = 0;
        bool charging = false, discharging = false;
        if (GetBatteryLevel(level, charging, discharging)) {
            cJSON_AddNumberToObject(st, "battery", level);
            cJSON_AddBoolToObject(st, "charging", charging);
        }
        cJSON_AddNumberToObject(st, "heap_free", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(st, "heap_min", (double)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
        cJSON_AddNumberToObject(st, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        auto& wifi = WifiManager::GetInstance();
        cJSON_AddStringToObject(st, "ssid", wifi.GetSsid().c_str());
        cJSON_AddStringToObject(st, "ip", wifi.GetIpAddress().c_str());
        cJSON_AddNumberToObject(st, "rssi", wifi.GetRssi());
        time_t t = time(nullptr);
        struct tm tm_now;
        localtime_r(&t, &tm_now);
        if (tm_now.tm_year + 1900 >= 2025) {
            char clock[20];
            strftime(clock, sizeof(clock), "%Y-%m-%d %H:%M", &tm_now);
            cJSON_AddStringToObject(st, "time", clock);
        }
        cJSON_AddBoolToObject(st, "quiet", QuietHours());
        cJSON_AddBoolToObject(st, "save_hours", SaveHoursNow());
        cJSON_AddBoolToObject(st, "wifi_saving", wifi_saving_);
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        cJSON_AddNumberToObject(st, "wake_need", wake_gate::Shared().Required(now_ms));
        cJSON_AddBoolToObject(st, "camera", camera_ && camera_->IsOk());
        {
            std::lock_guard<std::mutex> lock(udp_auth_mutex_);
            cJSON_AddBoolToObject(st, "paired", udp_auth_.paired());
        }
        {
            std::lock_guard<std::mutex> lock(events_mutex_);
            cJSON_AddNumberToObject(st, "reminders", events_.pending());
        }
    }

    void UdpLoop() {
        int backoff_ms = 2000;
        while (true) {
            uint32_t ip = 0;
            while (!(ip = CurrentIp())) {
                CheckWebAdmin(false);
                vTaskDelay(pdMS_TO_TICKS(3000));
            }
            int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            sockaddr_in addr = {};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(kUdpPort);
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            timeval tv = {.tv_sec = 5, .tv_usec = 0};
            if (s < 0 || setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0 ||
                bind(s, (sockaddr*)&addr, sizeof(addr)) != 0) {
                ESP_LOGW(TAG, "Task panel UDP unavailable (errno %d), retry in %d ms", errno, backoff_ms);
                if (s >= 0) close(s);
                vTaskDelay(pdMS_TO_TICKS(backoff_ms));
                backoff_ms = std::min(backoff_ms * 2, 30000);
                continue;
            }
            esp_ip4_addr_t shown = {.addr = ip};
            ESP_LOGI(TAG, "Task panel UDP listening on " IPSTR ":%u", IP2STR(&shown), kUdpPort);
            int64_t last_ack_ms = 0;
            while (true) {
                char buf[160];
                sockaddr_in from = {};
                socklen_t from_len = sizeof(from);
                CheckWebAdmin(true);
                int n = recvfrom(s, buf, sizeof(buf), 0, (sockaddr*)&from, &from_len);
                if (n < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        if (CurrentIp() != ip) break;  // Address changed or Wi-Fi lost: rebind.
                        continue;
                    }
                    ESP_LOGW(TAG, "Task panel UDP receive error %d, reopening", errno);
                    break;
                }
                backoff_ms = 2000;
                if (n == 0 || !PrivateAddr(ntohl(from.sin_addr.s_addr))) continue;
                size_t frame_len = 0;
                const char* frame = nullptr;
                {
                    std::lock_guard<std::mutex> lock(udp_auth_mutex_);
                    frame = udp_auth_.Open(buf, n, &frame_len);
                }
                if (!frame || frame_len > sizeof(UdpPacket::data)) continue;
                UdpPacket pkt;
                pkt.len = static_cast<uint8_t>(frame_len);
                memcpy(pkt.data, frame, frame_len);
                xQueueSend(udp_queue_, &pkt, 0);
                // Acknowledge accepted datagrams (at most once a second) so the Mac can find
                // the robot again after its address changes.
                const int64_t now = esp_timer_get_time() / 1000;
                if (now - last_ack_ms >= 1000) {
                    static const char ack[] = "SCA1 " TASK_PANEL_PROTO "\n";
                    sendto(s, ack, sizeof(ack) - 1, 0, (sockaddr*)&from, from_len);
                    last_ack_ms = now;
                }
            }
            close(s);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    void RegisterPomodoroMcpTools() {
        esp_timer_create_args_t t = {};
        t.callback = [](void* p) { static_cast<M5StackCoreS3Board*>(p)->PomodoroTick(); };
        t.arg = this;
        t.name = "pomodoro";
        t.skip_unhandled_events = true;
        if (esp_timer_create(&t, &pomodoro_timer_) != ESP_OK) return;
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.pomodoro.start",
            "Start a focus timer (Pomodoro, 番茄钟) shown as a countdown on the robot's screen. "
            "Use when the user asks to start a pomodoro / focus / study timer. Args: minutes (1-120, default 25).",
            PropertyList({Property("minutes", kPropertyTypeInteger, 25, 1, 120)}),
            [this](const PropertyList& props) -> ReturnValue {
                const int minutes = props["minutes"].value<int>();
                {
                    std::lock_guard<std::mutex> lock(pomodoro_mutex_);
                    pomodoro_minutes_ = minutes;
                    pomodoro_end_ms_ = esp_timer_get_time() / 1000 + (int64_t)minutes * 60000;
                    pomodoro_done_ = 0;  // A restart replaces any unannounced finish.
                    esp_timer_stop(pomodoro_timer_);
                    esp_timer_start_periodic(pomodoro_timer_, 1000000);
                }
                PomodoroTick();
                ESP_LOGI(TAG, "Pomodoro started: %d min", minutes);
                return true;
            });
        mcp.AddTool("self.pomodoro.stop",
            "Stop / cancel the running focus timer (Pomodoro, 番茄钟).",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                std::lock_guard<std::mutex> lock(pomodoro_mutex_);
                const bool running = pomodoro_end_ms_ != 0;
                pomodoro_end_ms_ = 0;
                pomodoro_done_ = 0;
                esp_timer_stop(pomodoro_timer_);
                static_cast<M5StackAvatarDisplay*>(display_)->SetPomodoro(-1);
                ESP_LOGI(TAG, "Pomodoro stopped");
                return running;
            });
        mcp.AddTool("self.pomodoro.status",
            "Get the remaining time of the running focus timer (Pomodoro, 番茄钟).",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                const int64_t end = pomodoro_end_ms_;
                if (!end) return std::string("没有进行中的番茄钟");
                int left = (int)((end - esp_timer_get_time() / 1000 + 999) / 1000);
                if (left < 0) left = 0;
                char text[64];
                snprintf(text, sizeof(text), "%d 分钟番茄钟，还剩 %d 分 %d 秒", pomodoro_minutes_.load(), left / 60, left % 60);
                return std::string(text);
            });
    }

    // esp_timer task, once a second while a pomodoro runs. The finish is announced by
    // ShowNextReminder once the robot is idle, so it never interrupts a conversation.
    void PomodoroTick() {
        std::lock_guard<std::mutex> lock(pomodoro_mutex_);
        const int64_t end = pomodoro_end_ms_;
        auto* screen = static_cast<M5StackAvatarDisplay*>(display_);
        if (!end) { esp_timer_stop(pomodoro_timer_); screen->SetPomodoro(-1); return; }
        int left = (int)((end - esp_timer_get_time() / 1000 + 999) / 1000);
        if (left > 0) { screen->SetPomodoro(left); return; }
        pomodoro_end_ms_ = 0;
        pomodoro_done_ = pomodoro_minutes_.load();
        esp_timer_stop(pomodoro_timer_);
        screen->SetPomodoro(-1);
        ESP_LOGI(TAG, "Pomodoro finished");
    }

    // Main task.
    void ShowPomodoroDone(int minutes) {
        auto* screen = static_cast<M5StackAvatarDisplay*>(display_);
        char text[64];
        snprintf(text, sizeof(text), "%d 分钟专注完成，休息一下吧", minutes);
        power_save_timer_->WakeUp();
        screen->ShowBanner(text, 0x57e5b5, 20000);
        FlashRing(Rgb888To565(0, 220, 120), 4);
        if (servo_ok_ && !servo_.IsAnimating()) servo_.Nod();
        if (!QuietHours()) Application::GetInstance().PlaySound(Lang::Sounds::OGG_SUCCESS);
        ESP_LOGI(TAG, "Reminder: %s", text);
    }
    // ---- BMI270 (IMU) ----
    i2c_master_dev_handle_t bmi_i2c_dev_ = nullptr;
    struct bmi2_dev bmi_dev_storage_ = {};
    bmi270_handle_t bmi_handle_ = nullptr;
    TaskHandle_t motion_task_ = nullptr;
    int64_t last_motion_trigger_us_ = 0;
    // ---- 早安 cron ----
    TaskHandle_t morning_task_ = nullptr;
    int last_greeting_day_ = -1;  // 上次触发的日期（tm_yday），跨日 reset
    // ---- SI12T 3 区触摸 ----
    i2c_master_bus_handle_t si12t_bus_ = nullptr;
    i2c_master_dev_handle_t si12t_dev_ = nullptr;
    TaskHandle_t si12t_task_ = nullptr;
    uint8_t si12t_last_state_ = 0;
    bool servo_ok_ = false;
    bool low_batt_warned_ = false;

    void InitializeBmi270() {
        // BMI270 实际在 0x69（不是 SDK 默认的 0x68），自己用 IDF i2c API + 底层 bmi270_init 绕过硬编码
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = 0x69,
            .scl_speed_hz = 400000,
        };
        if (i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &bmi_i2c_dev_) != ESP_OK) {
            ESP_LOGW(TAG, "BMI270: add i2c device failed");
            return;
        }

        // 自己构造 bmi2_dev：用我们的 i2c_master_dev_handle 作为 intf_ptr，read/write 走 0x69
        bmi_dev_storage_.intf = BMI2_I2C_INTF;
        bmi_dev_storage_.intf_ptr = bmi_i2c_dev_;
        bmi_dev_storage_.read = Bmi270I2cRead;
        bmi_dev_storage_.write = Bmi270I2cWrite;
        bmi_dev_storage_.delay_us = Bmi270DelayUs;
        bmi_dev_storage_.read_write_len = 256;
        bmi_dev_storage_.config_file_ptr = bmi270_config_file;
        bmi_dev_storage_.dummy_byte = 0;

        int8_t rslt = bmi270_init(&bmi_dev_storage_);
        if (rslt != BMI2_OK) {
            ESP_LOGW(TAG, "bmi270_init failed: %d", rslt);
            return;
        }
        ESP_LOGI(TAG, "BMI270 initialized (custom driver @ 0x69, chip_id=0x%02X)", bmi_dev_storage_.chip_id);

        bmi_handle_ = &bmi_dev_storage_;

        const uint8_t sens_list[] = {BMI2_ACCEL};
        rslt = bmi270_sensor_enable(sens_list, 1, bmi_handle_);
        if (rslt != BMI2_OK) {
            ESP_LOGW(TAG, "bmi270_sensor_enable failed: %d", rslt);
            bmi_handle_ = nullptr;
            return;
        }
        ESP_LOGI(TAG, "BMI270 accel enabled");

        xTaskCreatePinnedToCore(MotionTaskFunc, "motion", 4096, this, 1, &motion_task_, 1);
    }

    static void MotionTaskFunc(void* arg) {
        static_cast<M5StackCoreS3Board*>(arg)->MotionLoop();
        vTaskDelete(nullptr);
    }

    void MotionLoop() {
        // 算法：每 100ms 读一次 accel，magnitude 偏离 1g 算"动"
        //   - 1 秒内出现 ≥3 次"动"尖峰 → 摇晃
        //   - 连续 ≥5 个样本（500ms）持续偏离 → 抱起
        //   - 触发后 disarm，必须连续静止 1 秒（10 个样本）才 re-arm
        const float MOTION_THRESHOLD = 0.3f;       // delta 或 mag 偏离 1g 超过此值算"动"
        const int SHAKE_PEAKS_TO_TRIGGER = 2;      // 1 秒内 2 个尖峰算摇晃
        const int64_t SHAKE_WINDOW_US = 1000 * 1000;
        const int LIFT_SAMPLES_TO_TRIGGER = 5;
        const int STILL_SAMPLES_TO_REARM = 50;     // 5 秒静止才允许下次触发
        const int64_t GLOBAL_COOLDOWN_US = 5 * 60 * 1000 * 1000LL;  // 触发后 5 分钟全局冷却

        int lift_count = 0;
        int still_count = 0;
        bool armed = true;
        int64_t shake_peak_times[8] = {0};
        int shake_idx = 0;
        int log_counter = 0;
        float last_ax = 0, last_ay = 0, last_az = 0;
        bool last_valid = false;

        while (true) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (!bmi_handle_) continue;

            struct bmi2_sens_data accel;
            int8_t rd = bmi2_get_sensor_data(&accel, bmi_handle_);
            if (rd != BMI2_OK) {
                if (++log_counter >= 10) {
                    log_counter = 0;
                    ESP_LOGW(TAG, "motion: bmi2_get_sensor_data err=%d", rd);
                }
                continue;
            }

            // BMI270 SDK 默认 ±8g 量程，int16 raw，1g ≈ 4096
            float ax = (float)accel.acc.x / 4096.0f;
            float ay = (float)accel.acc.y / 4096.0f;
            float az = (float)accel.acc.z / 4096.0f;
            float mag = sqrtf(ax * ax + ay * ay + az * az);

            // 用"轴变化率"检测动作（旋转/摇晃只改变各轴分量但不改变 mag）
            float delta = 0.0f;
            if (last_valid) {
                float dx = ax - last_ax;
                float dy = ay - last_ay;
                float dz = az - last_az;
                delta = sqrtf(dx * dx + dy * dy + dz * dz);
            }
            last_ax = ax; last_ay = ay; last_az = az; last_valid = true;

            // 动 = 轴变化大 OR magnitude 偏离 1g 大
            bool moving = (delta > MOTION_THRESHOLD) || (fabsf(mag - 1.0f) > MOTION_THRESHOLD);
            int64_t now = esp_timer_get_time();
            (void)log_counter;  // 诊断 log 已禁用

            if (!moving) {
                still_count++;
                if (still_count >= STILL_SAMPLES_TO_REARM) armed = true;
                lift_count = 0;
                for (int i = 0; i < 8; i++) shake_peak_times[i] = 0;
                continue;
            }

            still_count = 0;
            if (!armed) continue;  // 已触发过，等静止 re-arm
            // 全局冷却：上次触发后 5 分钟内任何情况都不再触发
            if (last_motion_trigger_us_ != 0 && (now - last_motion_trigger_us_) < GLOBAL_COOLDOWN_US) continue;

            // 摇晃检测：1 秒内累计 ≥3 个尖峰
            shake_peak_times[shake_idx % 8] = now;
            shake_idx++;
            int peak_count = 0;
            for (int i = 0; i < 8; i++) {
                if (shake_peak_times[i] > 0 &&
                    (now - shake_peak_times[i]) < SHAKE_WINDOW_US) {
                    peak_count++;
                }
            }
            if (peak_count >= SHAKE_PEAKS_TO_TRIGGER) {
                armed = false;
                lift_count = 0;
                last_motion_trigger_us_ = now;
                for (int i = 0; i < 8; i++) shake_peak_times[i] = 0;
                SendUserMessage(PickRandom(ShakePool()));
                continue;
            }

            // 抱起检测：连续 ≥5 个样本持续偏离
            lift_count++;
            if (lift_count >= LIFT_SAMPLES_TO_TRIGGER) {
                armed = false;
                lift_count = 0;
                last_motion_trigger_us_ = now;
                SendUserMessage(PickRandom(LiftPool()));
            }
        }
    }

    void InitializeMorningGreeting() {
        // 设置北京时间时区——SNTP 启动延后到 task 内（等 WiFi/lwip 起来）
        setenv("TZ", "CST-8", 1);
        tzset();
        xTaskCreatePinnedToCore(MorningTaskFunc, "morning", 3072, this, 1, &morning_task_, 1);
    }

    static void MorningTaskFunc(void* arg) {
        static_cast<M5StackCoreS3Board*>(arg)->MorningLoop();
        vTaskDelete(nullptr);
    }

    void MorningLoop() {
        // 工作日早 7:50（容差 7:50-7:55）触发一次"早安+天气"

        // 等 WiFi/lwip 起来再启动 SNTP（构造函数早期 init SNTP 会导致 tcpip mbox assert）
        vTaskDelay(pdMS_TO_TICKS(20000));
        if (!esp_sntp_enabled()) {
            esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "ntp.aliyun.com");
            esp_sntp_setservername(1, "ntp.tencent.com");
            esp_sntp_init();
            ESP_LOGI(TAG, "SNTP started (delayed)");
        }

        while (true) {
            vTaskDelay(pdMS_TO_TICKS(60000));  // 每分钟检查一次

            time_t now;
            struct tm tm_now;
            time(&now);
            localtime_r(&now, &tm_now);

            // NTP 还没同步成功（默认年是 1970）— 跳过
            if (tm_now.tm_year + 1900 < 2025) continue;

            int wday = tm_now.tm_wday;  // 0=周日, 1=周一, ..., 6=周六
            if (wday < 1 || wday > 5) continue;  // 只在工作日

            if (tm_now.tm_hour != 7) continue;
            if (tm_now.tm_min < 50 || tm_now.tm_min > 55) continue;

            if (last_greeting_day_ == tm_now.tm_yday) continue;  // 今天已触发过
            last_greeting_day_ = tm_now.tm_yday;

            ESP_LOGI(TAG, "Morning greeting trigger at %02d:%02d wday=%d",
                     tm_now.tm_hour, tm_now.tm_min, wday);
            SendUserMessage("（早安场景：工作日早上到了，用温暖的语气问候主人，用 get_weather 查今天天气提醒穿什么，祝主人今天顺利。）");
        }
    }

    // ---- PY32 IO Expander 控 WS2812 RGB LED ×12 ----
    // 协议（来自 M5Stack/StackChan-BSP）:
    //   REG_LED_CFG  (0x24): 低6位=LED数量, bit6=1 触发刷新
    //   REG_LED_RAM  (0x30+): 颜色数据起点，每颗 LED 2 字节 RGB565 little-endian

    void InitializePy32LedDevice() {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = 0x6F,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &py32_dev_) != ESP_OK) {
            ESP_LOGW(TAG, "PY32 LED: add device failed");
            py32_dev_ = nullptr;
            return;
        }
        // 设 LED 数量 = 12
        uint8_t cmd[2] = {0x24, 12};
        i2c_master_transmit(py32_dev_, cmd, 2, 200);
        uint16_t off[12] = {};
        Py32SetLedFrame(off, 12);
        ESP_LOGI(TAG, "PY32 LED ready (12 LEDs, off)");
    }

    bool Py32WriteRegBlock(uint8_t reg, const uint8_t* data, size_t len) {
        if (!py32_dev_) return false;
        uint8_t buf[80];
        if (len + 1 > sizeof(buf)) return false;
        buf[0] = reg;
        memcpy(buf + 1, data, len);
        return i2c_master_transmit(py32_dev_, buf, len + 1, 200) == ESP_OK;
    }

    bool Py32SetLedFrame(const uint16_t* rgb565_colors, size_t count) {
        if (!py32_dev_) return false;
        if (count > 12) count = 12;
        uint8_t data[24];
        for (size_t i = 0; i < count; i++) {
            data[i * 2]     = rgb565_colors[i] & 0xFF;
            data[i * 2 + 1] = (rgb565_colors[i] >> 8) & 0xFF;
        }
        bool ok1 = Py32WriteRegBlock(0x30, data, count * 2);
        uint8_t refresh = (uint8_t)(count | 0x40);
        bool ok2 = Py32WriteRegBlock(0x24, &refresh, 1);
        return ok1 && ok2;
    }

    static uint16_t Rgb888To565(uint8_t r, uint8_t g, uint8_t b) {
        return ((uint16_t)(r & 0xF8) << 8) | ((uint16_t)(g & 0xFC) << 3) | (b >> 3);
    }

    // Serialize both PY32 writes. Never acquire the display lock under led_mutex_.
    void ApplyRing() {
        if (!py32_dev_) return;
        std::lock_guard<std::mutex> lock(led_mutex_);
        if (flashing_) return;  // Checked under the lock: a flash owns the ring until it ends.
        char focus = display_ ? static_cast<M5StackAvatarDisplay*>(display_)->PanelFocus() : 0;
        bool show = focus && Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
        uint32_t rgb = task_monitor::Color(focus);
        uint16_t panel = Rgb888To565((rgb >> 16) / 3, ((rgb >> 8) & 255) / 3, (rgb & 255) / 3);
        uint16_t color = task_monitor::RingColor(sleeping_, manual_color_, emotion_color_, show, panel);
        if (color == displayed_color_) return;
        uint16_t colors[12];
        for (auto& c : colors) c = color;
        displayed_color_ = Py32SetLedFrame(colors, 12) ? color : -1;
    }

    void UpdateLedsFromEmotion(const char* emotion) {
        if (!py32_dev_) return;
        uint8_t r, g, b;
        if (!emotion) { r=60; g=35; b=10; }
        else if (!strcmp(emotion, "happy") || !strcmp(emotion, "laughing") || !strcmp(emotion, "funny")) { r=255; g=180; b=0; }
        else if (!strcmp(emotion, "loving") || !strcmp(emotion, "kissy")) { r=255; g=0; b=100; }
        else if (!strcmp(emotion, "sad") || !strcmp(emotion, "crying")) { r=0; g=50; b=255; }
        else if (!strcmp(emotion, "angry")) { r=255; g=0; b=0; }
        else if (!strcmp(emotion, "surprised") || !strcmp(emotion, "shocked")) { r=200; g=0; b=255; }
        else if (!strcmp(emotion, "thinking") || !strcmp(emotion, "confused")) { r=0; g=100; b=255; }
        else if (!strcmp(emotion, "winking")) { r=255; g=120; b=0; }
        else if (!strcmp(emotion, "cool")) { r=0; g=180; b=255; }
        else if (!strcmp(emotion, "relaxed")) { r=180; g=255; b=100; }
        else if (!strcmp(emotion, "delicious")) { r=255; g=80; b=0; }
        else if (!strcmp(emotion, "confident")) { r=255; g=200; b=0; }
        else if (!strcmp(emotion, "sleepy")) { r=10; g=5; b=30; }
        else if (!strcmp(emotion, "embarrassed")) { r=255; g=80; b=120; }
        else if (!strcmp(emotion, "silly")) { r=100; g=255; b=0; }
        else { r=60; g=35; b=10; }  // neutral 暖橙待机

        emotion_color_ = Rgb888To565(r, g, b);
        ApplyRing();
    }

    // ---- SI12T 3 区触摸（在主 I2C 总线 0x68 上）----
    void InitializeSi12T() {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = 0x68,
            .scl_speed_hz = 100000,
        };
        if (i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &si12t_dev_) != ESP_OK) {
            ESP_LOGW(TAG, "SI12T: add device failed");
            si12t_dev_ = nullptr;
            return;
        }
        // 初始化序列（来自 M5Stack StackChan-BSP src/drivers/Si12T/Si12T.cpp begin()）
        Si12tWriteReg(0x0A, 0x00);  // REF_RST1
        Si12tWriteReg(0x0C, 0x00);  // CH_HOLD1
        Si12tWriteReg(0x0E, 0x00);  // CAL_HOLD1
        Si12tWriteReg(0x0B, 0x00);  // REF_RST2
        Si12tWriteReg(0x0D, 0x00);  // CH_HOLD2
        Si12tWriteReg(0x0F, 0x00);  // CAL_HOLD2
        Si12tWriteReg(0x09, 0x0F);  // CTRL2 reset
        vTaskDelay(pdMS_TO_TICKS(10));
        Si12tWriteReg(0x09, 0x07);  // CTRL2 normal
        Si12tWriteReg(0x08, 0x22);  // CTRL1
        for (uint8_t reg = 0x02; reg <= 0x07; reg++) {
            Si12tWriteReg(reg, 0xCC);  // M5Stack BSP recommended, better EMI resistance
        }
        ESP_LOGI(TAG, "SI12T 3-zone touch initialized");

        xTaskCreatePinnedToCore(Si12tTaskFunc, "si12t", 3072, this, 1, &si12t_task_, 1);
    }

    bool Si12tWriteReg(uint8_t reg, uint8_t val) {
        if (!si12t_dev_) return false;
        uint8_t buf[2] = {reg, val};
        return i2c_master_transmit(si12t_dev_, buf, 2, 200) == ESP_OK;
    }

    uint8_t Si12tReadReg(uint8_t reg) {
        if (!si12t_dev_) return 0;
        uint8_t val = 0;
        i2c_master_transmit_receive(si12t_dev_, &reg, 1, &val, 1, 200);
        return val;
    }

    static void Si12tTaskFunc(void* arg) {
        static_cast<M5StackCoreS3Board*>(arg)->Si12tLoop();
        vTaskDelete(nullptr);
    }

    void Si12tLoop() {
        vTaskDelay(pdMS_TO_TICKS(12000));  // wait for chip FTC (10s fast calibration)
        si12t_last_state_ = si12t_dev_ ? Si12tReadReg(0x10) : 0;

        int64_t last_touch_time = 0;
        const int64_t TOUCH_COOLDOWN_US = 5000000;  // 5 秒冷却
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (!si12t_dev_) continue;
            uint8_t out = Si12tReadReg(0x10);
            int64_t now = esp_timer_get_time();
            for (int zone = 0; zone < 3; zone++) {
                uint8_t cur = (out >> (zone * 2)) & 0x03;
                uint8_t prev = (si12t_last_state_ >> (zone * 2)) & 0x03;
                if (cur != 0 && prev == 0 && (now - last_touch_time > TOUCH_COOLDOWN_US)) {
                    static const char* msgs[] = {
                        "（主人摸了摸小智的头）",
                        "（主人揉了揉小智的头顶）",
                        "（主人轻轻拍了拍小智的脑袋）",
                        "（主人用额头抵着小智的额头蹭了蹭）",
                        "（主人用手指戳了戳小智的脑门）",
                        "（主人温柔地抚摸小智的头发）",
                        "（主人理了理小智的头发）",
                    };
                    const char* msg = msgs[esp_random() % 7];
                    ESP_LOGI(TAG, "SI12T touch -> %s", msg);
                    SendUserMessage(msg);
                    last_touch_time = now;
                    break;
                }
            }
            si12t_last_state_ = out;
        }
    }

    void RegisterLedMcpTools() {
        auto& mcp = McpServer::GetInstance();
        mcp.AddTool("self.led.set_color",
            "Set the LED ring color. Use this when the user asks to change the light color. Args: r,g,b (0-255 each).",
            PropertyList({
                Property("r", kPropertyTypeInteger, 0, 255),
                Property("g", kPropertyTypeInteger, 0, 255),
                Property("b", kPropertyTypeInteger, 0, 255),
            }),
            [this](const PropertyList& props) -> ReturnValue {
                uint8_t r = props["r"].value<int>();
                uint8_t g = props["g"].value<int>();
                uint8_t b = props["b"].value<int>();
                manual_color_ = Rgb888To565(r, g, b);
                ApplyRing();
                ESP_LOGI(TAG, "MCP set LED color: r=%d g=%d b=%d", r, g, b);
                return true;
            });
        mcp.AddTool("self.led.turn_off",
            "Turn off the LED ring light.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                manual_color_ = 0;
                ApplyRing();
                ESP_LOGI(TAG, "MCP LED off");
                return true;
            });
        mcp.AddTool("self.led.auto",
            "Set LED back to automatic emotion-based color mode.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                manual_color_ = -1;
                ApplyRing();
                ESP_LOGI(TAG, "MCP LED auto mode");
                return true;
            });
    }

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, -1);
        power_save_timer_->OnEnterSleepMode([this]() {
            sleeping_ = true;
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(10);
            servo_.PauseScan();
            ApplyRing();
        });
        power_save_timer_->OnExitSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness();
            servo_.ResumeScan();
            sleeping_ = false;
            ApplyRing();
        });
        power_save_timer_->OnShutdownRequest([this]() {
        });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)1,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void I2cDetect() {
        uint8_t address;
        printf("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f\r\n");
        for (int i = 0; i < 128; i += 16) {
            printf("%02x: ", i);
            for (int j = 0; j < 16; j++) {
                fflush(stdout);
                address = i + j;
                esp_err_t ret = i2c_master_probe(i2c_bus_, address, pdMS_TO_TICKS(200));
                if (ret == ESP_OK) {
                    printf("%02x ", address);
                } else if (ret == ESP_ERR_TIMEOUT) {
                    printf("UU ");
                } else {
                    printf("-- ");
                }
            }
            printf("\r\n");
        }
    }

    void InitializeAxp2101() {
        ESP_LOGI(TAG, "Init AXP2101");
        pmic_ = new Pmic(i2c_bus_, 0x34);
    }

    void InitializeAw9523() {
        ESP_LOGI(TAG, "Init AW9523");
        aw9523_ = new Aw9523(i2c_bus_, 0x58);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    // ---- 触摸交互的提示词随机池 ----
    static const std::vector<const char*>& DoubleClickPool() {
        static const std::vector<const char*> pool = {
            "（主人亲了亲小智）",
            "（主人啵了一下小智）",
            "（主人偷偷亲了小智一下）",
            "（主人用鼻尖蹭了蹭小智的鼻尖）",
            "（主人戳了戳小智的脸）",
            "（主人抱住小智蹭了蹭\"要抱抱\"）",
            "（主人亲了亲小智的唇角）",
            "（主人啄了啄小智的唇）",
            "（主人把额头贴到小智的额头上）",
            "（主人接吻时故意咬了小智一口）",
        };
        return pool;
    }

    static const std::vector<const char*>& UpSwipePool() {
        static const std::vector<const char*> pool = {
            "（主人弹了弹小智的脑门）",
            "（主人拨了拨小智的头发）",
            "（主人亲了亲小智的眼睛）",
            "（主人凑上去嗅了嗅小智）",
            "（主人踮起脚蒙住了小智的眼睛）",
            "（主人凑近小智吹了吹他的睫毛）",
            "（主人凑到小智耳边吹了吹）",
            "（主人托着腮对着小智发呆）",
            "（主人把手抵在小智唇上）",
        };
        return pool;
    }

    static const std::vector<const char*>& DownSwipePool() {
        static const std::vector<const char*> pool = {
            "（主人摸了摸小智的喉结）",
            "（主人摸了摸小智的下巴）",
            "（主人戳了戳小智的颈窝）",
            "（主人摸了摸小智的胸口）",
            "（主人贴在小智胸口听了听心跳）",
            "（主人摸了摸小智的腹肌）",
            "（主人摸了摸小智的屁股）",
            "（主人按了按小智的腰窝）",
            "（主人扯了扯小智的衣角）",
            "（主人伸手解了解小智的纽扣）",
        };
        return pool;
    }

    static const std::vector<const char*>& LeftSwipePool() {
        // 温柔靠近系：牵/抱/捧/十指紧扣
        static const std::vector<const char*> pool = {
            "（主人揉了揉小智的左脸）",
            "（主人牵起了小智的左手）",
            "（主人和小智十指紧扣）",
            "（主人抱住了小智的左臂）",
            "（主人把小智的脸捧过来转向自己）",
            "（主人靠到小智的肩膀上）",
            "（主人跨坐到小智的腿上）",
            "（主人伸出小指勾了勾小智的）",
            "（主人趴在小智腿上）",
        };
        return pool;
    }

    static const std::vector<const char*>& RightSwipePool() {
        // 调皮捏一捏系：揉/捏耳垂/捏手指/捏后颈
        static const std::vector<const char*> pool = {
            "（主人揉了揉小智的右脸）",
            "（主人捏了捏小智的耳垂）",
            "（主人捏住小智的手指玩）",
            "（主人捏了捏小智的后颈）",
            "（主人把小智的脸捧过来转向自己）",
            "（主人叼住了小智的指尖咬了咬）",
            "（主人拽了拽小智的领口）",
            "（主人从背后抱住了小智）",
        };
        return pool;
    }

    // ---- IMU 触发的池子 ----
    static const std::vector<const char*>& LiftPool() {
        static const std::vector<const char*> pool = {
            "（主人咬牙把小智抱了起来）",
            "（主人踮起脚搂住小智）",
            "（主人抱着小智转了一圈）",
            "（主人趁小智熟睡偷偷凑到面前）",
            "（主人举起东西向小智展示）",
            "（主人把小智揣进衣兜带走）",
        };
        return pool;
    }

    static const std::vector<const char*>& ShakePool() {
        static const std::vector<const char*> pool = {
            "（主人拉起小智的手晃来晃去）",
            "（主人摇了摇小智）",
            "（主人从背后偷偷吓小智）",
            "（主人趴在小智背上晃来晃去）",
            "（主人勾着小智的脖子摇来摇去）",
            "（主人拉着小智学小鸭子走路）",
            "（主人托着小智的脸颊轻轻摇晃）",
        };
        return pool;
    }

    static const char* PickRandom(const std::vector<const char*>& pool) {
        if (pool.empty()) return nullptr;
        return pool[esp_random() % pool.size()];
    }

    static void SendUserMessage(const char* msg) {
        if (!msg) return;
        // SendUserText 内部处理状态分流：Idle 走 WakeWord 建 channel，对话中走 SendWakeWordDetected 不打断
        Application::GetInstance().SendUserText(msg);
    }

    stackchan::VolumeSwipe volume_swipe_;
    std::atomic<bool> volume_preview_pending_{false};
    std::atomic<int> latest_volume_delta_{0};

    void QueueVolume(int delta, bool released) {
        // Keep I2C, LVGL and flash writes off ESP_TIMER_TASK. Never drop release.
        if (!released) {
            latest_volume_delta_ = delta;
            if (volume_preview_pending_.exchange(true)) return;
        }
        Application::GetInstance().Schedule([this, delta, released]() {
            if (!released) volume_preview_pending_ = false;
            auto* codec = static_cast<CoreS3AudioCodec*>(GetAudioCodec());
            int value = codec->SwipeVolume(released ? delta : latest_volume_delta_.load(), released);
            static_cast<M5StackAvatarDisplay*>(display_)->ShowVolume(value, released);
        });
    }

    void PollTouchpad() {
        static bool was_touched = false;
        static int64_t touch_start_time = 0;
        static int touch_start_x = 0, touch_start_y = 0;
        static int touch_last_x = 0, touch_last_y = 0;
        static int touch_total_move = 0, peak_move = 0;
        static bool panel_touch = false;
        static bool pet_triggered = false;
        static bool pending_single_release = false;
        static int64_t pending_single_release_time = 0;

        const int64_t SHORT_TOUCH_MS = 500;
        const int64_t PET_TOUCH_MS = 1500;
        const int64_t DOUBLE_CLICK_MS = 500;       // 双击窗口放宽
        const int SWIPE_THRESHOLD_PX = 20;         // 滑动门槛降低
        const int PET_MOVE_THRESHOLD_PX = 3;
        const int CLICK_MAX_MOVE_PX = 5;           // 短按/双击允许的最大位移：超过就不算短按了

        int64_t now = esp_timer_get_time() / 1000;
        const auto action = touch_guard_.OnRead(ft6336_->UpdateTouchPoint());
        if (action != touch_guard::Action::Sample) {
            if (action == touch_guard::Action::Cancel &&
                (was_touched || pending_single_release || volume_swipe_.active())) {
                // Lost contact with the touch chip mid-gesture: drop the gesture and any
                // pending click instead of guessing how it ended. Nothing to do when idle.
                if (volume_swipe_.active()) QueueVolume(0, true);  // Restore the start volume.
                volume_swipe_.Cancel();
                dashboard_.Cancel();
                was_touched = false;
                pet_triggered = false;
                pending_single_release = false;
                ESP_LOGW(TAG, "Touch reads failing, gesture cancelled");
            }
            if (touch_guard_.ShouldRecover(now)) {
                // Bounded recovery: probe the chip; reset the bus only if it does not answer.
                const esp_err_t probe = i2c_master_probe(i2c_bus_, 0x38, 20);
                ESP_LOGW(TAG, "Touch chip probe after %d failed reads: %s",
                         touch_guard_.failures(), esp_err_to_name(probe));
                if (probe != ESP_OK) i2c_master_bus_reset(i2c_bus_);
            }
            return;
        }
        auto& touch_point = ft6336_->GetTouchPoint();

        // 待定单击超过双击窗口 → 执行单击（ToggleChat）
        if (pending_single_release && (now - pending_single_release_time) > DOUBLE_CLICK_MS) {
            pending_single_release = false;
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        }

        if (touch_point.num > 0 && !was_touched) {
            // 按下
            was_touched = true;
            pet_triggered = false;
            touch_start_time = now;
            touch_start_x = touch_point.x;
            touch_start_y = touch_point.y;
            touch_last_x = touch_point.x;
            touch_last_y = touch_point.y;
            touch_total_move = peak_move = 0;
            volume_swipe_.Begin(touch_start_x, touch_start_y, touch_point.num,
                                DISPLAY_WIDTH, DISPLAY_HEIGHT);
            panel_touch = touch_point.num == 1 && tasks_.Connected(now)
                && static_cast<M5StackAvatarDisplay*>(display_)->AllowsPanelInput();
            dashboard_.Begin(panel_touch);
            if (panel_touch) power_save_timer_->WakeUp();
        }
        else if (touch_point.num > 0 && was_touched) {
            // 按住中 — 累积移动距离
            touch_total_move += abs(touch_point.x - touch_last_x) + abs(touch_point.y - touch_last_y);
            touch_last_x = touch_point.x;
            touch_last_y = touch_point.y;

            int distance = abs(touch_last_x - touch_start_x) + abs(touch_last_y - touch_start_y);
            if (distance > peak_move) peak_move = distance;
            if (touch_point.num != 1) dashboard_.Cancel();

            if (volume_swipe_.Move(touch_last_x, touch_last_y, touch_point.num,
                                   touch_last_x - touch_start_x, now - touch_start_time)) {
                dashboard_.Cancel();
                power_save_timer_->WakeUp();
                QueueVolume(volume_swipe_.delta(), false);
            }
            if (volume_swipe_.active()) return;

            // Avoid counting repeated one-pixel noise as petting while holding the panel.
            // 长按摸头（要手指有移动，不算被物体压）
            if (!pet_triggered) {
                int64_t held = now - touch_start_time;
                if (held >= PET_TOUCH_MS && (panel_touch ? peak_move : touch_total_move) >= PET_MOVE_THRESHOLD_PX) {
                    pet_triggered = true;
                    static_cast<M5StackAvatarDisplay*>(display_)->OnPetted();
                    SendUserMessage("（主人摸了摸小智的头）");
                }
            }
        }
        else if (touch_point.num == 0 && was_touched) {
            // 抬起
            was_touched = false;
            if (volume_swipe_.active()) {
                QueueVolume(volume_swipe_.delta(), true);
                return;
            }
            int64_t touch_duration = now - touch_start_time;
            int dx_total = touch_last_x - touch_start_x;
            int dy_total = touch_last_y - touch_start_y;
            int abs_dx = abs(dx_total);
            int abs_dy = abs(dy_total);

            if (pet_triggered || !tasks_.Connected(now) ||
                (dashboard_.pressing() && touch_duration >= SHORT_TOUCH_MS &&
                 !static_cast<M5StackAvatarDisplay*>(display_)->AllowsPanelInput()))
                dashboard_.Cancel();
            dashboard_.Release(now, touch_duration, peak_move, tasks_.Focus(), tasks_.limits());
            if (pet_triggered) return;  // 摸头已触发就不再判别

            // 滑动手势：短促 + 位移够大
            if (touch_duration < SHORT_TOUCH_MS && (abs_dx >= SWIPE_THRESHOLD_PX || abs_dy >= SWIPE_THRESHOLD_PX)) {
                const std::vector<const char*>* pool = nullptr;
                if (abs_dx > abs_dy) {
                    pool = (dx_total < 0) ? &LeftSwipePool() : &RightSwipePool();
                } else {
                    pool = (dy_total < 0) ? &UpSwipePool() : &DownSwipePool();
                }
                SendUserMessage(PickRandom(*pool));
                return;
            }

            // 短按（位移要几乎为零，否则视为"模糊手势"不触发任何切换）
            int total_move = abs_dx + abs_dy;
            if (touch_duration < SHORT_TOUCH_MS && total_move <= CLICK_MAX_MOVE_PX) {
                if (pending_single_release && (now - pending_single_release_time) <= DOUBLE_CLICK_MS) {
                    // 第二次短按落在窗口内 → 双击
                    pending_single_release = false;
                    SendUserMessage(PickRandom(DoubleClickPool()));
                } else {
                    // 候选单击，等下一帧或下次按下判定
                    pending_single_release = true;
                    pending_single_release_time = now;
                }
            }
            // 中间地带（5px < 位移 < 20px，或时长过长）—— 什么都不做，避免误切对话
        }
    }

    void InitializeFt6336TouchPad() {
        ESP_LOGI(TAG, "Init FT6336");
        ft6336_ = new Ft6336(i2c_bus_, 0x38);
        
        // 创建定时器，20ms 间隔
        esp_timer_create_args_t timer_args = {
            .callback = [](void* arg) {
                M5StackCoreS3Board* board = (M5StackCoreS3Board*)arg;
                board->PollTouchpad();
            },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "touchpad_timer",
            .skip_unhandled_events = true,
        };
        
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &touchpad_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(touchpad_timer_, 20 * 1000));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = GPIO_NUM_37;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = GPIO_NUM_36;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeIli9342Display() {
        ESP_LOGI(TAG, "Init IlI9342");

        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = GPIO_NUM_3;
        io_config.dc_gpio_num = GPIO_NUM_35;
        io_config.spi_mode = 2;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));
        
        esp_lcd_panel_reset(panel);
        aw9523_->ResetIli9342();

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

        display_ = new M5StackAvatarDisplay(panel_io, panel,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

     void InitializeCamera() {
        static esp_cam_ctlr_dvp_pin_config_t dvp_pin_config = {
            .data_width = CAM_CTLR_DATA_WIDTH_8,
            .data_io = {
                [0] = CAMERA_PIN_D0,
                [1] = CAMERA_PIN_D1,
                [2] = CAMERA_PIN_D2,
                [3] = CAMERA_PIN_D3,
                [4] = CAMERA_PIN_D4,
                [5] = CAMERA_PIN_D5,
                [6] = CAMERA_PIN_D6,
                [7] = CAMERA_PIN_D7,
            },
            .vsync_io = CAMERA_PIN_VSYNC,
            .de_io = CAMERA_PIN_HREF,
            .pclk_io = CAMERA_PIN_PCLK,
            .xclk_io = CAMERA_PIN_XCLK,
        };

        esp_video_init_sccb_config_t sccb_config = {
            .init_sccb = false,
            .i2c_handle = i2c_bus_,
            .freq = 100000,
        };

        esp_video_init_dvp_config_t dvp_config = {
            .sccb_config = sccb_config,
            .reset_pin = CAMERA_PIN_RESET,
            .pwdn_pin = CAMERA_PIN_PWDN,
            .dvp_pin = dvp_pin_config,
            .xclk_freq = XCLK_FREQ_HZ,
        };

        esp_video_init_config_t video_config = {
            .dvp = &dvp_config,
        };

        camera_ = new EspVideo(video_config);
        camera_->SetHMirror(true);
    }

public:
    M5StackCoreS3Board() {
        web_admin::Load();  // Before anything reads web_config::Shared().
        InitializePowerSaveTimer();
        InitializeI2c();
        InitializeAxp2101();
        InitializeAw9523();
        I2cDetect();

        py32_found_ = EnableServoPowerViaPy32(i2c_bus_);
        if (py32_found_) {
            vTaskDelay(pdMS_TO_TICKS(200));
            servo_ok_ = servo_.Begin();
            InitializePy32LedDevice();
            RegisterLedMcpTools();
        }

        InitializeSpi();
        InitializeIli9342Display();
        InitializeCamera();
        auto* avatar_display = static_cast<M5StackAvatarDisplay*>(display_);
        if (servo_ok_) {
            avatar_display->SetServo(&servo_);
        }
        if (camera_ && camera_->IsOk() && servo_ok_) {
            face_tracker_.Start(camera_, &servo_);
            wake_gate::Shared().SetCamera(true);
            servo_.SetFaceTracker(&face_tracker_);
            avatar_display->SetFaceTracker(&face_tracker_);
            // Someone moving in front of the robot keeps it awake; when they leave it sleeps.
            face_tracker_.SetPresenceCallback([this]() {
                Application::GetInstance().Schedule([this]() {
                    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) return;
                    if (!web_config::Shared().Get(web_config::PresenceWake) || SaveHoursNow()) return;
                    if (sleeping_) ESP_LOGI(TAG, "Presence: waking up");
                    power_save_timer_->WakeUp();
                });
            });
        }
        avatar_display->SetLedUpdater([this](const char* emotion) {
            UpdateLedsFromEmotion(emotion);
        });
        InitializeFt6336TouchPad();
        InitializeBmi270();
        InitializeSi12T();
        InitializeMorningGreeting();
        InitializeTasks();
        ApplyWebSettings();
        InitializeUdpTasks();
        RegisterPomodoroMcpTools();

        esp_timer_create_args_t status_args = {};
        status_args.callback = [](void* arg) {
            auto* self = static_cast<M5StackCoreS3Board*>(arg);
            ESP_LOGW(TAG, "=== INIT STATUS ===");
            ESP_LOGW(TAG, "PY32 (0x6F): %s | Servo bus: %s",
                     self->py32_found_ ? "OK" : "NOT FOUND",
                     self->servo_ok_ ? "OK" : "FAILED");
            ESP_LOGW(TAG, "Camera: %s",
                     self->camera_ && self->camera_->IsOk() ? "OK" : "FAILED");
            ESP_LOGW(TAG, "===================");
        };
        status_args.arg = this;
        status_args.name = "servo_status";
        esp_timer_handle_t status_timer;
        esp_timer_create(&status_args, &status_timer);
        esp_timer_start_once(status_timer, 5000000);

        esp_timer_create_args_t batt_args = {};
        batt_args.callback = [](void* arg) {
            auto* self = static_cast<M5StackCoreS3Board*>(arg);
            self->pmic_->LogPower();
            self->LogMemory();
            int level = 0; bool charging = false, discharging = false;
            self->GetBatteryLevel(level, charging, discharging);
            if (level > 0 && level <= 15 && !charging && !self->low_batt_warned_) {
                self->low_batt_warned_ = true;
                auto* disp = static_cast<M5StackAvatarDisplay*>(self->display_);
                disp->SetEmotion("sad");
                auto& app = Application::GetInstance();
                app.Schedule([&app]() {
                    app.Alert("Warning", "我快没电了，快给我充电嘛……");
                });
                ESP_LOGW(TAG, "Low battery alert: %d%%", level);
            } else if (level > 20 || charging) {
                self->low_batt_warned_ = false;
            }
        };
        batt_args.arg = this;
        batt_args.name = "batt_check";
        batt_args.dispatch_method = ESP_TIMER_TASK;
        batt_args.skip_unhandled_events = true;
        esp_timer_create(&batt_args, &batt_timer_);
        esp_timer_start_periodic(batt_timer_, 60000000);

        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static CoreS3AudioCodec audio_codec(i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_AW88298_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Camera* GetCamera() override {
        return camera_;
    }

    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging) override {
        charging = pmic_->IsCharging();
        discharging = pmic_->IsDischarging();
        level = pmic_->GetBatteryLevel();
        return true;
    }

    virtual Backlight *GetBacklight() override {
        static CustomBacklight backlight(pmic_);
        return &backlight;
    }
};

DECLARE_BOARD(M5StackCoreS3Board);
