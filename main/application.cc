#include "application.h"
#include "board.h"
#include "display.h"
#include "system_info.h"
#include "audio_codec.h"
#include "mqtt_protocol.h"
#include "websocket_protocol.h"
#if CONFIG_ABO_USB_PROTOCOL
#include "usb_protocol.h"
#endif
#include "assets/lang_config.h"
#include "mcp_server.h"
#include "assets.h"
#include "settings.h"

#include <cstring>
#include <ctime>
#include <sys/time.h>
#include <esp_log.h>
#include <cJSON.h>
#include <driver/gpio.h>
#include <arpa/inet.h>
#include <font_awesome.h>

#define TAG "Application"


static const char* const STATE_STRINGS[] = {
    "unknown",
    "starting",
    "configuring",
    "idle",
    "connecting",
    "listening",
    "speaking",
    "upgrading",
    "activating",
    "audio_testing",
    "fatal_error",
    "invalid_state"
};

Application::Application() {
    event_group_ = xEventGroupCreate();

#if CONFIG_USE_DEVICE_AEC && CONFIG_USE_SERVER_AEC
#error "CONFIG_USE_DEVICE_AEC and CONFIG_USE_SERVER_AEC cannot be enabled at the same time"
#elif CONFIG_USE_DEVICE_AEC
    aec_mode_ = kAecOnDeviceSide;
#elif CONFIG_USE_SERVER_AEC
    aec_mode_ = kAecOnServerSide;
#else
    aec_mode_ = kAecOff;
#endif

    esp_timer_create_args_t clock_timer_args = {
        .callback = [](void* arg) {
            Application* app = (Application*)arg;
            xEventGroupSetBits(app->event_group_, MAIN_EVENT_CLOCK_TICK);
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "clock_timer",
        .skip_unhandled_events = true
    };
    esp_timer_create(&clock_timer_args, &clock_timer_handle_);
#if CONFIG_ABO_USB_PROTOCOL
    esp_timer_create_args_t latido_args = {
        .callback = [](void* arg) {
            Application* app = (Application*)arg;
            app->Schedule([app]() { app->AboLatidoHabla(); });
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "abo_latido",
        .skip_unhandled_events = true
    };
    esp_timer_create(&latido_args, &abo_latido_timer_);
#endif
}

Application::~Application() {
    if (clock_timer_handle_ != nullptr) {
        esp_timer_stop(clock_timer_handle_);
        esp_timer_delete(clock_timer_handle_);
    }
    vEventGroupDelete(event_group_);
}

void Application::CheckAssetsVersion() {
    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    auto& assets = Assets::GetInstance();

    if (!assets.partition_valid()) {
        ESP_LOGW(TAG, "Assets partition is disabled for board %s", BOARD_NAME);
        return;
    }
    
    Settings settings("assets", true);
    // Check if there is a new assets need to be downloaded
    std::string download_url = settings.GetString("download_url");

    if (!download_url.empty()) {
        settings.EraseKey("download_url");

        char message[256];
        snprintf(message, sizeof(message), Lang::Strings::FOUND_NEW_ASSETS, download_url.c_str());
        Alert(Lang::Strings::LOADING_ASSETS, message, "cloud_arrow_down", Lang::Sounds::OGG_UPGRADE);
        
        // Wait for the audio service to be idle for 3 seconds
        vTaskDelay(pdMS_TO_TICKS(3000));
        SetDeviceState(kDeviceStateUpgrading);
        board.SetPowerSaveMode(false);
        display->SetChatMessage("system", Lang::Strings::PLEASE_WAIT);

        bool success = assets.Download(download_url, [display](int progress, size_t speed) -> void {
            std::thread([display, progress, speed]() {
                char buffer[32];
                snprintf(buffer, sizeof(buffer), "%d%% %uKB/s", progress, speed / 1024);
                display->SetChatMessage("system", buffer);
            }).detach();
        });

        board.SetPowerSaveMode(true);
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (!success) {
            Alert(Lang::Strings::ERROR, Lang::Strings::DOWNLOAD_ASSETS_FAILED, "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
            vTaskDelay(pdMS_TO_TICKS(2000));
            return;
        }
    }

    // Apply assets
    assets.Apply();
    display->SetChatMessage("system", "");
    display->SetEmotion("microchip_ai");
}

void Application::CheckNewVersion(Ota& ota) {
    const int MAX_RETRY = 10;
    int retry_count = 0;
    int retry_delay = 10; // 初始重试延迟为10秒

    auto& board = Board::GetInstance();
    while (true) {
        SetDeviceState(kDeviceStateActivating);
        auto display = board.GetDisplay();
        display->SetStatus(Lang::Strings::CHECKING_NEW_VERSION);

        if (!ota.CheckVersion()) {
            retry_count++;
            if (retry_count >= MAX_RETRY) {
                ESP_LOGE(TAG, "Too many retries, exit version check");
                return;
            }

            char buffer[256];
            snprintf(buffer, sizeof(buffer), Lang::Strings::CHECK_NEW_VERSION_FAILED, retry_delay, ota.GetCheckVersionUrl().c_str());
            Alert(Lang::Strings::ERROR, buffer, "cloud_slash", Lang::Sounds::OGG_EXCLAMATION);

            ESP_LOGW(TAG, "Check new version failed, retry in %d seconds (%d/%d)", retry_delay, retry_count, MAX_RETRY);
            for (int i = 0; i < retry_delay; i++) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                if (device_state_ == kDeviceStateIdle) {
                    break;
                }
            }
            retry_delay *= 2; // 每次重试后延迟时间翻倍
            continue;
        }
        retry_count = 0;
        retry_delay = 10; // 重置重试延迟时间

        if (ota.HasNewVersion()) {
            if (UpgradeFirmware(ota)) {
                return; // This line will never be reached after reboot
            }
            // If upgrade failed, continue to normal operation (don't break, just fall through)
        }

        // No new version, mark the current version as valid
        ota.MarkCurrentVersionValid();
        if (!ota.HasActivationCode() && !ota.HasActivationChallenge()) {
            xEventGroupSetBits(event_group_, MAIN_EVENT_CHECK_NEW_VERSION_DONE);
            // Exit the loop if done checking new version
            break;
        }

        display->SetStatus(Lang::Strings::ACTIVATION);
        // Activation code is shown to the user and waiting for the user to input
        if (ota.HasActivationCode()) {
            ShowActivationCode(ota.GetActivationCode(), ota.GetActivationMessage());
        }

        // This will block the loop until the activation is done or timeout
        for (int i = 0; i < 10; ++i) {
            ESP_LOGI(TAG, "Activating... %d/%d", i + 1, 10);
            esp_err_t err = ota.Activate();
            if (err == ESP_OK) {
                xEventGroupSetBits(event_group_, MAIN_EVENT_CHECK_NEW_VERSION_DONE);
                break;
            } else if (err == ESP_ERR_TIMEOUT) {
                vTaskDelay(pdMS_TO_TICKS(3000));
            } else {
                vTaskDelay(pdMS_TO_TICKS(10000));
            }
            if (device_state_ == kDeviceStateIdle) {
                break;
            }
        }
    }
}

void Application::ShowActivationCode(const std::string& code, const std::string& message) {
    struct digit_sound {
        char digit;
        const std::string_view& sound;
    };
    static const std::array<digit_sound, 10> digit_sounds{{
        digit_sound{'0', Lang::Sounds::OGG_0},
        digit_sound{'1', Lang::Sounds::OGG_1}, 
        digit_sound{'2', Lang::Sounds::OGG_2},
        digit_sound{'3', Lang::Sounds::OGG_3},
        digit_sound{'4', Lang::Sounds::OGG_4},
        digit_sound{'5', Lang::Sounds::OGG_5},
        digit_sound{'6', Lang::Sounds::OGG_6},
        digit_sound{'7', Lang::Sounds::OGG_7},
        digit_sound{'8', Lang::Sounds::OGG_8},
        digit_sound{'9', Lang::Sounds::OGG_9}
    }};

    // This sentence uses 9KB of SRAM, so we need to wait for it to finish
    Alert(Lang::Strings::ACTIVATION, message.c_str(), "link", Lang::Sounds::OGG_ACTIVATION);

    for (const auto& digit : code) {
        auto it = std::find_if(digit_sounds.begin(), digit_sounds.end(),
            [digit](const digit_sound& ds) { return ds.digit == digit; });
        if (it != digit_sounds.end()) {
            audio_service_.PlaySound(it->sound);
        }
    }
}

void Application::Alert(const char* status, const char* message, const char* emotion, const std::string_view& sound) {
    ESP_LOGW(TAG, "Alert [%s] %s: %s", emotion, status, message);
    auto display = Board::GetInstance().GetDisplay();
    display->SetStatus(status);
    display->SetEmotion(emotion);
    display->SetChatMessage("system", message);
    if (!sound.empty()) {
        audio_service_.PlaySound(sound);
    }
}

void Application::DismissAlert() {
    if (device_state_ == kDeviceStateIdle) {
        auto display = Board::GetInstance().GetDisplay();
        display->SetStatus(Lang::Strings::STANDBY);
        display->SetEmotion("neutral");
        display->SetChatMessage("system", "");
    }
}

void Application::ToggleChatState() {
#if CONFIG_ABO_USB_PROTOCOL
    if (device_state_ == kDeviceStateIdle && abo_alerta_) {
        Schedule([this]() {
            AboQuitarAlerta();
        });
        return;
    }
#endif
    if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
        return;
    } else if (device_state_ == kDeviceStateWifiConfiguring) {
        audio_service_.EnableAudioTesting(true);
        SetDeviceState(kDeviceStateAudioTesting);
        return;
    } else if (device_state_ == kDeviceStateAudioTesting) {
        audio_service_.EnableAudioTesting(false);
        SetDeviceState(kDeviceStateWifiConfiguring);
        return;
    }

    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }

    if (device_state_ == kDeviceStateIdle) {
        Schedule([this]() {
            if (!protocol_->IsAudioChannelOpened()) {
                SetDeviceState(kDeviceStateConnecting);
                if (!protocol_->OpenAudioChannel()) {
                    return;
                }
            }

            SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
        });
    } else if (device_state_ == kDeviceStateSpeaking) {
        Schedule([this]() {
            AbortSpeaking(kAbortReasonNone);
#if CONFIG_ABO_USB_PROTOCOL
            // Abo: como el clic en la gota de la ventana, un toque termina la conversación y deja de escuchar
            // (sin esto, al cortar la frase el robot volvía a escuchar solo).
            protocol_->CloseAudioChannel();
#endif
        });
    } else if (device_state_ == kDeviceStateListening || device_state_ == kDeviceStateConnecting) {
        Schedule([this]() {
            protocol_->CloseAudioChannel();
        });
    }
}

