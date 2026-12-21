#pragma once

// Web admin page for 小花: http://<robot-ip>:8080/
// Reads need nothing; every change needs the 6-digit PIN that the robot shows on its own
// screen. Port 8080 (not 80) so it never collides with the Wi-Fi setup page, which can
// start at any time; the board also stops this server while that setup mode runs.
// The server task's stack lives in PSRAM so internal RAM is not touched. Flash access
// disables the cache, which a PSRAM-stack task must never do, so every NVS write is
// handed to the main task (Hooks::run_main).

#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <cJSON.h>

#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "settings.h"
#include "web_config.h"
#include "web_page.h"
#include "audio/wake_words/wake_gate.h"

namespace web_admin {

struct Hooks {
    std::function<void(cJSON* status)> fill_status;   // Adds live fields to `status`.
    std::function<void(int volume, int brightness)> set_output;  // -1 = leave as is.
    std::function<void(int* volume, int* brightness)> get_output;
    std::function<void()> applied;                    // Settings changed: re-read them.
    std::function<void(const std::string& pin)> show_pin;
    std::function<void()> reboot;
    std::function<void(std::function<void()>)> run_main;  // Runs a job on the main task.
};

inline constexpr char kNs[] = "xh_web";

// Loads saved values into web_config::Shared(); falls back to defaults if invalid.
inline void Load() {
    Settings s(kNs, false);
    int v[web_config::kCount];
    for (int i = 0; i < web_config::kCount; ++i)
        v[i] = s.GetInt(web_config::kFields[i].key, web_config::kFields[i].def);
    if (const char* why = web_config::Shared().Apply(v)) {
        ESP_LOGW("WebAdmin", "Saved settings invalid (%s), using defaults", why);
        web_config::Shared().Reset();
    }
}

class Server {
public:
    bool running() const { return handle_ != nullptr; }

    void Start(Hooks hooks) {
        if (handle_) return;
        hooks_ = std::move(hooks);
        LoadPin();
        httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
        cfg.server_port = 8080;
        cfg.ctrl_port = 32790;            // The setup page uses the default 32768.
        cfg.max_open_sockets = 2;         // lwIP has 10 sockets in total.
        cfg.backlog_conn = 2;
        cfg.lru_purge_enable = true;
        cfg.stack_size = 6144;
        cfg.task_priority = 2;            // Below audio and the main loop.
        cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        cfg.max_uri_handlers = 8;
        cfg.recv_wait_timeout = 5;
        cfg.send_wait_timeout = 5;
        if (httpd_start(&handle_, &cfg) != ESP_OK) {
            ESP_LOGW("WebAdmin", "Web admin unavailable");
            handle_ = nullptr;
            return;
        }
        routes_used_ = 0;
        Route("/", HTTP_GET, &Server::Page);
        Route("/api/state", HTTP_GET, &Server::State);
        Route("/api/settings", HTTP_POST, &Server::Save);
        Route("/api/pin", HTTP_POST, &Server::ShowPin);
        Route("/api/reboot", HTTP_POST, &Server::Reboot);
        Route("/api/reset", HTTP_POST, &Server::ResetAll);
        ESP_LOGI("WebAdmin", "Web admin on port 8080");
    }

    void Stop() {
        if (!handle_) return;
        httpd_stop(handle_);
        handle_ = nullptr;
        ESP_LOGI("WebAdmin", "Web admin stopped");
    }

private:
    using Handler = esp_err_t (Server::*)(httpd_req_t*);
    struct Route_ { Server* self; Handler fn; };

    void Route(const char* uri, httpd_method_t method, Handler fn) {
        if (routes_used_ >= kRoutes) return;
        auto* r = &routes_[routes_used_++];
        *r = Route_{this, fn};
        httpd_uri_t u = {};
        u.uri = uri;
        u.method = method;
        u.user_ctx = r;
        u.handler = [](httpd_req_t* req) -> esp_err_t {
            auto* r = static_cast<Route_*>(req->user_ctx);
            return (r->self->*(r->fn))(req);
        };
        httpd_register_uri_handler(handle_, &u);
    }

    static int64_t NowMs() { return esp_timer_get_time() / 1000; }

