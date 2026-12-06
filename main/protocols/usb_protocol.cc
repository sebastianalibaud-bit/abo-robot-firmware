#include "usb_protocol.h"
#include "board.h"
#include "application.h"
#include "system_info.h"
#include "assets/lang_config.h"

#include <cstring>
#include <cstdarg>
#include <cstdio>
#include <cJSON.h>
#include <esp_log.h>
#include <driver/usb_serial_jtag.h>

#define TAG "USB"

namespace {

constexpr uint8_t kSync0 = 0xAB;
constexpr uint8_t kSync1 = 0xBA;
constexpr size_t kMaxPayload = 16 * 1024;

UsbProtocol* g_instance = nullptr;
vprintf_like_t g_previous_vprintf = nullptr;

// Los logs siguen saliendo por la UART y, además, viajan al puente como tramas de log. Si el USB está ocupado
// (o el log nace dentro de un envío), se descartan en vez de esperar: un log nunca debe trabar el audio.
int UsbLogVprintf(const char* format, va_list args) {
    va_list copy;
    va_copy(copy, args);
    int written = g_previous_vprintf ? g_previous_vprintf(format, args) : vprintf(format, args);
    if (g_instance != nullptr && g_instance->bridge_alive()) {
        char buffer[256];
        int n = vsnprintf(buffer, sizeof(buffer), format, copy);
        if (n > 0) {
            size_t len = n < (int)sizeof(buffer) ? (size_t)n : sizeof(buffer) - 1;
            g_instance->SendFrame(UsbProtocol::kFrameLog, (const uint8_t*)buffer, len, 0);
        }
    }
    va_end(copy);
    return written;
}

}  // namespace

UsbProtocol::UsbProtocol() {
    event_group_handle_ = xEventGroupCreate();
    tx_mutex_ = xSemaphoreCreateMutex();

    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t config = {
            .tx_buffer_size = 8192,
            .rx_buffer_size = 8192,
        };
        ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&config));
    }

    g_instance = this;
    g_previous_vprintf = esp_log_set_vprintf(UsbLogVprintf);

    xTaskCreate([](void* arg) {
        static_cast<UsbProtocol*>(arg)->ReaderLoop();
        vTaskDelete(NULL);
    }, "usb_protocol_rx", 4096 * 2, this, 5, &reader_task_);
}

UsbProtocol::~UsbProtocol() {
    if (g_previous_vprintf != nullptr) {
        esp_log_set_vprintf(g_previous_vprintf);
    }
    g_instance = nullptr;
    if (reader_task_ != nullptr) {
        vTaskDelete(reader_task_);
    }
    vSemaphoreDelete(tx_mutex_);
    vEventGroupDelete(event_group_handle_);
}

bool UsbProtocol::Start() {
    // Igual que WebsocketProtocol: el canal se abre recién cuando hace falta conversar.
    return true;
}

