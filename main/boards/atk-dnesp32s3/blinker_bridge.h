#ifndef BLINKER_BRIDGE_H_
#define BLINKER_BRIDGE_H_

#include <atomic>
#include <memory>
#include <string>

#include <mqtt.h>

class ServoLightController;

class BlinkerBridge {
public:
    explicit BlinkerBridge(ServoLightController* light_controller);
    ~BlinkerBridge();

    BlinkerBridge(const BlinkerBridge&) = delete;
    BlinkerBridge& operator=(const BlinkerBridge&) = delete;

    // Starts authentication and MQTT in a background task after XiaoZhi Wi-Fi
    // is ready, so App connectivity cannot block audio startup.
    void Start();

private:
    static constexpr const char* TAG = "blinker";

    ServoLightController* light_controller_;
    std::unique_ptr<Mqtt> mqtt_;
    std::atomic<bool> started_{false};
    std::atomic<bool> stopping_{false};

    std::string device_name_;
    std::string mqtt_host_;
    std::string mqtt_username_;
    std::string mqtt_password_;
    std::string subscribe_topic_;
    std::string publish_topic_;
    int mqtt_port_ = 1883;

    static void StartTaskEntry(void* context);
    bool Authenticate();
    bool ConnectMqtt();
    void HandleMessage(const std::string& payload);
    void SendOnlineState(const std::string& target);
    void SendConfigurationState(const std::string& target);
    void SendButtonResult(const std::string& target, bool accepted);
    bool PublishData(const std::string& target, const std::string& data_json);
};

#endif  // BLINKER_BRIDGE_H_