void Application::AboCambiarVista() {
    Schedule([this]() {
        if (device_state_ != kDeviceStateIdle) {
            return;
        }
        if (abo_alerta_) {          // el primer doble clic tras un aviso solo lo quita
            abo_alerta_ = false;
            abo_vista_ = 0;
        } else {
            abo_vista_ = (abo_vista_ + 1) % 5;
        }
        AboMostrarVista();
    });
}

bool Application::AboGestoActivo() const {
    return abo_gesto_hasta_ != 0 && esp_timer_get_time() / 1000 < abo_gesto_hasta_;
}

void Application::AboCara(const char* emocion) {
    if (!AboGestoActivo()) {
        Board::GetInstance().GetDisplay()->SetEmotion(emocion);
    }
}

void Application::AboCaraDelEstado() {
    // Al vencer un gesto vuelve la cara que corresponde al estado (en hablando, la próxima emoción del modelo)
    if (device_state_ == kDeviceStateIdle && !abo_alerta_) {
        AboCara(AboCaraReposo());
    } else if (device_state_ == kDeviceStateListening) {
        AboCara("abo_escucha");
    } else if (device_state_ == kDeviceStateSpeaking) {
        AboCara("neutral");
    }
}

void Application::AboLatidoHabla() {
    // Las emociones que tienen variante «_v» (las 21 que puede mandar el modelo)
    static const char* const con_latido[] = {
        "neutral", "happy", "laughing", "funny", "sad", "angry", "crying", "loving", "embarrassed", "surprised",
        "shocked", "thinking", "winking", "cool", "relaxed", "delicious", "kissy", "confident", "sleepy", "silly",
        "confused"};
    if (device_state_ != kDeviceStateSpeaking || AboGestoActivo()) {
        abo_ojos_altos_ = false;
        return;
    }
    bool tiene = false;
    for (auto nombre : con_latido) {
        if (abo_emocion_ == nombre) {
            tiene = true;
            break;
        }
    }
    if (!tiene) {
        return;
    }
    bool altos = audio_service_.NivelSalida() > 1200;
    if (altos != abo_ojos_altos_) {
        abo_ojos_altos_ = altos;
        Board::GetInstance().GetDisplay()->SetEmotion((abo_emocion_ + (altos ? "_v" : "")).c_str());
    }
}