bool UsbProtocol::SendFrame(uint8_t type, const uint8_t* data, size_t len, int wait_ms) {
    if (len > kMaxPayload) {
        return false;
    }
    if (xSemaphoreTake(tx_mutex_, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return false;
    }
    uint8_t header[5] = {kSync0, kSync1, type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
    uint8_t sum = type + header[3] + header[4];
    for (size_t i = 0; i < len; i++) {
        sum += data[i];
    }
    // Plazo corto: si no hay puente leyendo, el búfer se llena y no conviene bloquear al que envía.
    TickType_t timeout = pdMS_TO_TICKS(wait_ms > 0 ? 200 : 20);
    bool ok = usb_serial_jtag_write_bytes(header, sizeof(header), timeout) == (int)sizeof(header);
    if (ok && len > 0) {
        ok = usb_serial_jtag_write_bytes(data, len, timeout) == (int)len;
    }
    if (ok) {
        ok = usb_serial_jtag_write_bytes(&sum, 1, timeout) == 1;
    }
    if (!ok) {
        // Nadie está leyendo: callar los logs hasta el próximo latido del puente.
        bridge_alive_ = false;
    }
    xSemaphoreGive(tx_mutex_);
    return ok;
}

bool UsbProtocol::SendAudio(std::unique_ptr<AudioStreamPacket> packet) {
    if (!channel_open_) {
        if (vigilia_) {     // reposo atento: el audio va solo al oído local del puente; si nadie lee, se pierde
            SendFrame(kFrameVigilia, packet->payload.data(), packet->payload.size(), 20);
            return true;
        }
        return false;
    }
    return SendFrame(kFrameAudio, packet->payload.data(), packet->payload.size());
}

bool UsbProtocol::SendAboEvento(const std::string& json) {
    return SendFrame(kFrameText, (const uint8_t*)json.data(), json.size());
}

bool UsbProtocol::SendText(const std::string& text) {
    if (!channel_open_) {
        return false;
    }
    if (!SendFrame(kFrameText, (const uint8_t*)text.data(), text.size())) {
        ESP_LOGE(TAG, "Failed to send text over USB");
        SetError(Lang::Strings::SERVER_ERROR);
        return false;
    }
    return true;
}

bool UsbProtocol::IsAudioChannelOpened() const {
    return channel_open_ && !error_occurred_ && !IsTimeout();
}

void UsbProtocol::CloseAudioChannel(bool send_goodbye) {
    (void)send_goodbye;
    bool was_open = channel_open_.exchange(false);
    SendFrame(kFrameClose, nullptr, 0);
    if (was_open && on_audio_channel_closed_ != nullptr) {
        on_audio_channel_closed_();
    }
}

bool UsbProtocol::OpenAudioChannel() {
    error_occurred_ = false;
    channel_open_ = false;
    xEventGroupClearBits(event_group_handle_, USB_PROTOCOL_SERVER_HELLO_EVENT | USB_PROTOCOL_BRIDGE_OPENED_EVENT);

    // Pedir al puente que abra el WebSocket hacia Abo con la identidad del robot
    cJSON* open = cJSON_CreateObject();
    cJSON_AddStringToObject(open, "device_id", SystemInfo::GetMacAddress().c_str());
    cJSON_AddStringToObject(open, "client_id", Board::GetInstance().GetUuid().c_str());
    cJSON_AddNumberToObject(open, "version", 1);
    char* open_str = cJSON_PrintUnformatted(open);
    bool sent = SendFrame(kFrameOpen, (const uint8_t*)open_str, strlen(open_str));
    cJSON_free(open_str);
    cJSON_Delete(open);
    if (!sent) {
        ESP_LOGE(TAG, "USB bridge not reading");
        SetError(Lang::Strings::SERVER_NOT_CONNECTED);
        return false;
    }

    EventBits_t bits = xEventGroupWaitBits(event_group_handle_, USB_PROTOCOL_BRIDGE_OPENED_EVENT, pdTRUE, pdFALSE, pdMS_TO_TICKS(8000));
    if (!(bits & USB_PROTOCOL_BRIDGE_OPENED_EVENT)) {
        ESP_LOGE(TAG, "USB bridge did not open the server connection");
        SetError(Lang::Strings::SERVER_NOT_CONNECTED);
        return false;
    }
    channel_open_ = true;
    last_incoming_time_ = std::chrono::steady_clock::now();

    if (!SendText(GetHelloMessage())) {
        channel_open_ = false;
        return false;
    }

    bits = xEventGroupWaitBits(event_group_handle_, USB_PROTOCOL_SERVER_HELLO_EVENT, pdTRUE, pdFALSE, pdMS_TO_TICKS(10000));
    if (!(bits & USB_PROTOCOL_SERVER_HELLO_EVENT)) {
        ESP_LOGE(TAG, "Failed to receive server hello");
        channel_open_ = false;
        SetError(Lang::Strings::SERVER_TIMEOUT);
        return false;
    }

    if (on_audio_channel_opened_ != nullptr) {
        on_audio_channel_opened_();
    }
    return true;
}

std::string UsbProtocol::GetHelloMessage() {
    // El mismo saludo que WebsocketProtocol versión 1: el servidor de Abo no distingue el cable del WiFi.
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "hello");
    cJSON_AddNumberToObject(root, "version", 1);
    // Solo mcp, como antes: el servidor de Abo y la ventana no usan glyph_push ni udp_probe (AddClientCapabilities)
    cJSON* features = cJSON_CreateObject();
    cJSON_AddBoolToObject(features, "mcp", true);
    cJSON_AddItemToObject(root, "features", features);
    cJSON_AddStringToObject(root, "transport", "websocket");
    cJSON* audio_params = cJSON_CreateObject();
    cJSON_AddStringToObject(audio_params, "format", "opus");
    cJSON_AddNumberToObject(audio_params, "sample_rate", 16000);
    cJSON_AddNumberToObject(audio_params, "channels", 1);
    cJSON_AddNumberToObject(audio_params, "frame_duration", OPUS_FRAME_DURATION_MS);
    cJSON_AddItemToObject(root, "audio_params", audio_params);
    char* json_str = cJSON_PrintUnformatted(root);
    std::string message(json_str);
    cJSON_free(json_str);
    cJSON_Delete(root);
    return message;
}

void UsbProtocol::ParseServerHello(const cJSON* root) {
    auto session_id = cJSON_GetObjectItem(root, "session_id");
    if (cJSON_IsString(session_id)) {
        session_id_ = session_id->valuestring;
        ESP_LOGI(TAG, "Session ID: %s", session_id_.c_str());
    }
    auto audio_params = cJSON_GetObjectItem(root, "audio_params");
    if (cJSON_IsObject(audio_params)) {
        auto sample_rate = cJSON_GetObjectItem(audio_params, "sample_rate");
        if (cJSON_IsNumber(sample_rate)) {
            server_sample_rate_ = sample_rate->valueint;
        }
        auto frame_duration = cJSON_GetObjectItem(audio_params, "frame_duration");
        if (cJSON_IsNumber(frame_duration)) {
            server_frame_duration_ = frame_duration->valueint;
        }
    }
    xEventGroupSetBits(event_group_handle_, USB_PROTOCOL_SERVER_HELLO_EVENT);
}

void UsbProtocol::HandleFrame(uint8_t type, const uint8_t* data, size_t len) {
    bridge_alive_ = true;
    switch (type) {
    case kFramePing:
        break;

    case kFrameOpened:
        xEventGroupSetBits(event_group_handle_, USB_PROTOCOL_BRIDGE_OPENED_EVENT);
        break;

    case kFrameClosed:
        if (channel_open_.exchange(false)) {
            ESP_LOGI(TAG, "Server connection closed by bridge");
            if (on_audio_channel_closed_ != nullptr) {
                on_audio_channel_closed_();
            }
        }
        break;

    case kFrameAudio:
        last_incoming_time_ = std::chrono::steady_clock::now();
        // Sin exigir el canal abierto: la alarma de un aviso llega con el robot en reposo (Application decide si suena)
        if (on_incoming_audio_ != nullptr) {
            auto packet = std::make_unique<AudioStreamPacket>();
            packet->sample_rate = server_sample_rate_;
            packet->frame_duration = server_frame_duration_;
            packet->payload.assign(data, data + len);
            on_incoming_audio_(std::move(packet));
        }
        break;

    case kFrameText: {
        last_incoming_time_ = std::chrono::steady_clock::now();
        std::string text((const char*)data, len);
        auto root = cJSON_Parse(text.c_str());
        if (root == nullptr) {
            ESP_LOGE(TAG, "Invalid JSON from bridge");
            break;
        }
        auto msg_type = cJSON_GetObjectItem(root, "type");
        if (cJSON_IsString(msg_type)) {
            if (strcmp(msg_type->valuestring, "hello") == 0) {
                ParseServerHello(root);
            } else if (on_incoming_json_ != nullptr) {
                on_incoming_json_(root);
            }
        } else {
            ESP_LOGE(TAG, "Missing message type");
        }
        cJSON_Delete(root);
        break;
    }

    default:
        break;
    }
}

void UsbProtocol::ReaderLoop() {
    std::vector<uint8_t> payload;
    payload.reserve(4096);
    uint8_t chunk[256];
    // Máquina de estados: 0 sync0, 1 sync1, 2 tipo, 3 largo bajo, 4 largo alto, 5 datos, 6 suma
    int state = 0;
    uint8_t type = 0;
    size_t expected = 0;
    uint8_t sum = 0;

    while (true) {
        int n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; i++) {
            uint8_t b = chunk[i];
            switch (state) {
            case 0:
                state = (b == kSync0) ? 1 : 0;
                break;
            case 1:
                state = (b == kSync1) ? 2 : (b == kSync0 ? 1 : 0);
                break;
            case 2:
                type = b;
                sum = b;
                state = 3;
                break;
            case 3:
                expected = b;
                sum += b;
                state = 4;
                break;
            case 4:
                expected |= (size_t)b << 8;
                sum += b;
                payload.clear();
                if (expected > kMaxPayload) {
                    state = 0;
                } else {
                    state = expected == 0 ? 6 : 5;
                }
                break;
            case 5:
                payload.push_back(b);
                sum += b;
                if (payload.size() == expected) {
                    state = 6;
                }
                break;
            case 6:
                if (b == sum) {
                    HandleFrame(type, payload.data(), payload.size());
                } else {
                    ESP_LOGW(TAG, "Bad frame checksum (type 0x%02x, %u bytes)", type, (unsigned)expected);
                }
                state = 0;
                break;
            }
        }
    }
}
