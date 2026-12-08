// Abo: protocolo por el USB nativo del ESP32-S3 (USB-Serial-JTAG), sin red.
//
// El robot no puede abrir conexiones hacia el computador de Abo (firewall corporativo), así que todo viaja por el
// cable. Un puente en el computador (abo-robot/puente/puente_usb.py) recibe estas tramas y las reenvía por WebSocket
// al servidor de Abo en 127.0.0.1. Para el resto del firmware es igual que WebsocketProtocol versión 1.
//
// Trama (ambos sentidos):  AB BA | tipo (1) | largo (2, little-endian) | datos (largo) | suma (1)
//   suma = (tipo + bytes del largo + bytes de los datos) & 0xFF
// Tipos: 0x01 texto JSON, 0x02 audio Opus, 0x10 abrir (robot -> PC, JSON con device_id/client_id/version),
//        0x11 cerrar (robot -> PC), 0x12 abierto (PC -> robot), 0x13 cerrado (PC -> robot), 0x14 latido (PC -> robot,
//        cada 2 s: avisa que el puente está leyendo), 0x20 log (robot -> PC)

#ifndef _USB_PROTOCOL_H_
#define _USB_PROTOCOL_H_

#include "protocol.h"

#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/semphr.h>

#define USB_PROTOCOL_SERVER_HELLO_EVENT (1 << 0)
#define USB_PROTOCOL_BRIDGE_OPENED_EVENT (1 << 1)

class UsbProtocol : public Protocol {
public:
    enum FrameType : uint8_t {
        kFrameText = 0x01,
        kFrameAudio = 0x02,
        kFrameVigilia = 0x03,   // audio de reposo (robot -> PC): solo para el oído «oye Abo» del puente
        kFrameOpen = 0x10,
        kFrameClose = 0x11,
        kFrameOpened = 0x12,
        kFrameClosed = 0x13,
        kFramePing = 0x14,
        kFrameLog = 0x20,
    };

    UsbProtocol();
    ~UsbProtocol();

    bool Start() override;
    bool SendAudio(std::unique_ptr<AudioStreamPacket> packet) override;
    bool OpenAudioChannel() override;
    void CloseAudioChannel() override;
    bool IsAudioChannelOpened() const override;
    void SetVigilia(bool enabled) override { vigilia_ = enabled; }

    // Envía una trama completa; false si el USB no la aceptó dentro del plazo. wait_ms = 0: no espera el candado.
    bool SendFrame(uint8_t type, const uint8_t* data, size_t len, int wait_ms = 100);

    // true mientras llegan latidos del puente; sin puente, los logs no se envían para no trabar al robot.
    bool bridge_alive() const { return bridge_alive_; }

private:
    EventGroupHandle_t event_group_handle_;
    SemaphoreHandle_t tx_mutex_;
    TaskHandle_t reader_task_ = nullptr;
    std::atomic<bool> channel_open_{false};
    std::atomic<bool> bridge_alive_{false};
    std::atomic<bool> vigilia_{false};

    void ReaderLoop();
    void HandleFrame(uint8_t type, const uint8_t* data, size_t len);
    void ParseServerHello(const cJSON* root);
    bool SendText(const std::string& text) override;
    void SendAboEvento(const std::string& text) override {
        SendFrame(kFrameText, (const uint8_t*)text.data(), text.size(), 20);
    }
    std::string GetHelloMessage();
};

#endif
