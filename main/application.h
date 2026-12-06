#ifndef _APPLICATION_H_
#define _APPLICATION_H_

#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include <esp_timer.h>

#include <string>
#include <mutex>
#include <deque>
#include <memory>

#include "protocol.h"
#include "ota.h"
#include "audio_service.h"
#include "device_state_event.h"


#define MAIN_EVENT_SCHEDULE (1 << 0)
#define MAIN_EVENT_SEND_AUDIO (1 << 1)
#define MAIN_EVENT_WAKE_WORD_DETECTED (1 << 2)
#define MAIN_EVENT_VAD_CHANGE (1 << 3)
#define MAIN_EVENT_ERROR (1 << 4)
#define MAIN_EVENT_CHECK_NEW_VERSION_DONE (1 << 5)
#define MAIN_EVENT_CLOCK_TICK (1 << 6)


enum AecMode {
    kAecOff,
    kAecOnDeviceSide,
    kAecOnServerSide,
};

class Application {
public:
    static Application& GetInstance() {
        static Application instance;
        return instance;
    }
    // 删除拷贝构造函数和赋值运算符
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    void Start();
    void MainEventLoop();
    DeviceState GetDeviceState() const { return device_state_; }
    bool IsVoiceDetected() const { return audio_service_.IsVoiceDetected(); }
    void Schedule(std::function<void()> callback);
    void SetDeviceState(DeviceState state);
    void Alert(const char* status, const char* message, const char* emotion = "", const std::string_view& sound = "");
    void DismissAlert();
    void AbortSpeaking(AbortReason reason);
    void ToggleChatState();
    void AboCambiarVista();
    void AboAlternarAtento();   // Abo: Boot apretado largo: atento («oye Abo») <-> mudo     // Abo: doble clic en Boot, en reposo: cara -> Hoy -> Tareas -> cara
    uint32_t AboColorPendiente() const;     // Abo: color de la luz en reposo si hay algo pendiente (0 = nada)
    void StartListening();
    void StopListening();
    void Reboot();
    void WakeWordInvoke(const std::string& wake_word);
    bool UpgradeFirmware(Ota& ota, const std::string& url = "");
    bool CanEnterSleepMode();
    void SendMcpMessage(const std::string& payload);
    void SetAecMode(AecMode mode);
    AecMode GetAecMode() const { return aec_mode_; }
    void PlaySound(const std::string_view& sound);
    AudioService& GetAudioService() { return audio_service_; }

private:
    Application();
    ~Application();

    std::mutex mutex_;
    std::deque<std::function<void()>> main_tasks_;
    std::unique_ptr<Protocol> protocol_;
    EventGroupHandle_t event_group_ = nullptr;
    esp_timer_handle_t clock_timer_handle_ = nullptr;
    volatile DeviceState device_state_ = kDeviceStateUnknown;
    ListeningMode listening_mode_ = kListeningModeAutoStop;
    AecMode aec_mode_ = kAecOff;
    std::string last_error_message_;
    // Abo: lo que manda el puente para las vistas, y la vista que se ve en reposo
    // (0 cara, 1 hoy, 2 tareas, 3 notas, 4 reportes)
    std::string abo_hoy_, abo_tareas_, abo_proximo_, abo_notas_, abo_reportes_;
    int abo_vista_ = 0;
    bool abo_alerta_ = false;
    int64_t abo_alerta_hasta_ = 0;   // el aviso se va solo a los 5 minutos
    void AboQuitarAlerta();
    bool abo_atento_ = true;    // en reposo escucha «oye Abo» (atento) o nada (mudo); se recuerda entre arranques
    const char* AboCaraReposo() const { return abo_atento_ ? "abo_atento" : "abo_reposo"; }
    void AboAplicarReposo();
    // Gesto puesto por el puente (abo_gesto): manda sobre las demás caras hasta que vence; luego vuelve la del estado
    int64_t abo_gesto_hasta_ = 0;
    int abo_correo_ = 0, abo_chat_ = 0;
    bool abo_ocupado_ = false;      // en reunión o «no molestar» (abo_espejo): no se escucha «Jarvis»
    int64_t abo_texto_hasta_ = 0;   // una línea bajo la cara (abo_texto: clima, saludo…) hasta entonces
    // Hablando, los ojos laten con la voz: la emoción del modelo alterna con su variante «_v» (ojos más altos)
    std::string abo_emocion_ = "neutral";
    bool abo_ojos_altos_ = false;
    esp_timer_handle_t abo_latido_timer_ = nullptr;
    void AboLatidoHabla();   // espejo de la ventana: correos y mensajes de Teams sin mirar
    bool AboGestoActivo() const;
    void AboCara(const char* emocion);      // cambia la cara salvo que haya un gesto en curso
    void AboCaraDelEstado();   // hay un aviso en pantalla: no se tapa hasta que se apriete el botón
    void AboMostrarVista();
    AudioService audio_service_;

    bool has_server_time_ = false;
    bool aborted_ = false;
    int clock_ticks_ = 0;
    TaskHandle_t check_new_version_task_handle_ = nullptr;
    TaskHandle_t main_event_loop_task_handle_ = nullptr;

    void OnWakeWordDetected();
    void CheckNewVersion(Ota& ota);
    void CheckAssetsVersion();
    void ShowActivationCode(const std::string& code, const std::string& message);
    void SetListeningMode(ListeningMode mode);
};


class TaskPriorityReset {
public:
    TaskPriorityReset(BaseType_t priority) {
        original_priority_ = uxTaskPriorityGet(NULL);
        vTaskPrioritySet(NULL, priority);
    }
    ~TaskPriorityReset() {
        vTaskPrioritySet(NULL, original_priority_);
    }

private:
    BaseType_t original_priority_;
};

#endif // _APPLICATION_H_