    void LoadPin() {
        Settings s(kNs, true);
        pin_ = s.GetString("pin");
        if (pin_.size() != 6) {
            char buf[8];
            snprintf(buf, sizeof(buf), "%06u", (unsigned)(esp_random() % 1000000));
            pin_ = buf;
            s.SetString("pin", pin_);
        }
    }

    static esp_err_t SendJson(httpd_req_t* req, cJSON* root, const char* status = "200 OK") {
        char* text = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        esp_err_t err = httpd_resp_sendstr(req, text ? text : "{}");
        cJSON_free(text);
        return err;
    }

    static esp_err_t Error(httpd_req_t* req, const char* status, const char* message, int64_t retry_ms = 0) {
        cJSON* root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "error", message);
        if (retry_ms) cJSON_AddNumberToObject(root, "retry_s", (double)((retry_ms + 999) / 1000));
        return SendJson(req, root, status);
    }

    // Reads a small JSON body. Returns nullptr after sending an error.
    static cJSON* ReadBody(httpd_req_t* req) {
        if (req->content_len == 0 || req->content_len > 1024) {
            Error(req, "400 Bad Request", "body");
            return nullptr;
        }
        char buf[1025];
        size_t got = 0;
        while (got < req->content_len) {
            int n = httpd_req_recv(req, buf + got, req->content_len - got);
            if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
            if (n <= 0) return nullptr;
            got += n;
        }
        buf[got] = 0;
        cJSON* root = cJSON_Parse(buf);
        if (!cJSON_IsObject(root)) {
            cJSON_Delete(root);
            Error(req, "400 Bad Request", "json");
            return nullptr;
        }
        return root;
    }

    // Checks the PIN in the body; sends the error itself when it fails.
    bool Authorized(httpd_req_t* req, cJSON* body) {
        const cJSON* pin = cJSON_GetObjectItem(body, "pin");
        std::lock_guard<std::mutex> lock(mutex_);
        const int64_t now = NowMs();
        switch (guard_.Check(cJSON_IsString(pin) ? pin->valuestring : "", pin_.c_str(), now)) {
            case web_config::PinGuard::Result::Ok: return true;
            case web_config::PinGuard::Result::Locked:
                Error(req, "429 Too Many Requests", "locked", guard_.LockedFor(now));
                return false;
            default:
                Error(req, "403 Forbidden", guard_.LockedFor(now) ? "locked" : "pin", guard_.LockedFor(now));
                return false;
        }
    }

