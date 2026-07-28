#ifndef SERVO_LIGHT_CONTROLLER_H_
#define SERVO_LIGHT_CONTROLLER_H_

#include "mcp_server.h"
#include "settings.h"

#include <atomic>
#include <cstdlib>
#include <string>

#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// Device-side actuator for XiaoZhi v2.0.3.
// Natural-language understanding is handled by XiaoZhi. This class only accepts
// a validated delay in seconds, schedules it without blocking MCP, and moves the
// a 360-degree servo through the same alternating pulse cycle used by the
// verified Arduino sketch (asymmetric.ino).
class ServoLightController {
private:
    static constexpr const char* TAG = "servo_light";
    static constexpr ledc_mode_t kSpeedMode = LEDC_LOW_SPEED_MODE;
    static constexpr ledc_timer_t kTimer = LEDC_TIMER_1;
    static constexpr ledc_channel_t kChannel = LEDC_CHANNEL_1;
    static constexpr ledc_timer_bit_t kResolution = LEDC_TIMER_14_BIT;
    static constexpr uint32_t kPwmFrequencyHz = 50;
    static constexpr uint32_t kPwmPeriodUs = 20000;
    static constexpr uint32_t kServoMinPulseUs = 500;
    static constexpr uint32_t kServoMaxPulseUs = 2400;
    static constexpr UBaseType_t kCommandQueueLength = 16;
    static constexpr int kMinRunTimeMs = 100;
    static constexpr int kMaxRunTimeMs = 2000;
    static constexpr uint32_t kMinConfigPulseUs = 1000;
    static constexpr uint32_t kMaxConfigPulseUs = 2000;

    enum class Action : uint8_t {
        kCancel = 0,
        kTurnOn = 1,
        kTurnOff = 2,
    };

    struct Command {
        Action action;
        int delay_seconds;
        uint32_t request_id;
    };

    gpio_num_t servo_gpio_;
    uint32_t stop_pulse_us_;
    uint32_t direction_a_pulse_us_;
    uint32_t direction_b_pulse_us_;
    int run_time_ms_;
    const gpio_num_t default_servo_gpio_;
    const uint32_t default_stop_pulse_us_;
    const uint32_t default_direction_a_pulse_us_;
    const uint32_t default_direction_b_pulse_us_;
    const int default_run_time_ms_;
    int pending_servo_gpio_;
    bool direction_reversed_ = false;
    bool config_dirty_ = false;
    SemaphoreHandle_t config_mutex_ = nullptr;
    std::atomic<bool> next_go_a_{true};
    QueueHandle_t command_queue_ = nullptr;
    std::atomic<bool> scheduled_{false};
    std::atomic<bool> moving_{false};
    std::atomic<int64_t> deadline_us_{0};
    std::atomic<int> scheduled_action_{static_cast<int>(Action::kCancel)};
    std::atomic<uint32_t> next_request_id_{1};

    static void WorkerEntry(void* context) {
        static_cast<ServoLightController*>(context)->WorkerLoop();
    }

    static int SliderToRunTime(int value) {
        return kMinRunTimeMs +
            value * (kMaxRunTimeMs - kMinRunTimeMs) / 255;
    }

    static int RunTimeToSlider(int value) {
        return (value - kMinRunTimeMs) * 255 /
            (kMaxRunTimeMs - kMinRunTimeMs);
    }

    static uint32_t SliderToPulse(int value) {
        return kMinConfigPulseUs +
            static_cast<uint32_t>(value) *
            (kMaxConfigPulseUs - kMinConfigPulseUs) / 255U;
    }

    static int PulseToSlider(uint32_t value) {
        return static_cast<int>((value - kMinConfigPulseUs) * 255U /
            (kMaxConfigPulseUs - kMinConfigPulseUs));
    }