uint32_t Application::AboColorPendiente() const {
    if (abo_alerta_) {
        return 0x7EE2B2;     // un aviso sin atender: el verde de Abo
    }
    if (abo_correo_ > 0) {
        return 0x00ADEF;     // correo: celeste, como el sobre
    }
    if (abo_chat_ > 0) {
        return 0x7B68EE;     // Teams: morado, como el globito
    }
    return 0;
}

void Application::AboQuitarAlerta() {
    abo_alerta_ = false;
    abo_alerta_hasta_ = 0;
    Board::GetInstance().GetLed()->OnStateChanged();
    if (device_state_ == kDeviceStateIdle) {
        abo_vista_ = 0;
        AboMostrarVista();
    }
}

void Application::AboAplicarReposo() {
    // Atento: el chip escucha «Jarvis» (WakeNet, sin el PC: el audio no sale del robot). Mudo, en reunión o en «no
    // molestar»: no escucha nada (el botón siempre sirve para hablarle).
    if (protocol_) {
        protocol_->SetVigilia(false);
    }
    audio_service_.EnableVoiceProcessing(false);
    audio_service_.EnableWakeWordDetection(abo_atento_ && !abo_ocupado_);
}

void Application::AboAlternarAtento() {
    Schedule([this]() {
        abo_atento_ = !abo_atento_;
        {
            Settings settings("abo", true);
            settings.SetInt("atento", abo_atento_ ? 1 : 0);
        }
        auto display = Board::GetInstance().GetDisplay();
        display->ShowNotification(abo_atento_ ? "Atento: oye Abo" : "Micrófono apagado", 2500);
        audio_service_.PlaySound(Lang::Sounds::OGG_POPUP);
        if (protocol_) {    // un solo mute para Abo: el puente cambia también el micrófono de la ventana
            protocol_->SendAboEvento(abo_atento_ ? "{\"type\":\"abo_atento\",\"atento\":true}"
                                                 : "{\"type\":\"abo_atento\",\"atento\":false}");
        }
        if (device_state_ == kDeviceStateIdle) {
            abo_vista_ = 0;
            abo_alerta_ = false;
            AboMostrarVista();
            AboAplicarReposo();
        }
    });
}

void Application::AboMostrarVista() {
    auto display = Board::GetInstance().GetDisplay();
    if (abo_vista_ == 1) {
        display->SetAboView("Hoy", abo_hoy_.empty() ? "Nada agendado" : abo_hoy_.c_str());
    } else if (abo_vista_ == 2) {
        display->SetAboView("Tareas", abo_tareas_.empty() ? "Sin tareas pendientes" : abo_tareas_.c_str());
    } else if (abo_vista_ == 3) {
        display->SetAboView("Notas", abo_notas_.empty() ? "Sin notas" : abo_notas_.c_str());
    } else if (abo_vista_ == 4) {
        display->SetAboView("Reportes", abo_reportes_.empty() ? "Sin reportes" : abo_reportes_.c_str());
    } else {
        display->HideAboView();
        AboCara(AboCaraReposo());
        display->SetStatus(Lang::Strings::STANDBY);
        display->SetChatMessage("system", abo_proximo_.c_str());
    }
}

void Application::StartListening() {
    if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
        return;
    } else if (device_state_ == kDeviceStateWifiConfiguring) {
        audio_service_.EnableAudioTesting(true);
        SetDeviceState(kDeviceStateAudioTesting);
        return;
    }

    if (!protocol_) {
        ESP_LOGE(TAG, "Protocol not initialized");
        return;
    }
    
    if (device_state_ == kDeviceStateIdle) {
        Schedule([this]() {
            if (!protocol_->IsAudioChannelOpened()) {
                SetDeviceState(kDeviceStateConnecting);
                if (!protocol_->OpenAudioChannel()) {
                    return;
                }
            }

            SetListeningMode(kListeningModeManualStop);
        });
    } else if (device_state_ == kDeviceStateSpeaking) {
        Schedule([this]() {
            AbortSpeaking(kAbortReasonNone);
            SetListeningMode(kListeningModeManualStop);
        });
    }
}

void Application::StopListening() {
    if (device_state_ == kDeviceStateAudioTesting) {
        audio_service_.EnableAudioTesting(false);
        SetDeviceState(kDeviceStateWifiConfiguring);
        return;
    }

    const std::array<int, 3> valid_states = {
        kDeviceStateListening,
        kDeviceStateSpeaking,
        kDeviceStateIdle,
    };
    // If not valid, do nothing
    if (std::find(valid_states.begin(), valid_states.end(), device_state_) == valid_states.end()) {
        return;
    }

    Schedule([this]() {
        if (device_state_ == kDeviceStateListening) {
            protocol_->SendStopListening();
            SetDeviceState(kDeviceStateIdle);
        }
    });
}