    esp_err_t Page(httpd_req_t* req) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
        return httpd_resp_send(req, reinterpret_cast<const char*>(web_page::kGz), sizeof(web_page::kGz));
    }

    esp_err_t State(httpd_req_t* req) {
        cJSON* root = cJSON_CreateObject();
        cJSON* status = cJSON_AddObjectToObject(root, "status");
        if (hooks_.fill_status) hooks_.fill_status(status);

        cJSON* settings = cJSON_AddObjectToObject(root, "settings");
        cJSON* limits = cJSON_AddObjectToObject(root, "limits");
        for (int i = 0; i < web_config::kCount; ++i) {
            const auto& f = web_config::kFields[i];
            cJSON_AddNumberToObject(settings, f.key, web_config::Shared().Get(i));
            cJSON* range = cJSON_AddArrayToObject(limits, f.key);
            cJSON_AddItemToArray(range, cJSON_CreateNumber(f.min));
            cJSON_AddItemToArray(range, cJSON_CreateNumber(f.max));
            cJSON_AddItemToArray(range, cJSON_CreateNumber(f.def));
        }
        int volume = -1, brightness = -1;
        if (hooks_.get_output) hooks_.get_output(&volume, &brightness);
        cJSON_AddNumberToObject(settings, "volume", volume);
        cJSON_AddNumberToObject(settings, "brightness", brightness);

        wake_gate::Entry e[wake_gate::Log::kSize];
        const int n = wake_gate::Shared().log().Snapshot(e, wake_gate::Log::kSize);
        const uint32_t now = (uint32_t)NowMs();
        cJSON* wakes = cJSON_AddArrayToObject(root, "wakes");
        for (int i = 0; i < n; ++i) {
            cJSON* w = cJSON_CreateObject();
            cJSON_AddNumberToObject(w, "ago", (double)((uint32_t)(now - e[i].at_ms) / 1000));
            cJSON_AddNumberToObject(w, "prob", e[i].prob_milli / 1000.0);
            cJSON_AddNumberToObject(w, "need", e[i].need_pct / 100.0);
            cJSON_AddBoolToObject(w, "ok", e[i].accepted);
            cJSON_AddBoolToObject(w, "near", e[i].near);
            cJSON_AddBoolToObject(w, "off", e[i].off);
            cJSON_AddItemToArray(wakes, w);
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cJSON_AddNumberToObject(root, "locked_s", (double)((guard_.LockedFor(NowMs()) + 999) / 1000));
        }
        return SendJson(req, root);
    }

    esp_err_t Save(httpd_req_t* req) {
        cJSON* body = ReadBody(req);
        if (!body) return ESP_OK;
        if (!Authorized(req, body)) { cJSON_Delete(body); return ESP_OK; }

        int v[web_config::kCount];
        web_config::Shared().Copy(v);
        const cJSON* settings = cJSON_GetObjectItem(body, "settings");
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, settings) {
            const int id = web_config::Find(item->string);
            if (id >= 0 && cJSON_IsNumber(item)) v[id] = item->valueint;
        }
        int volume = -1, brightness = -1;
        const cJSON* vol = cJSON_GetObjectItem(settings, "volume");
        const cJSON* bri = cJSON_GetObjectItem(settings, "brightness");
        if (cJSON_IsNumber(vol)) volume = vol->valueint;
        if (cJSON_IsNumber(bri)) brightness = bri->valueint;
        cJSON_Delete(body);
        if ((volume != -1 && (volume < 0 || volume > 100)) ||
            (brightness != -1 && (brightness < 5 || brightness > 100)))
            return Error(req, "400 Bad Request", "volume/brightness");

        if (const char* why = web_config::Shared().Apply(v)) return Error(req, "400 Bad Request", why);
        Persist(false);
        if (hooks_.applied) hooks_.applied();
        if (hooks_.set_output && (volume >= 0 || brightness >= 0)) hooks_.set_output(volume, brightness);
        ESP_LOGI("WebAdmin", "Settings saved from web page");
        return State(req);
    }

    esp_err_t ShowPin(httpd_req_t* req) {
        const int64_t now = NowMs();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (now - last_pin_shown_ms_ < 10000 && last_pin_shown_ms_)
                return Error(req, "429 Too Many Requests", "wait", 10000 - (now - last_pin_shown_ms_));
            last_pin_shown_ms_ = now;
        }
        if (hooks_.show_pin) hooks_.show_pin(pin_);
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "shown", true);
        return SendJson(req, root);
    }

    esp_err_t Reboot(httpd_req_t* req) {
        cJSON* body = ReadBody(req);
        if (!body) return ESP_OK;
        const bool ok = Authorized(req, body);
        cJSON_Delete(body);
        if (!ok) return ESP_OK;
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "rebooting", true);
        SendJson(req, root);
        if (hooks_.reboot) hooks_.reboot();
        return ESP_OK;
    }

    // Back to defaults; the PIN stays.
    esp_err_t ResetAll(httpd_req_t* req) {
        cJSON* body = ReadBody(req);
        if (!body) return ESP_OK;
        const bool ok = Authorized(req, body);
        cJSON_Delete(body);
        if (!ok) return ESP_OK;
        web_config::Shared().Reset();
        Persist(true);
        if (hooks_.applied) hooks_.applied();
        ESP_LOGI("WebAdmin", "Settings reset from web page");
        return State(req);
    }

    static constexpr int kRoutes = 6;
    Route_ routes_[kRoutes] = {};
    int routes_used_ = 0;
    // Writes the current values (or erases them) to NVS on the main task.
    void Persist(bool erase) {
        int v[web_config::kCount];
        web_config::Shared().Copy(v);
        std::vector<int> values(v, v + web_config::kCount);
        if (!hooks_.run_main) return;
        hooks_.run_main([values, erase]() {
            Settings s(kNs, true);
            for (int i = 0; i < web_config::kCount; ++i) {
                if (erase) s.EraseKey(web_config::kFields[i].key);
                else s.SetInt(web_config::kFields[i].key, values[i]);
            }
        });
    }

    httpd_handle_t handle_ = nullptr;
    Hooks hooks_;
    std::string pin_;
    std::mutex mutex_;
    web_config::PinGuard guard_;
    int64_t last_pin_shown_ms_ = 0;
};

}  // namespace web_admin
