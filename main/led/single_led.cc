#include "single_led.h"
#include "application.h"
#include <esp_log.h> 
#include <cmath>

#define TAG "SingleLed"

#define DEFAULT_BRIGHTNESS 4
#define HIGH_BRIGHTNESS 16
#define LOW_BRIGHTNESS 2

#define BLINK_INFINITE -1


SingleLed::SingleLed(gpio_num_t gpio) {
    if (gpio == GPIO_NUM_NC) {
        ESP_LOGW(TAG, "SingleLed initialized with GPIO_NUM_NC, LED will not function");
        return;
    }

    led_strip_config_t strip_config = {};
    strip_config.strip_gpio_num = gpio;
    strip_config.max_leds = 1;
    strip_config.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;
    strip_config.led_model = LED_MODEL_WS2812;

    led_strip_rmt_config_t rmt_config = {};
    rmt_config.resolution_hz = 10 * 1000 * 1000; // 10MHz

    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_config, &rmt_config, &led_strip_));
    led_strip_clear(led_strip_);

    esp_timer_create_args_t blink_timer_args = {
        .callback = [](void *arg) {
            auto led = static_cast<SingleLed*>(arg);
            led->OnBlinkTimer();
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "blink_timer",
        .skip_unhandled_events = false,
    };
    ESP_ERROR_CHECK(esp_timer_create(&blink_timer_args, &blink_timer_));
}

SingleLed::~SingleLed() {
    if (blink_timer_ != nullptr) {
        esp_timer_stop(blink_timer_);
    }
    if (led_strip_ != nullptr) {
        led_strip_del(led_strip_);
    }
}


void SingleLed::SetColor(uint8_t r, uint8_t g, uint8_t b) {
    r_ = r;
    g_ = g;
    b_ = b;
}