void Application::Start() {
    auto& board = Board::GetInstance();
    SetDeviceState(kDeviceStateStarting);

    /* Setup the display */
    auto display = board.GetDisplay();

    // Print board name/version info
    display->SetChatMessage("system", SystemInfo::GetUserAgent().c_str());

    /* Setup the audio service */
    auto codec = board.GetAudioCodec();
    audio_service_.Initialize(codec);
    audio_service_.Start();

    AudioServiceCallbacks callbacks;
    callbacks.on_send_queue_available = [this]() {
        xEventGroupSetBits(event_group_, MAIN_EVENT_SEND_AUDIO);
    };
    callbacks.on_wake_word_detected = [this](const std::string& wake_word) {
        xEventGroupSetBits(event_group_, MAIN_EVENT_WAKE_WORD_DETECTED);
    };
    callbacks.on_vad_change = [this](bool speaking) {
        xEventGroupSetBits(event_group_, MAIN_EVENT_VAD_CHANGE);
    };
    audio_service_.SetCallbacks(callbacks);

    // Start the main event loop task with priority 3
    xTaskCreate([](void* arg) {
        ((Application*)arg)->MainEventLoop();
        vTaskDelete(NULL);
    }, "main_event_loop", 2048 * 4, this, 3, &main_event_loop_task_handle_);

    /* Start the clock timer to update the status bar */
    esp_timer_start_periodic(clock_timer_handle_, 1000000);
#if CONFIG_ABO_USB_PROTOCOL
    if (abo_latido_timer_ != nullptr) {
        esp_timer_start_periodic(abo_latido_timer_, 120000);
    }
#endif

#if CONFIG_ABO_USB_PROTOCOL
    // Abo: sin red. No se conecta al WiFi ni consulta OTA; solo se aplican los assets ya grabados.
    display->UpdateStatusBar(true);
    CheckAssetsVersion();
    Ota ota;
#else
    /* Wait for the network to be ready */
    board.StartNetwork();

    // Update the status bar immediately to show the network state
    display->UpdateStatusBar(true);

    // Check for new assets version
    CheckAssetsVersion();

    // Check for new firmware version or get the MQTT broker address
    Ota ota;
    CheckNewVersion(ota);
#endif

    // Initialize the protocol
    display->SetStatus(Lang::Strings::LOADING_PROTOCOL);

    // Add MCP common tools before initializing the protocol
    auto& mcp_server = McpServer::GetInstance();
    mcp_server.AddCommonTools();
    mcp_server.AddUserOnlyTools();

#if CONFIG_ABO_USB_PROTOCOL
    {
        Settings settings("abo", false);
        abo_atento_ = settings.GetInt("atento", 1) != 0;
    }
    protocol_ = std::make_unique<UsbProtocol>();
#else
    if (ota.HasMqttConfig()) {
        protocol_ = std::make_unique<MqttProtocol>();
    } else if (ota.HasWebsocketConfig()) {
        protocol_ = std::make_unique<WebsocketProtocol>();
    } else {
        ESP_LOGW(TAG, "No protocol specified in the OTA config, using MQTT");
        protocol_ = std::make_unique<MqttProtocol>();
    }
#endif

    protocol_->OnConnected([this]() {
        DismissAlert();
    });

    protocol_->OnNetworkError([this](const std::string& message) {
        last_error_message_ = message;
        xEventGroupSetBits(event_group_, MAIN_EVENT_ERROR);
    });
    protocol_->OnIncomingAudio([this](std::unique_ptr<AudioStreamPacket> packet) {
#if CONFIG_ABO_USB_PROTOCOL
        // Abo: la alarma de un aviso llega por audio con el robot en reposo
        if (device_state_ == kDeviceStateIdle && abo_alerta_) {
            audio_service_.PushPacketToDecodeQueue(std::move(packet));
            return;
        }
#endif
        if (device_state_ == kDeviceStateSpeaking) {
            audio_service_.PushPacketToDecodeQueue(std::move(packet));
        }
    });
    protocol_->OnAudioChannelOpened([this, codec, &board]() {
        board.SetPowerSaveMode(false);
        if (protocol_->server_sample_rate() != codec->output_sample_rate()) {
            ESP_LOGW(TAG, "Server sample rate %d does not match device output sample rate %d, resampling may cause distortion",
                protocol_->server_sample_rate(), codec->output_sample_rate());
        }
    });
    protocol_->OnAudioChannelClosed([this, &board]() {
        board.SetPowerSaveMode(true);
        Schedule([this]() {
            auto display = Board::GetInstance().GetDisplay();
            display->SetChatMessage("system", "");
            SetDeviceState(kDeviceStateIdle);
        });
    });
    protocol_->OnIncomingJson([this, display](const cJSON* root) {
        // Parse JSON data
        auto type = cJSON_GetObjectItem(root, "type");
        if (strcmp(type->valuestring, "tts") == 0) {
            auto state = cJSON_GetObjectItem(root, "state");
            if (strcmp(state->valuestring, "start") == 0) {
                Schedule([this]() {
                    aborted_ = false;
                    if (device_state_ == kDeviceStateIdle || device_state_ == kDeviceStateListening) {
                        SetDeviceState(kDeviceStateSpeaking);
                    }
                });
            } else if (strcmp(state->valuestring, "stop") == 0) {
                Schedule([this]() {
                    if (device_state_ == kDeviceStateSpeaking) {
                        if (listening_mode_ == kListeningModeManualStop) {
                            SetDeviceState(kDeviceStateIdle);
                        } else {
                            SetDeviceState(kDeviceStateListening);
                        }
                    }
                });
            } else if (strcmp(state->valuestring, "sentence_start") == 0) {
                auto text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text)) {
                    ESP_LOGI(TAG, "<< %s", text->valuestring);
                    Schedule([this, display, message = std::string(text->valuestring)]() {
                        display->SetChatMessage("assistant", message.c_str());
                    });
                }
            }
        } else if (strcmp(type->valuestring, "stt") == 0) {
            auto text = cJSON_GetObjectItem(root, "text");
            if (cJSON_IsString(text)) {
                ESP_LOGI(TAG, ">> %s", text->valuestring);
                Schedule([this, display, message = std::string(text->valuestring)]() {
                    display->SetChatMessage("user", message.c_str());
                });
            }
        } else if (strcmp(type->valuestring, "llm") == 0) {
            auto emotion = cJSON_GetObjectItem(root, "emotion");
            if (cJSON_IsString(emotion)) {
                Schedule([this, display, emotion_str = std::string(emotion->valuestring)]() {
#if CONFIG_ABO_USB_PROTOCOL
                    abo_emocion_ = emotion_str;
                    abo_ojos_altos_ = false;
                    AboCara(emotion_str.c_str());
#else
                    display->SetEmotion(emotion_str.c_str());
#endif
                });
            }
        } else if (strcmp(type->valuestring, "mcp") == 0) {
            auto payload = cJSON_GetObjectItem(root, "payload");
            if (cJSON_IsObject(payload)) {
                McpServer::GetInstance().ParseMessage(payload);
            }
        } else if (strcmp(type->valuestring, "system") == 0) {
            auto command = cJSON_GetObjectItem(root, "command");
            if (cJSON_IsString(command)) {
                ESP_LOGI(TAG, "System command: %s", command->valuestring);
                if (strcmp(command->valuestring, "reboot") == 0) {
                    // Do a reboot if user requests a OTA update
                    Schedule([this]() {
                        Reboot();
                    });
                } else {
                    ESP_LOGW(TAG, "Unknown system command: %s", command->valuestring);
                }
            }
#if CONFIG_ABO_USB_PROTOCOL
        } else if (strcmp(type->valuestring, "abo_hora") == 0) {
            // La hora del computador: el robot no tiene red ni reloj propio
            auto epoch = cJSON_GetObjectItem(root, "epoch");
            auto tz_min = cJSON_GetObjectItem(root, "tz_min");
            if (cJSON_IsNumber(epoch)) {
                if (cJSON_IsNumber(tz_min)) {
                    int m = tz_min->valueint;           // minutos respecto de UTC (Chile: -180)
                    char tz[24];
                    snprintf(tz, sizeof(tz), "ABO%c%d:%02d", m <= 0 ? '+' : '-', abs(m) / 60, abs(m) % 60);
                    setenv("TZ", tz, 1);
                    tzset();
                }
                struct timeval tv = { .tv_sec = (time_t)epoch->valuedouble, .tv_usec = 0 };
                settimeofday(&tv, nullptr);
                has_server_time_ = true;
            }
        } else if (strcmp(type->valuestring, "abo_panel") == 0) {
            auto hoy = cJSON_GetObjectItem(root, "hoy");
            auto tareas = cJSON_GetObjectItem(root, "tareas");
            auto proximo = cJSON_GetObjectItem(root, "proximo");
            auto notas = cJSON_GetObjectItem(root, "notas");
            auto reportes = cJSON_GetObjectItem(root, "reportes");
            Schedule([this, hoy_s = std::string(cJSON_IsString(hoy) ? hoy->valuestring : ""),
                      tareas_s = std::string(cJSON_IsString(tareas) ? tareas->valuestring : ""),
                      proximo_s = std::string(cJSON_IsString(proximo) ? proximo->valuestring : ""),
                      notas_s = std::string(cJSON_IsString(notas) ? notas->valuestring : ""),
                      reportes_s = std::string(cJSON_IsString(reportes) ? reportes->valuestring : "")]() {
                abo_hoy_ = hoy_s;
                abo_tareas_ = tareas_s;
                abo_proximo_ = proximo_s;
                abo_notas_ = notas_s;
                abo_reportes_ = reportes_s;
                if (device_state_ == kDeviceStateIdle && !abo_alerta_ && abo_texto_hasta_ == 0) {
                    AboMostrarVista();
                }
            });
        } else if (strcmp(type->valuestring, "abo_gesto") == 0) {
            // Un gesto de Abo por unos segundos (baila, asiente, niega, se marea, teclea…), elegido por el puente
            auto nombre = cJSON_GetObjectItem(root, "nombre");
            auto segundos = cJSON_GetObjectItem(root, "segundos");
            bool espejo = cJSON_IsTrue(cJSON_GetObjectItem(root, "espejo"));
            if (cJSON_IsString(nombre)) {
                Schedule([this, espejo, nombre_s = std::string(nombre->valuestring),
                          ms = (int64_t)((cJSON_IsNumber(segundos) ? segundos->valuedouble : 3.0) * 1000)]() {
                    if (espejo && (abo_alerta_ || device_state_ != kDeviceStateIdle)) {
                        return;     // la cara de la ventana no tapa un aviso ni una conversación del robot
                    }
                    if (nombre_s.empty() || ms <= 0) {
                        // Termina el gesto (por ejemplo, la ventana dejó la cara que el robot copiaba)
                        abo_gesto_hasta_ = 0;
                        AboCaraDelEstado();
                        return;
                    }
                    abo_gesto_hasta_ = esp_timer_get_time() / 1000 + ms;
                    Board::GetInstance().GetDisplay()->SetEmotion(nombre_s.c_str());
                });
            }
        } else if (strcmp(type->valuestring, "abo_atento") == 0) {
            // El micrófono de la ventana cambió: el robot lo refleja (micrófono claro o tachado), sin sonido
            bool atento = cJSON_IsTrue(cJSON_GetObjectItem(root, "atento"));
            Schedule([this, atento]() {
                if (atento == abo_atento_) {
                    return;
                }
                abo_atento_ = atento;
                {
                    Settings settings("abo", true);
                    settings.SetInt("atento", abo_atento_ ? 1 : 0);
                }
                if (device_state_ == kDeviceStateIdle) {
                    AboCara(AboCaraReposo());
                    AboAplicarReposo();
                }
            });
        } else if (strcmp(type->valuestring, "abo_texto") == 0) {
            // Una línea bajo la cara por unos segundos (el clima, un saludo, «llegó un correo»); después vuelve lo de antes
            auto texto = cJSON_GetObjectItem(root, "texto");
            auto segundos = cJSON_GetObjectItem(root, "segundos");
            if (cJSON_IsString(texto)) {
                Schedule([this, texto_s = std::string(texto->valuestring),
                          ms = (int64_t)((cJSON_IsNumber(segundos) ? segundos->valuedouble : 6.0) * 1000)]() {
                    if (device_state_ != kDeviceStateIdle || abo_alerta_ || abo_vista_ != 0) {
                        return;     // no tapa una conversación, un aviso ni una vista
                    }
                    abo_texto_hasta_ = esp_timer_get_time() / 1000 + ms;
                    Board::GetInstance().GetDisplay()->SetChatMessage("system", texto_s.c_str());
                });
            }
        } else if (strcmp(type->valuestring, "abo_espejo") == 0) {
            // El espejo de la ventana: correos y Teams sin mirar, y el anillo del temporizador, pomodoro o reunión
            auto correo = cJSON_GetObjectItem(root, "correo");
            auto chat = cJSON_GetObjectItem(root, "chat");
            auto anillo = cJSON_GetObjectItem(root, "anillo");
            auto color = cJSON_GetObjectItem(root, "color");
            auto ocupado = cJSON_GetObjectItem(root, "ocupado");
            std::string ocupado_s = cJSON_IsString(ocupado) ? ocupado->valuestring : "";
            int c = cJSON_IsNumber(correo) ? correo->valueint : 0;
            int h = cJSON_IsNumber(chat) ? chat->valueint : 0;
            int a = cJSON_IsNumber(anillo) ? anillo->valueint : -1;
            uint32_t col = cJSON_IsNumber(color) ? (uint32_t)color->valuedouble : 0x7EE2B2;
            Schedule([this, c, h, a, col, ocupado_s]() {
                if (ocupado_s.empty() == abo_ocupado_) {          // cambió: en reunión o «no molestar» no se escucha
                    abo_ocupado_ = !ocupado_s.empty();
                    if (device_state_ == kDeviceStateIdle) {
                        AboAplicarReposo();
                    }
                }
                bool antes = abo_correo_ > 0 || abo_chat_ > 0;
                bool ahora = c > 0 || h > 0;
                abo_correo_ = c;
                abo_chat_ = h;
                Board::GetInstance().GetDisplay()->SetAboEspejo(c, h, a, col, ocupado_s.c_str());
                if (antes != ahora && device_state_ == kDeviceStateIdle) {
                    Board::GetInstance().GetLed()->OnStateChanged();
                }
            });
        } else if (strcmp(type->valuestring, "abo_vista") == 0) {
            // El puente abre una vista (por ejemplo, los reportes cuando terminan de actualizarse)
            auto vista = cJSON_GetObjectItem(root, "vista");
            if (cJSON_IsString(vista)) {
                Schedule([this, vista_s = std::string(vista->valuestring)]() {
                    const char* nombres[] = {"cara", "hoy", "tareas", "notas", "reportes"};
                    for (int i = 0; i < 5; i++) {
                        if (vista_s == nombres[i] && device_state_ == kDeviceStateIdle) {
                            abo_alerta_ = false;
                            abo_vista_ = i;
                            AboMostrarVista();
                        }
                    }
                });
            }
        } else if (strcmp(type->valuestring, "abo_despertar") == 0) {
            // El oído local del puente oyó «oye Abo»: se abre la conversación, como al apretar el botón
            Schedule([this]() {
                if (device_state_ == kDeviceStateIdle && abo_atento_) {
                    ToggleChatState();
                }
            });
        } else if (strcmp(type->valuestring, "abo_aviso") == 0) {
            auto titulo = cJSON_GetObjectItem(root, "titulo");
            auto texto = cJSON_GetObjectItem(root, "texto");
            auto emocion = cJSON_GetObjectItem(root, "emocion");
            Schedule([this, titulo_s = std::string(cJSON_IsString(titulo) ? titulo->valuestring : "Aviso"),
                      texto_s = std::string(cJSON_IsString(texto) ? texto->valuestring : ""),
                      emocion_s = std::string(cJSON_IsString(emocion) ? emocion->valuestring : "surprised")]() {
                auto display = Board::GetInstance().GetDisplay();
                abo_vista_ = 0;
                abo_alerta_ = true;
                abo_alerta_hasta_ = esp_timer_get_time() / 1000 + 5 * 60 * 1000;
                display->HideAboView();
                Alert(titulo_s.c_str(), texto_s.c_str(), emocion_s.c_str());     // la alarma la manda el puente
                Board::GetInstance().GetLed()->OnStateChanged();     // la luz respira hasta que se atienda
            });
#endif
        } else if (strcmp(type->valuestring, "alert") == 0) {
            auto status = cJSON_GetObjectItem(root, "status");
            auto message = cJSON_GetObjectItem(root, "message");
            auto emotion = cJSON_GetObjectItem(root, "emotion");
            if (cJSON_IsString(status) && cJSON_IsString(message) && cJSON_IsString(emotion)) {
                Alert(status->valuestring, message->valuestring, emotion->valuestring, Lang::Sounds::OGG_VIBRATION);
            } else {
                ESP_LOGW(TAG, "Alert command requires status, message and emotion");
            }
#if CONFIG_RECEIVE_CUSTOM_MESSAGE
        } else if (strcmp(type->valuestring, "custom") == 0) {
            auto payload = cJSON_GetObjectItem(root, "payload");
            ESP_LOGI(TAG, "Received custom message: %s", cJSON_PrintUnformatted(root));
            if (cJSON_IsObject(payload)) {
                Schedule([this, display, payload_str = std::string(cJSON_PrintUnformatted(payload))]() {
                    display->SetChatMessage("system", payload_str.c_str());
                });
            } else {
                ESP_LOGW(TAG, "Invalid custom message format: missing payload");
            }
#endif
        } else {
            ESP_LOGW(TAG, "Unknown message type: %s", type->valuestring);
        }
    });
    bool protocol_started = protocol_->Start();

    SystemInfo::PrintHeapStats();
    SetDeviceState(kDeviceStateIdle);

    has_server_time_ = ota.HasServerTime();
    if (protocol_started) {
        std::string message = std::string(Lang::Strings::VERSION) + ota.GetCurrentVersion();
        display->ShowNotification(message.c_str());
        display->SetChatMessage("system", "");
        // Play the success sound to indicate the device is ready
        audio_service_.PlaySound(Lang::Sounds::OGG_SUCCESS);
    }
}