    static bool IsAllowedServoGpio(int gpio) {
        // These pins belong only to the disabled camera interface on this board.
        // Pins used by LCD, audio, I2C, USB, boot and flash are intentionally absent.
        static constexpr int kAllowed[] = {
            4, 5, 6, 7, 15, 16, 17, 18, 38, 39, 47, 48,
        };
        for (int allowed : kAllowed) {
            if (gpio == allowed) return true;
        }
        return false;
    }

    uint32_t PulseToDuty(uint32_t pulse_us) const {
        if (pulse_us < kServoMinPulseUs) pulse_us = kServoMinPulseUs;
        if (pulse_us > kServoMaxPulseUs) pulse_us = kServoMaxPulseUs;
        const uint32_t max_duty = (1U << static_cast<uint32_t>(kResolution));
        return pulse_us * max_duty / kPwmPeriodUs;
    }

    void SetPulse(uint32_t pulse_us) {
        ESP_ERROR_CHECK(ledc_set_duty(kSpeedMode, kChannel, PulseToDuty(pulse_us)));
        ESP_ERROR_CHECK(ledc_update_duty(kSpeedMode, kChannel));
    }

    static const char* ActionName(Action action) {
        return action == Action::kTurnOn ? "turn_on" :
            (action == Action::kTurnOff ? "turn_off" : "cancel");
    }

    void SaveNextDirection() {
        Settings settings("servo_light", true);
        settings.SetBool("next_go_a", next_go_a_.load());
    }

    void MoveServoOnce(Action action) {
        xSemaphoreTake(config_mutex_, portMAX_DELAY);
        const bool go_a = next_go_a_.load();
        const bool use_a_pulse = go_a != direction_reversed_;
        const uint32_t movement_pulse_us = use_a_pulse
            ? direction_a_pulse_us_ : direction_b_pulse_us_;
        const char direction = use_a_pulse ? 'A' : 'B';

        ESP_LOGI(TAG, "Executing %s: direction %c at %lu us for %d ms",
                 ActionName(action), direction,
                 static_cast<unsigned long>(movement_pulse_us), run_time_ms_);
        moving_.store(true);
        SetPulse(movement_pulse_us);
        vTaskDelay(pdMS_TO_TICKS(run_time_ms_));
        SetPulse(stop_pulse_us_);
        next_go_a_.store(!go_a);
        SaveNextDirection();
        moving_.store(false);
        ESP_LOGI(TAG, "Servo stopped at %lu us; next direction is %c",
                 static_cast<unsigned long>(stop_pulse_us_),
                 next_go_a_.load() ? 'A' : 'B');
        xSemaphoreGive(config_mutex_);
    }

    void SaveConfigurationLocked() {
        Settings settings("servo_light", true);
        settings.SetInt("gpio", static_cast<int>(servo_gpio_));
        settings.SetInt("stop_us", static_cast<int>(stop_pulse_us_));
        settings.SetInt("a_us", static_cast<int>(direction_a_pulse_us_));
        settings.SetInt("b_us", static_cast<int>(direction_b_pulse_us_));
        settings.SetInt("run_ms", run_time_ms_);
        settings.SetBool("reversed", direction_reversed_);
        config_dirty_ = false;
    }

