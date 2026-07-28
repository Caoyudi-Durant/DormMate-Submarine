#include "blinker_bridge.h"

#include "blinker_secret.h"
#include "servo_light_controller.h"
#include "board.h"

#include <cstdlib>
#include <cstring>

#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

BlinkerBridge::BlinkerBridge(ServoLightController* light_controller)
    : light_controller_(light_controller) {
}

BlinkerBridge::~BlinkerBridge() {
    stopping_.store(true);
    if (mqtt_ != nullptr) {
        mqtt_->Disconnect();
    }
}

void BlinkerBridge::Start() {
    if (started_.exchange(true)) {
        ESP_LOGW(TAG, "Blinker bridge is already started");
        return;
    }
    if (xTaskCreate(StartTaskEntry, "blinker_start", 6144, this, 3, nullptr) != pdPASS) {
        started_.store(false);
        ESP_LOGE(TAG, "Failed to create Blinker startup task");
    }
}

void BlinkerBridge::StartTaskEntry(void* context) {
    auto* self = static_cast<BlinkerBridge*>(context);
    while (!self->stopping_.load()) {
        if (self->Authenticate() && self->ConnectMqtt()) {
            break;
        }

        self->mqtt_.reset();
        ESP_LOGW(TAG, "Blinker startup failed; retrying in 10 seconds");
        for (int i = 0; i < 100 && !self->stopping_.load(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    vTaskDelete(nullptr);
}

bool BlinkerBridge::Authenticate() {
    const std::string auth_key = BLINKER_AUTH_KEY;
    if (auth_key.empty() || auth_key == "REPLACE_WITH_BLINKER_SECRET") {
        ESP_LOGE(TAG, "Blinker Secret Key is not configured");
        return false;
    }

    const std::string url =
        "https://iot.diandeng.tech/api/v1/user/device/diy/auth?authKey=" +
        auth_key + "&protocol=mqtt";
    auto http = Board::GetInstance().GetNetwork()->CreateHttp(1);
    http->SetTimeout(15000);
    http->SetHeader("Accept", "application/json");

    ESP_LOGI(TAG, "Authenticating Blinker device");
    if (!http->Open("GET", url)) {
        ESP_LOGE(TAG, "Blinker authentication request failed");
        return false;
    }
    if (http->GetStatusCode() != 200) {
        ESP_LOGE(TAG, "Blinker authentication HTTP status: %d",
                 http->GetStatusCode());
        return false;
    }

    const std::string response = http->ReadAll();
    cJSON* root = cJSON_Parse(response.c_str());
    if (root == nullptr) {
        ESP_LOGE(TAG, "Blinker authentication returned invalid JSON");
        return false;
    }

    cJSON* message = cJSON_GetObjectItem(root, "message");
    cJSON* detail = cJSON_GetObjectItem(root, "detail");
    cJSON* device_name = cJSON_GetObjectItem(detail, "deviceName");
    cJSON* host = cJSON_GetObjectItem(detail, "host");
    cJSON* port = cJSON_GetObjectItem(detail, "port");
    cJSON* username = cJSON_GetObjectItem(detail, "iotId");
    cJSON* password = cJSON_GetObjectItem(detail, "iotToken");

    const bool valid = cJSON_IsNumber(message) && message->valueint == 1000 &&
        cJSON_IsObject(detail) && cJSON_IsString(device_name) &&
        cJSON_IsString(host) && (cJSON_IsString(port) || cJSON_IsNumber(port)) &&
        cJSON_IsString(username) && cJSON_IsString(password);
    if (!valid) {
        ESP_LOGE(TAG, "Blinker authentication response is missing fields");
        cJSON_Delete(root);
        return false;
    }

    device_name_ = device_name->valuestring;
    mqtt_host_ = host->valuestring;
    mqtt_username_ = username->valuestring;
    mqtt_password_ = password->valuestring;
    mqtt_port_ = cJSON_IsString(port) ? std::atoi(port->valuestring) : port->valueint;
    cJSON_Delete(root);

    const std::string mqtt_prefix = "mqtt://";
    if (mqtt_host_.rfind(mqtt_prefix, 0) == 0) {
        mqtt_host_.erase(0, mqtt_prefix.size());
    }
    while (!mqtt_host_.empty() && mqtt_host_.back() == '/') {
        mqtt_host_.pop_back();
    }
    if (mqtt_host_.empty() || mqtt_port_ <= 0 || mqtt_port_ > 65535) {
        ESP_LOGE(TAG, "Blinker returned an invalid MQTT endpoint");
        return false;
    }

    subscribe_topic_ = "/device/" + device_name_ + "/r";
    publish_topic_ = "/device/" + device_name_ + "/s";
    ESP_LOGI(TAG, "Blinker authentication succeeded for device %.8s...",
             device_name_.c_str());
    return true;
}

bool BlinkerBridge::ConnectMqtt() {
    mqtt_ = Board::GetInstance().GetNetwork()->CreateMqtt(1);
    mqtt_->SetKeepAlive(120);

    mqtt_->OnConnected([this]() {
        ESP_LOGI(TAG, "Blinker MQTT connected");
        if (!mqtt_->Subscribe(subscribe_topic_)) {
            ESP_LOGE(TAG, "Failed to subscribe to Blinker command topic");
        } else {
            ESP_LOGI(TAG, "Blinker command topic subscribed");
        }
    });
    mqtt_->OnDisconnected([this]() {
        if (!stopping_.load()) {
            ESP_LOGW(TAG, "Blinker MQTT disconnected; client will reconnect");
        }
    });
    mqtt_->OnError([](const std::string& error) {
        ESP_LOGE(TAG, "Blinker MQTT error: %s", error.c_str());
    });
    mqtt_->OnMessage([this](const std::string&, const std::string& payload) {
        HandleMessage(payload);
    });

    ESP_LOGI(TAG, "Connecting Blinker MQTT to %s:%d",
             mqtt_host_.c_str(), mqtt_port_);
    if (!mqtt_->Connect(mqtt_host_, mqtt_port_, device_name_,
                        mqtt_username_, mqtt_password_)) {
        ESP_LOGE(TAG, "Blinker MQTT connection failed");
        return false;
    }
    return true;
}

void BlinkerBridge::HandleMessage(const std::string& payload) {
    if (payload.size() > 1024) {
        ESP_LOGW(TAG, "Ignoring oversized Blinker message");
        return;
    }
    ESP_LOGI(TAG, "Blinker RX: %s", payload.c_str());

    cJSON* root = cJSON_Parse(payload.c_str());
    if (root == nullptr) {
        ESP_LOGW(TAG, "Ignoring invalid Blinker JSON");
        return;
    }

    cJSON* from_device = cJSON_GetObjectItem(root, "fromDevice");
    cJSON* data = cJSON_GetObjectItem(root, "data");
    cJSON* parsed_data = nullptr;
    if (cJSON_IsString(data)) {
        parsed_data = cJSON_Parse(data->valuestring);
        data = parsed_data;
    }

    if (cJSON_IsObject(data)) {
        cJSON* get = cJSON_GetObjectItem(data, "get");
        if (cJSON_IsString(get) && std::strcmp(get->valuestring, "state") == 0 &&
            cJSON_IsString(from_device)) {
            SendOnlineState(from_device->valuestring);
        }

        cJSON* button = cJSON_GetObjectItem(data, "btn-light");
        // Keep compatibility with an easy-to-miss space in an App widget key.
        // The preferred key remains "btn-light".
        if (button == nullptr) {
            button = cJSON_GetObjectItem(data, "btn- light");
        }
        if (cJSON_IsString(button) &&
            (std::strcmp(button->valuestring, "tap") == 0 ||
             std::strcmp(button->valuestring, "press") == 0 ||
             std::strcmp(button->valuestring, "on") == 0 ||
             std::strcmp(button->valuestring, "off") == 0)) {
            const bool accepted = light_controller_ != nullptr &&
                light_controller_->TriggerFromBlinker();
            if (cJSON_IsString(from_device)) {
                SendButtonResult(from_device->valuestring, accepted);
            }
        }

        bool config_command = false;
        bool config_accepted = true;
        static constexpr const char* kSliderKeys[] = {
            "ran-time", "ran-pulse-a", "ran-pulse-b", "ran-gpio",
        };
        for (const char* key : kSliderKeys) {
            cJSON* item = cJSON_GetObjectItem(data, key);
            if (cJSON_IsNumber(item)) {
                config_command = true;
                config_accepted = light_controller_ != nullptr &&
                    light_controller_->SetBlinkerSlider(key, item->valueint) &&
                    config_accepted;
            }
        }

        cJSON* reverse = cJSON_GetObjectItem(data, "btn-reverse");
        if (cJSON_IsString(reverse) &&
            (std::strcmp(reverse->valuestring, "on") == 0 ||
             std::strcmp(reverse->valuestring, "off") == 0)) {
            config_command = true;
            config_accepted = light_controller_ != nullptr &&
                light_controller_->SetDirectionReversed(
                    std::strcmp(reverse->valuestring, "on") == 0) &&
                config_accepted;
        }

        auto was_tapped = [data](const char* key) {
            cJSON* item = cJSON_GetObjectItem(data, key);
            return cJSON_IsString(item) &&
                (std::strcmp(item->valuestring, "tap") == 0 ||
                 std::strcmp(item->valuestring, "press") == 0);
        };
        if (was_tapped("btn-save")) {
            config_command = true;
            config_accepted = light_controller_ != nullptr &&
                light_controller_->SaveBlinkerConfiguration() && config_accepted;
        }
        if (was_tapped("btn-default")) {
            config_command = true;
            config_accepted = light_controller_ != nullptr &&
                light_controller_->RestoreBlinkerDefaults() && config_accepted;
        }
        if (was_tapped("btn-status")) {
            config_command = true;
        }

        if (config_command && cJSON_IsString(from_device)) {
            if (!config_accepted) {
                ESP_LOGW(TAG, "Blinker configuration command rejected (busy, invalid value, or unsafe GPIO)");
            }
            SendConfigurationState(from_device->valuestring);
        }
    }

    if (parsed_data != nullptr) {
        cJSON_Delete(parsed_data);
    }
    cJSON_Delete(root);
}

bool BlinkerBridge::PublishData(const std::string& target,
                                const std::string& data_json) {
    if (mqtt_ == nullptr || !mqtt_->IsConnected() || target.empty()) {
        return false;
    }
    const std::string payload =
        "{\"toDevice\":\"" + target + "\",\"data\":" + data_json + "}";
    if (payload.size() > 1024) {
        return false;
    }
    return mqtt_->Publish(publish_topic_, payload);
}

void BlinkerBridge::SendOnlineState(const std::string& target) {
    std::string data = "{\"state\":\"online\"}";
    if (light_controller_ != nullptr) {
        const std::string config = light_controller_->GetBlinkerConfigurationJson();
        if (config.size() >= 2 && config.front() == '{' && config.back() == '}') {
            data = "{\"state\":\"online\"," + config.substr(1);
        }
    }
    if (!PublishData(target, data)) {
        ESP_LOGW(TAG, "Failed to reply to Blinker heartbeat");
    }
}

void BlinkerBridge::SendConfigurationState(const std::string& target) {
    if (light_controller_ == nullptr ||
        !PublishData(target, light_controller_->GetBlinkerConfigurationJson())) {
        ESP_LOGW(TAG, "Failed to return Blinker configuration state");
    }
}

void BlinkerBridge::SendButtonResult(const std::string& target, bool accepted) {
    const char* result = accepted ? "accepted" : "busy";
    if (!PublishData(target,
        std::string("{\"btn-light\":\"tap\",\"result\":\"") + result + "\"}")) {
        ESP_LOGW(TAG, "Failed to return Blinker button result");
    }
}