// Add a async task to MainLoop
void Application::Schedule(std::function<void()> callback) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        main_tasks_.push_back(std::move(callback));
    }
    xEventGroupSetBits(event_group_, MAIN_EVENT_SCHEDULE);
}

// The Main Event Loop controls the chat state and websocket connection
// If other tasks need to access the websocket or chat state,
// they should use Schedule to call this function
void Application::MainEventLoop() {
    while (true) {
        auto bits = xEventGroupWaitBits(event_group_, MAIN_EVENT_SCHEDULE |
            MAIN_EVENT_SEND_AUDIO |
            MAIN_EVENT_WAKE_WORD_DETECTED |
            MAIN_EVENT_VAD_CHANGE |
            MAIN_EVENT_CLOCK_TICK |
            MAIN_EVENT_ERROR, pdTRUE, pdFALSE, portMAX_DELAY);

        if (bits & MAIN_EVENT_ERROR) {
            SetDeviceState(kDeviceStateIdle);
            Alert(Lang::Strings::ERROR, last_error_message_.c_str(), "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
        }

        if (bits & MAIN_EVENT_SEND_AUDIO) {
            while (auto packet = audio_service_.PopPacketFromSendQueue()) {
                if (protocol_ && !protocol_->SendAudio(std::move(packet))) {
                    break;
                }
            }
        }

        if (bits & MAIN_EVENT_WAKE_WORD_DETECTED) {
            OnWakeWordDetected();
        }

        if (bits & MAIN_EVENT_VAD_CHANGE) {
            if (device_state_ == kDeviceStateListening) {
                auto led = Board::GetInstance().GetLed();
                led->OnStateChanged();
            }
        }

        if (bits & MAIN_EVENT_SCHEDULE) {
            std::unique_lock<std::mutex> lock(mutex_);
            auto tasks = std::move(main_tasks_);
            lock.unlock();
            for (auto& task : tasks) {
                task();
            }
        }

        if (bits & MAIN_EVENT_CLOCK_TICK) {
            clock_ticks_++;
            auto display = Board::GetInstance().GetDisplay();
            display->UpdateStatusBar();
#if CONFIG_ABO_USB_PROTOCOL
            if (abo_alerta_ && abo_alerta_hasta_ != 0 && esp_timer_get_time() / 1000 > abo_alerta_hasta_) {
                AboQuitarAlerta();
            }
            if (abo_gesto_hasta_ != 0 && !AboGestoActivo()) {
                abo_gesto_hasta_ = 0;
                AboCaraDelEstado();
            }
            if (abo_texto_hasta_ != 0 && esp_timer_get_time() / 1000 > abo_texto_hasta_) {
                abo_texto_hasta_ = 0;
                if (device_state_ == kDeviceStateIdle && !abo_alerta_ && abo_vista_ == 0) {
                    Board::GetInstance().GetDisplay()->SetChatMessage("system", abo_proximo_.c_str());
                }
            }
#endif
        
            // Print the debug info every 10 seconds
            if (clock_ticks_ % 10 == 0) {
                // SystemInfo::PrintTaskCpuUsage(pdMS_TO_TICKS(1000));
                // SystemInfo::PrintTaskList();
                SystemInfo::PrintHeapStats();
            }
        }
    }
}

void Application::OnWakeWordDetected() {
    if (!protocol_) {
        return;
    }

    if (device_state_ == kDeviceStateIdle) {
        audio_service_.EncodeWakeWord();

        if (!protocol_->IsAudioChannelOpened()) {
            SetDeviceState(kDeviceStateConnecting);
            if (!protocol_->OpenAudioChannel()) {
                audio_service_.EnableWakeWordDetection(true);
                return;
            }
        }

        auto wake_word = audio_service_.GetLastWakeWord();
        ESP_LOGI(TAG, "Wake word detected: %s", wake_word.c_str());
#if CONFIG_SEND_WAKE_WORD_DATA
        // Encode and send the wake word data to the server
        while (auto packet = audio_service_.PopWakeWordPacket()) {
            protocol_->SendAudio(std::move(packet));
        }
        // Set the chat state to wake word detected
        protocol_->SendWakeWordDetected(wake_word);
        SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
#else
        SetListeningMode(aec_mode_ == kAecOff ? kListeningModeAutoStop : kListeningModeRealtime);
        // Play the pop up sound to indicate the wake word is detected
        audio_service_.PlaySound(Lang::Sounds::OGG_POPUP);
#endif
    } else if (device_state_ == kDeviceStateSpeaking) {
        AbortSpeaking(kAbortReasonWakeWordDetected);
    } else if (device_state_ == kDeviceStateActivating) {
        SetDeviceState(kDeviceStateIdle);
    }
}

void Application::AbortSpeaking(AbortReason reason) {
    ESP_LOGI(TAG, "Abort speaking");
    aborted_ = true;
    if (protocol_) {
        protocol_->SendAbortSpeaking(reason);
    }
}

void Application::SetListeningMode(ListeningMode mode) {
    listening_mode_ = mode;
    SetDeviceState(kDeviceStateListening);
}

void Application::SetDeviceState(DeviceState state) {
    if (device_state_ == state) {
        return;
    }
    
    clock_ticks_ = 0;
    auto previous_state = device_state_;
    device_state_ = state;
    ESP_LOGI(TAG, "STATE: %s", STATE_STRINGS[device_state_]);

    // Send the state change event
    DeviceStateEventManager::GetInstance().PostStateChangeEvent(previous_state, state);

    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    auto led = board.GetLed();
    led->OnStateChanged();
#if CONFIG_ABO_USB_PROTOCOL
    abo_alerta_ = false;
    if (state == kDeviceStateConnecting) {
        abo_gesto_hasta_ = 0;     // empieza una conversación: la cara que copiaba de la ventana deja paso
    }
    if (state == kDeviceStateSpeaking) {
        abo_emocion_ = "neutral";  // hasta que el modelo mande la suya
    }
    abo_ojos_altos_ = false;
    if (state == kDeviceStateIdle) {
        led->OnStateChanged();    // ya sin el aviso: la luz respira solo si queda correo o Teams sin mirar
    }
    if (state != kDeviceStateIdle) {
        abo_vista_ = 0;
        display->HideAboView();
    }
#endif
    switch (state) {
        case kDeviceStateUnknown:
        case kDeviceStateIdle:
            display->SetStatus(Lang::Strings::STANDBY);
#if CONFIG_ABO_USB_PROTOCOL
            // Abo en reposo: atento (micrófono gris: solo espera «oye Abo») o mudo (micrófono tachado: no escucha nada)
            AboCara(AboCaraReposo());
            AboMostrarVista();
            AboAplicarReposo();     // decide también si se escucha «Jarvis»
#else
            display->SetEmotion("neutral");
            audio_service_.EnableVoiceProcessing(false);
            audio_service_.EnableWakeWordDetection(true);
#endif
            break;
        case kDeviceStateConnecting:
            display->SetStatus(Lang::Strings::CONNECTING);
            display->SetEmotion("neutral");
            display->SetChatMessage("system", "");
            break;
        case kDeviceStateListening:
            display->SetStatus(Lang::Strings::LISTENING);
#if CONFIG_ABO_USB_PROTOCOL
            AboCara("abo_escucha");     // micrófono verde: te está escuchando
#else
            display->SetEmotion("neutral");
#endif

#if CONFIG_ABO_USB_PROTOCOL
            // Si venía atento, el procesador de audio ya está andando: igual hay que avisar al servidor que escuche
            if (protocol_) {
                protocol_->SetVigilia(false);
                if (audio_service_.IsAudioProcessorRunning()) {
                    protocol_->SendStartListening(listening_mode_);
                }
            }
#endif
            // Make sure the audio processor is running
            if (!audio_service_.IsAudioProcessorRunning()) {
                // Send the start listening command
                protocol_->SendStartListening(listening_mode_);
                audio_service_.EnableVoiceProcessing(true);
                audio_service_.EnableWakeWordDetection(false);
            }
            break;
        case kDeviceStateSpeaking:
            display->SetStatus(Lang::Strings::SPEAKING);

            if (listening_mode_ != kListeningModeRealtime) {
                audio_service_.EnableVoiceProcessing(false);
                // Only AFE wake word can be detected in speaking mode
                audio_service_.EnableWakeWordDetection(audio_service_.IsAfeWakeWord());
            }
            audio_service_.ResetDecoder();
            break;
        default:
            // Do nothing
            break;
    }
}

void Application::Reboot() {
    ESP_LOGI(TAG, "Rebooting...");
    // Disconnect the audio channel
    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        protocol_->CloseAudioChannel();
    }
    protocol_.reset();
    audio_service_.Stop();

    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
}