    void LoadConfiguration() {
        Settings settings("servo_light");
        const int stored_gpio = settings.GetInt("gpio", default_servo_gpio_);
        const int stored_stop = settings.GetInt("stop_us", default_stop_pulse_us_);
        const int stored_a = settings.GetInt("a_us", default_direction_a_pulse_us_);
        const int stored_b = settings.GetInt("b_us", default_direction_b_pulse_us_);
        const int stored_run = settings.GetInt("run_ms", default_run_time_ms_);

        servo_gpio_ = static_cast<gpio_num_t>(
            IsAllowedServoGpio(stored_gpio) ? stored_gpio : default_servo_gpio_);
        stop_pulse_us_ = stored_stop >= static_cast<int>(kServoMinPulseUs) &&
                stored_stop <= static_cast<int>(kServoMaxPulseUs)
            ? static_cast<uint32_t>(stored_stop) : default_stop_pulse_us_;
        direction_a_pulse_us_ = stored_a >= static_cast<int>(kMinConfigPulseUs) &&
                stored_a <= static_cast<int>(kMaxConfigPulseUs)
            ? static_cast<uint32_t>(stored_a) : default_direction_a_pulse_us_;
        direction_b_pulse_us_ = stored_b >= static_cast<int>(kMinConfigPulseUs) &&
                stored_b <= static_cast<int>(kMaxConfigPulseUs)
            ? static_cast<uint32_t>(stored_b) : default_direction_b_pulse_us_;
        run_time_ms_ = stored_run >= kMinRunTimeMs && stored_run <= kMaxRunTimeMs
            ? stored_run : default_run_time_ms_;
        direction_reversed_ = settings.GetBool("reversed", false);
        pending_servo_gpio_ = static_cast<int>(servo_gpio_);
        config_dirty_ = false;
    }

    bool ChangeGpioLocked(int gpio) {
        if (!IsAllowedServoGpio(gpio)) return false;
        if (gpio == static_cast<int>(servo_gpio_)) return true;

        const gpio_num_t old_gpio = servo_gpio_;
        ESP_ERROR_CHECK(ledc_stop(kSpeedMode, kChannel, 0));
        ESP_ERROR_CHECK(ledc_set_pin(gpio, kSpeedMode, kChannel));
        gpio_reset_pin(old_gpio);
        servo_gpio_ = static_cast<gpio_num_t>(gpio);
        SetPulse(stop_pulse_us_);
        ESP_LOGI(TAG, "Servo PWM moved from GPIO %d to GPIO %d", old_gpio, gpio);
        return true;
    }

    std::string EnqueueAction(Action action, int delay_seconds) {
        const Command command = {
            .action = action,
            .delay_seconds = delay_seconds,
            .request_id = next_request_id_.fetch_add(1),
        };
        if (xQueueSend(command_queue_, &command, 0) != pdPASS) {
            return std::string("动作队列已满，本次开关动作未执行，请稍后重试。");
        }

        if (delay_seconds == 0) {
            return std::string("已接收，将执行一次开关动作。");
        }
        return std::string("好的，已设置在") + std::to_string(delay_seconds) +
            "秒后执行一次开关动作。";
    }

    void WorkerLoop() {
        Command command{};
        while (true) {
            xQueueReceive(command_queue_, &command, portMAX_DELAY);

            if (command.action == Action::kCancel) {
                scheduled_.store(false);
                deadline_us_.store(0);
                scheduled_action_.store(static_cast<int>(Action::kCancel));
                ESP_LOGI(TAG, "Pending light action cancelled");
                continue;
            }

            // Waiting on the queue instead of vTaskDelay allows a new command or
            // a cancellation to replace the pending delayed command immediately.
            while (command.delay_seconds > 0) {
                scheduled_.store(true);
                scheduled_action_.store(static_cast<int>(command.action));
                deadline_us_.store(esp_timer_get_time() +
                    static_cast<int64_t>(command.delay_seconds) * 1000000LL);
                ESP_LOGI(TAG, "%s request %lu scheduled in %d seconds",
                         ActionName(command.action),
                         static_cast<unsigned long>(command.request_id),
                         command.delay_seconds);

                Command replacement{};
                if (xQueueReceive(command_queue_, &replacement,
                                  pdMS_TO_TICKS(command.delay_seconds * 1000U)) == pdTRUE) {
                    command = replacement;
                    if (command.action == Action::kCancel) {
                        scheduled_.store(false);
                        deadline_us_.store(0);
                        scheduled_action_.store(static_cast<int>(Action::kCancel));
                        ESP_LOGI(TAG, "Pending light action cancelled");
                        break;
                    }
                    continue;
                }
                command.delay_seconds = 0;
            }

            if (command.action == Action::kCancel) {
                continue;
            }

            scheduled_.store(false);
            deadline_us_.store(0);
            scheduled_action_.store(static_cast<int>(Action::kCancel));
            MoveServoOnce(command.action);
        }
    }