void SingleLed::TurnOn() {
    if (led_strip_ == nullptr) {
        return;
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    esp_timer_stop(blink_timer_);
    respira_ = false;
    led_strip_set_pixel(led_strip_, 0, r_, g_, b_);
    led_strip_refresh(led_strip_);
}

void SingleLed::TurnOff() {
    if (led_strip_ == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    esp_timer_stop(blink_timer_);
    respira_ = false;
    led_strip_clear(led_strip_);
}

void SingleLed::BlinkOnce() {
    Blink(1, 100);
}

void SingleLed::Blink(int times, int interval_ms) {
    StartBlinkTask(times, interval_ms);
}

void SingleLed::StartContinuousBlink(int interval_ms) {
    StartBlinkTask(BLINK_INFINITE, interval_ms);
}

void SingleLed::StartBlinkTask(int times, int interval_ms) {
    if (led_strip_ == nullptr) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    esp_timer_stop(blink_timer_);
    respira_ = false;
    
    blink_counter_ = times * 2;
    blink_interval_ms_ = interval_ms;
    esp_timer_start_periodic(blink_timer_, interval_ms * 1000);
}

void SingleLed::StartRespira() {
    if (led_strip_ == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    esp_timer_stop(blink_timer_);
    respira_ = true;
    pulso_color_ = 0;
    respira_t0_ = esp_timer_get_time();
    esp_timer_start_periodic(blink_timer_, 40 * 1000);
}

void SingleLed::StartPulso(uint32_t color) {
    if (led_strip_ == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    esp_timer_stop(blink_timer_);
    respira_ = true;
    pulso_color_ = color;
    respira_t0_ = esp_timer_get_time();
    esp_timer_start_periodic(blink_timer_, 40 * 1000);
}

void SingleLed::OnBlinkTimer() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (respira_ && pulso_color_ != 0) {
        // Algo pendiente (aviso, correo, Teams): sube y baja lento, en 3 s, sin llegar a apagarse
        float t = (esp_timer_get_time() - respira_t0_) / 1000000.0f;
        float k = 0.15f + 0.85f * (0.5f - 0.5f * cosf(t * 2.0f * (float)M_PI / 3.0f));
        uint8_t c[3] = {(uint8_t)((pulso_color_ >> 16) & 0xFF), (uint8_t)((pulso_color_ >> 8) & 0xFF), (uint8_t)(pulso_color_ & 0xFF)};
        for (int i = 0; i < 3; i++) {
            c[i] = (uint8_t)lroundf(c[i] * 18.0f / 255.0f * k);
        }
        led_strip_set_pixel(led_strip_, 0, c[0], c[1], c[2]);
        led_strip_refresh(led_strip_);
        return;
    }
    if (respira_) {
        // Abo hablando: va y vuelve entre el verde y el morado de su brillo, en 2,4 s, con un pulso suave de intensidad
        float t = (esp_timer_get_time() - respira_t0_) / 1000000.0f;
        float mezcla = 0.5f - 0.5f * cosf(t * 2.0f * (float)M_PI / 2.4f);
        float pulso = 0.65f + 0.35f * (0.5f - 0.5f * cosf(t * 2.0f * (float)M_PI / 1.2f));
        const float verde[3] = {10, 18, 14}, morado[3] = {12, 8, 18};
        uint8_t c[3];
        for (int i = 0; i < 3; i++) {
            c[i] = (uint8_t)lroundf((verde[i] + (morado[i] - verde[i]) * mezcla) * pulso);
        }
        led_strip_set_pixel(led_strip_, 0, c[0], c[1], c[2]);
        led_strip_refresh(led_strip_);
        return;
    }
    blink_counter_--;
    if (blink_counter_ & 1) {
        led_strip_set_pixel(led_strip_, 0, r_, g_, b_);
        led_strip_refresh(led_strip_);
    } else {
        led_strip_clear(led_strip_);

        if (blink_counter_ == 0) {
            esp_timer_stop(blink_timer_);
        }
    }
}


void SingleLed::OnStateChanged() {
    auto& app = Application::GetInstance();
    auto device_state = app.GetDeviceState();
#if CONFIG_ABO_USB_PROTOCOL
    // Abo: nada de rojo. Escuchando, verde (más vivo si detecta voz); hablando, latido verde <-> morado; en reposo, apagada.
    switch (device_state) {
        case kDeviceStateIdle: {
            uint32_t pendiente = app.AboColorPendiente();
            if (pendiente != 0) {
                StartPulso(pendiente);
            } else {
                TurnOff();
            }
            return;
        }
        case kDeviceStateConnecting:
            SetColor(3, 6, 5);
            TurnOn();
            return;
        case kDeviceStateListening:
            if (app.IsVoiceDetected()) {
                SetColor(10, 22, 16);
            } else {
                SetColor(3, 8, 6);
            }
            TurnOn();
            return;
        case kDeviceStateSpeaking:
            StartRespira();
            return;
        default:
            break;
    }
#endif
    switch (device_state) {
        case kDeviceStateStarting:
            SetColor(0, 0, DEFAULT_BRIGHTNESS);
            StartContinuousBlink(100);
            break;
        case kDeviceStateWifiConfiguring:
            SetColor(0, 0, DEFAULT_BRIGHTNESS);
            StartContinuousBlink(500);
            break;
        case kDeviceStateIdle:
            TurnOff();
            break;
        case kDeviceStateConnecting:
            SetColor(0, 0, DEFAULT_BRIGHTNESS);
            TurnOn();
            break;
        case kDeviceStateListening:
        case kDeviceStateAudioTesting:
            if (app.IsVoiceDetected()) {
                SetColor(HIGH_BRIGHTNESS, 0, 0);
            } else {
                SetColor(LOW_BRIGHTNESS, 0, 0);
            }
            TurnOn();
            break;
        case kDeviceStateSpeaking:
        case kDeviceStateNotifying:
            SetColor(0, DEFAULT_BRIGHTNESS, 0);
            TurnOn();
            break;
        case kDeviceStateUpgrading:
            SetColor(0, DEFAULT_BRIGHTNESS, 0);
            StartContinuousBlink(100);
            break;
        case kDeviceStateActivating:
            SetColor(0, DEFAULT_BRIGHTNESS, 0);
            StartContinuousBlink(500);
            break;
        default:
            ESP_LOGW(TAG, "Unknown led strip event: %d", device_state);
            return;
    }
}