bool Application::UpgradeFirmware(Ota& ota, const std::string& url) {
    auto& board = Board::GetInstance();
    auto display = board.GetDisplay();
    
    // Use provided URL or get from OTA object
    std::string upgrade_url = url.empty() ? ota.GetFirmwareUrl() : url;
    std::string version_info = url.empty() ? ota.GetFirmwareVersion() : "(Manual upgrade)";
    
    // Close audio channel if it's open
    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        ESP_LOGI(TAG, "Closing audio channel before firmware upgrade");
        protocol_->CloseAudioChannel();
    }
    ESP_LOGI(TAG, "Starting firmware upgrade from URL: %s", upgrade_url.c_str());
    
    Alert(Lang::Strings::OTA_UPGRADE, Lang::Strings::UPGRADING, "download", Lang::Sounds::OGG_UPGRADE);
    vTaskDelay(pdMS_TO_TICKS(3000));

    SetDeviceState(kDeviceStateUpgrading);
    
    std::string message = std::string(Lang::Strings::NEW_VERSION) + version_info;
    display->SetChatMessage("system", message.c_str());

    board.SetPowerSaveMode(false);
    audio_service_.Stop();
    vTaskDelay(pdMS_TO_TICKS(1000));

    bool upgrade_success = ota.StartUpgradeFromUrl(upgrade_url, [display](int progress, size_t speed) {
        std::thread([display, progress, speed]() {
            char buffer[32];
            snprintf(buffer, sizeof(buffer), "%d%% %uKB/s", progress, speed / 1024);
            display->SetChatMessage("system", buffer);
        }).detach();
    });

    if (!upgrade_success) {
        // Upgrade failed, restart audio service and continue running
        ESP_LOGE(TAG, "Firmware upgrade failed, restarting audio service and continuing operation...");
        audio_service_.Start(); // Restart audio service
        board.SetPowerSaveMode(true); // Restore power save mode
        Alert(Lang::Strings::ERROR, Lang::Strings::UPGRADE_FAILED, "circle_xmark", Lang::Sounds::OGG_EXCLAMATION);
        vTaskDelay(pdMS_TO_TICKS(3000));
        return false;
    } else {
        // Upgrade success, reboot immediately
        ESP_LOGI(TAG, "Firmware upgrade successful, rebooting...");
        display->SetChatMessage("system", "Upgrade successful, rebooting...");
        vTaskDelay(pdMS_TO_TICKS(1000)); // Brief pause to show message
        Reboot();
        return true;
    }
}