    void InitializePwm() {
        const ledc_timer_config_t timer_config = {
            .speed_mode = kSpeedMode,
            .duty_resolution = kResolution,
            .timer_num = kTimer,
            .freq_hz = kPwmFrequencyHz,
            .clk_cfg = LEDC_AUTO_CLK,
        };
        ESP_ERROR_CHECK(ledc_timer_config(&timer_config));

        const ledc_channel_config_t channel_config = {
            .gpio_num = servo_gpio_,
            .speed_mode = kSpeedMode,
            .channel = kChannel,
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = kTimer,
            .duty = 0,
            .hpoint = 0,
        };
        ESP_ERROR_CHECK(ledc_channel_config(&channel_config));
        SetPulse(stop_pulse_us_);
    }

    void RegisterMcpTools() {
        auto& mcp_server = McpServer::GetInstance();

        mcp_server.AddTool(
            "self.room_light.turn_on",
            "Actuate the wall-mounted room-light mechanism when the user asks to "
            "turn on/open the light. Every direct command is a physical actuation "
            "request: ALWAYS call this tool once for each command, including repeated "
            "identical commands, even if the light was previously described as on. "
            "The device intentionally alternates servo direction after every accepted "
            "turn-on or turn-off command and has no light sensor. delay_seconds is 0 "
            "for immediate execution; convert spoken delays into seconds. Never claim "
            "that the light state was verified; say only that one switch action was "
            "executed or queued.",
            PropertyList({
                Property("delay_seconds", kPropertyTypeInteger, 0, 0, 3600),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                return EnqueueAction(Action::kTurnOn,
                    properties["delay_seconds"].value<int>());
            });

        mcp_server.AddTool(
            "self.room_light.turn_off",
            "Actuate the wall-mounted room-light mechanism when the user asks to "
            "turn off/close the light. Every direct command is a physical actuation "
            "request: ALWAYS call this tool once for each command, including repeated "
            "identical commands, even if the light was previously described as off. "
            "The device intentionally alternates servo direction after every accepted "
            "turn-on or turn-off command and has no light sensor. delay_seconds is 0 "
            "for immediate execution; convert spoken delays into seconds. Never claim "
            "that the light state was verified; say only that one switch action was "
            "executed or queued. Do not call this tool when the user is merely "
            "discussing lights.",
            PropertyList({
                Property("delay_seconds", kPropertyTypeInteger, 0, 0, 3600),
            }),
            [this](const PropertyList& properties) -> ReturnValue {
                return EnqueueAction(Action::kTurnOff,
                    properties["delay_seconds"].value<int>());
            });

        mcp_server.AddTool(
            "self.room_light.cancel_turn_off",
            "Cancel a previously scheduled delayed room-light action. Use only "
            "when the user asks to cancel a pending turn-on or turn-off command.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                const Command command = {
                    .action = Action::kCancel,
                    .delay_seconds = -1,
                    .request_id = next_request_id_.fetch_add(1),
                };
                if (xQueueSend(command_queue_, &command, 0) != pdPASS) {
                    return std::string("动作队列已满，取消指令未能加入队列。");
                }
                return std::string("已提交取消延时开关动作的指令。");
            });

        mcp_server.AddTool(
            "self.room_light.get_schedule",
            "Get the actuator state, next servo direction, and pending delayed action.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                int remaining_seconds = 0;
                if (scheduled_.load()) {
                    const int64_t remaining_us = deadline_us_.load() - esp_timer_get_time();
                    if (remaining_us > 0) {
                        remaining_seconds = static_cast<int>((remaining_us + 999999) / 1000000);
                    }
                }
                const Action pending_action =
                    static_cast<Action>(scheduled_action_.load());
                return std::string("{\"scheduled\":") +
                    (scheduled_.load() ? "true" : "false") +
                    ",\"moving\":" + (moving_.load() ? "true" : "false") +
                    ",\"remaining_seconds\":" + std::to_string(remaining_seconds) +
                    ",\"pending_action\":\"" + ActionName(pending_action) + "\"" +
                    ",\"next_direction\":\"" +
                    (next_go_a_.load() ? "A" : "B") + "\"}";
            });
    }

public:
    // Blinker sliders always transmit 0..255. Time is mapped to 100..2000 ms
    // and direction pulses are mapped to 1000..2000 us.
    bool SetBlinkerSlider(const std::string& key, int value) {
        if (value < 0 || value > 255 ||
            xSemaphoreTake(config_mutex_, 0) != pdTRUE) {
            return false;
        }

        bool accepted = true;
        if (key == "ran-time") {
            run_time_ms_ = SliderToRunTime(value);
        } else if (key == "ran-pulse-a") {
            direction_a_pulse_us_ = SliderToPulse(value);
        } else if (key == "ran-pulse-b") {
            direction_b_pulse_us_ = SliderToPulse(value);
        } else if (key == "ran-gpio") {
            accepted = IsAllowedServoGpio(value);
            if (accepted) pending_servo_gpio_ = value;
        } else {
            accepted = false;
        }

        if (accepted) {
            config_dirty_ = true;
            ESP_LOGI(TAG, "Blinker changed %s to %d", key.c_str(), value);
        }
        xSemaphoreGive(config_mutex_);
        return accepted;
    }

    bool SetDirectionReversed(bool reversed) {
        if (xSemaphoreTake(config_mutex_, 0) != pdTRUE) return false;
        direction_reversed_ = reversed;
        config_dirty_ = true;
        ESP_LOGI(TAG, "Blinker set direction reverse to %s",
                 reversed ? "ON" : "OFF");
        xSemaphoreGive(config_mutex_);
        return true;
    }

    bool SaveBlinkerConfiguration() {
        if (xSemaphoreTake(config_mutex_, 0) != pdTRUE) return false;
        const bool accepted = ChangeGpioLocked(pending_servo_gpio_);
        if (accepted) SaveConfigurationLocked();
        xSemaphoreGive(config_mutex_);
        if (accepted) {
            ESP_LOGI(TAG, "Blinker servo configuration saved to NVS");
        }
        return accepted;
    }

    bool RestoreBlinkerDefaults() {
        if (xSemaphoreTake(config_mutex_, 0) != pdTRUE) return false;
        pending_servo_gpio_ = static_cast<int>(default_servo_gpio_);
        const bool gpio_ok = ChangeGpioLocked(default_servo_gpio_);
        stop_pulse_us_ = default_stop_pulse_us_;
        direction_a_pulse_us_ = default_direction_a_pulse_us_;
        direction_b_pulse_us_ = default_direction_b_pulse_us_;
        run_time_ms_ = default_run_time_ms_;
        direction_reversed_ = false;
        next_go_a_.store(true);
        SetPulse(stop_pulse_us_);
        SaveConfigurationLocked();
        SaveNextDirection();
        xSemaphoreGive(config_mutex_);
        ESP_LOGI(TAG, "Blinker restored and saved default servo configuration");
        return gpio_ok;
    }

    std::string GetBlinkerConfigurationJson() {
        if (xSemaphoreTake(config_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
            return "{\"tex-status\":{\"tex\":\"Servo busy\",\"tex1\":\"try again\"}}";
        }
        const std::string status =
            "{\"ran-time\":" + std::to_string(RunTimeToSlider(run_time_ms_)) +
            ",\"ran-pulse-a\":" + std::to_string(PulseToSlider(direction_a_pulse_us_)) +
            ",\"ran-pulse-b\":" + std::to_string(PulseToSlider(direction_b_pulse_us_)) +
            ",\"ran-gpio\":" + std::to_string(pending_servo_gpio_) +
            ",\"btn-reverse\":{\"swi\":\"" +
                (direction_reversed_ ? "on" : "off") + "\"}" +
            ",\"tex-status\":{\"tex\":\"GPIO " +
                std::to_string(static_cast<int>(servo_gpio_)) +
                (pending_servo_gpio_ == static_cast<int>(servo_gpio_) ? "" :
                    "->" + std::to_string(pending_servo_gpio_)) + " | " +
                std::to_string(run_time_ms_) + "ms | A " +
                std::to_string(direction_a_pulse_us_) + "us | B " +
                std::to_string(direction_b_pulse_us_) + "us\"" +
            ",\"tex1\":\"reverse " +
                (direction_reversed_ ? "ON" : "OFF") + " | " +
                (config_dirty_ ? "UNSAVED" : "SAVED") + "\"}}";
        xSemaphoreGive(config_mutex_);
        return status;
    }

    // Blinker uses the same non-blocking command queue as the XiaoZhi MCP tools.
    // The current mechanical design has no light-state sensor, so an App tap
    // deliberately means "perform one wall-switch action".
    bool TriggerFromBlinker() {
        const Command command = {
            .action = Action::kTurnOn,
            .delay_seconds = 0,
            .request_id = next_request_id_.fetch_add(1),
        };
        if (xQueueSend(command_queue_, &command, 0) != pdPASS) {
            ESP_LOGW(TAG, "Blinker command rejected: action queue is full");
            return false;
        }
        ESP_LOGI(TAG, "Blinker requested one light-switch action");
        return true;
    }

    ServoLightController(gpio_num_t servo_gpio, uint32_t stop_pulse_us,
                         uint32_t direction_a_pulse_us,
                         uint32_t direction_b_pulse_us,
                         int run_time_ms)
        : servo_gpio_(servo_gpio),
          stop_pulse_us_(stop_pulse_us),
          direction_a_pulse_us_(direction_a_pulse_us),
          direction_b_pulse_us_(direction_b_pulse_us),
          run_time_ms_(run_time_ms),
          default_servo_gpio_(servo_gpio),
          default_stop_pulse_us_(stop_pulse_us),
          default_direction_a_pulse_us_(direction_a_pulse_us),
          default_direction_b_pulse_us_(direction_b_pulse_us),
          default_run_time_ms_(run_time_ms),
          pending_servo_gpio_(servo_gpio) {
        config_mutex_ = xSemaphoreCreateMutex();
        if (config_mutex_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create servo configuration mutex");
            abort();
        }
        Settings settings("servo_light");
        next_go_a_.store(settings.GetBool("next_go_a", true));
        LoadConfiguration();
        InitializePwm();
        command_queue_ = xQueueCreate(kCommandQueueLength, sizeof(Command));
        if (command_queue_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create command queue");
            abort();
        }
        if (xTaskCreate(WorkerEntry, "light_worker", 3072, this, 4, nullptr) != pdPASS) {
            ESP_LOGE(TAG, "Failed to create light worker task");
            abort();
        }
        RegisterMcpTools();
        ESP_LOGI(TAG,
                 "Continuous servo ready on GPIO %d (stop=%lu us, A=%lu us, B=%lu us, run=%d ms)",
                 servo_gpio_, static_cast<unsigned long>(stop_pulse_us_),
                 static_cast<unsigned long>(direction_a_pulse_us_),
                 static_cast<unsigned long>(direction_b_pulse_us_), run_time_ms_);
        ESP_LOGI(TAG, "Persistent next direction: %c",
                 next_go_a_.load() ? 'A' : 'B');
    }
};

#endif  // SERVO_LIGHT_CONTROLLER_H_