void Application::WakeWordInvoke(const std::string& wake_word) {
    if (device_state_ == kDeviceStateIdle) {
        ToggleChatState();
        Schedule([this, wake_word]() {
            if (protocol_) {
                protocol_->SendWakeWordDetected(wake_word); 
            }
        }); 
    } else if (device_state_ == kDeviceStateSpeaking) {
        Schedule([this]() {
            AbortSpeaking(kAbortReasonNone);
        });
    } else if (device_state_ == kDeviceStateListening) {   
        Schedule([this]() {
            if (protocol_) {
                protocol_->CloseAudioChannel();
            }
        });
    }
}

bool Application::CanEnterSleepMode() {
    if (device_state_ != kDeviceStateIdle) {
        return false;
    }

    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        return false;
    }

    if (!audio_service_.IsIdle()) {
        return false;
    }

    // Now it is safe to enter sleep mode
    return true;
}

void Application::SendMcpMessage(const std::string& payload) {
    if (protocol_ == nullptr) {
        return;
    }

    // Make sure you are using main thread to send MCP message
    if (xTaskGetCurrentTaskHandle() == main_event_loop_task_handle_) {
        protocol_->SendMcpMessage(payload);
    } else {
        Schedule([this, payload = std::move(payload)]() {
            protocol_->SendMcpMessage(payload);
        });
    }
}

void Application::SetAecMode(AecMode mode) {
    aec_mode_ = mode;
    Schedule([this]() {
        auto& board = Board::GetInstance();
        auto display = board.GetDisplay();
        switch (aec_mode_) {
        case kAecOff:
            audio_service_.EnableDeviceAec(false);
            display->ShowNotification(Lang::Strings::RTC_MODE_OFF);
            break;
        case kAecOnServerSide:
            audio_service_.EnableDeviceAec(false);
            display->ShowNotification(Lang::Strings::RTC_MODE_ON);
            break;
        case kAecOnDeviceSide:
            audio_service_.EnableDeviceAec(true);
            display->ShowNotification(Lang::Strings::RTC_MODE_ON);
            break;
        }

        // If the AEC mode is changed, close the audio channel
        if (protocol_ && protocol_->IsAudioChannelOpened()) {
            protocol_->CloseAudioChannel();
        }
    });
}

void Application::PlaySound(const std::string_view& sound) {
    audio_service_.PlaySound(sound);
}