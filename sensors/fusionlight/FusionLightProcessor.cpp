/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FusionLightProcessor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include <android-base/logging.h>
#include <android-base/properties.h>
namespace android {
namespace hardware {
namespace sensors {
namespace V2_1 {
namespace subhal {
namespace implementation {
namespace fusionlight {

using namespace std::chrono_literals;

namespace {

constexpr size_t kMaxScreenSamples = 16;
constexpr size_t kMedianWindowSize = 3;
constexpr int64_t kSampleGracePeriods = 4;
constexpr double kBrightnessStepJumpThreshold = 0.15;
constexpr auto kActiveCwbPeriod = 50ms;
constexpr auto kSampleFreshnessMargin = 60ms;
constexpr auto kMedianResetGap = 1000ms;
constexpr auto kOutlierResetGap = 5000ms;
struct PendingEvent {
    Event event;
    Channels raw_channels = Channels::Zero();
    int32_t brightness = 0;
    bool dc_mode = false;
    bool requires_fresh_sample = false;
};

bool IsLuxInRange(float lux, float ref_lux) {
    if (ref_lux <= 1.0f) {
        return lux <= 6.0f;
    }
    if (ref_lux <= 4.0f) {
        return lux >= 1.0f && lux < 10.0f;
    }
    return lux >= ref_lux / 3.0f && lux <= 2.0f * ref_lux;
}

bool IsRawLuxJump(const FusionConfig& config, std::optional<float> baseline_lux,
                  float last_raw_lux, float raw_lux) {
    if ((raw_lux > 3.0f || last_raw_lux > 3.0f) &&
        (raw_lux > 1.5f * last_raw_lux || raw_lux < 0.67f * last_raw_lux)) {
        return true;
    }
    if (!config.active_screenshot_threshold_supported || !baseline_lux.has_value()) {
        return false;
    }
    const float ref_base = std::max(last_raw_lux, 2.0f);
    const float cur_raw = std::max(raw_lux, 1.0f);
    for (const auto& entry : config.active_screenshot_thresholds) {
        if (*baseline_lux > entry.lux_min && *baseline_lux <= entry.lux_max) {
            return cur_raw > ref_base * entry.upper_multiple ||
                   cur_raw < ref_base * entry.lower_multiple;
        }
    }
    return false;
}

int FindRange(const std::vector<ValueRange>& ranges, double value) {
    for (int level = 0; level < ranges.size(); ++level) {
        if (value >= ranges[level].min && value < ranges[level].max) {
            return level;
        }
    }
    // Some profile tables use adjacent inclusive integer ranges (for example,
    // 1..419 followed by 420..728). Recover their upper endpoint only when no
    // half-open range matched.
    for (int level = 0; level < ranges.size(); ++level) {
        if (value >= ranges[level].min && value <= ranges[level].max) {
            return level;
        }
    }
    return -1;
}

// The view model matches brightness above each lower bound, except for the
// first IR brightness range. Unmatched brightness falls back to the first range.
int FindViewRange(const std::vector<ValueRange>& ranges, double value, bool include_first_min) {
    for (int level = 0; level < ranges.size(); ++level) {
        const bool above_min = value > ranges[level].min ||
                               (include_first_min && level == 0 && value == ranges[level].min);
        if (above_min && value <= ranges[level].max) {
            return level;
        }
    }
    return 0;
}

// FusionLightBrightnesses lists the upper brightness of the default, medium and
// low brightness segments.
int FindViewSegment(const FusionConfig& config, int32_t brightness) {
    if (config.segments.size() != kIrBandCount) {
        return 0;
    }
    if (brightness <= config.segment_brightness[2]) {
        return 2;
    }
    return brightness <= config.segment_brightness[1] ? 1 : 0;
}

// V2.1 selects the first IR brightness range whose upper bound covers the
// brightness, ignoring lower bounds. Unmatched brightness falls back to the
// first range.
int FindUpperRange(const std::vector<ValueRange>& ranges, double value) {
    for (int level = 0; level < ranges.size(); ++level) {
        if (value <= ranges[level].max) {
            return level;
        }
    }
    return 0;
}

// Stock compares IR ratios and lux in fixed point with 1e-7 resolution.
int64_t ToFixedPoint(double value) {
    constexpr double kLimit = 9.2e18;
    return static_cast<int64_t>(std::clamp(value * 1e7, -kLimit, kLimit));
}

// The LIR band has no lower bound and the super HIR band no upper bound. Ratios
// outside every band fall back to LIR.
int FindIrBand(const std::vector<ValueRange>& thresholds, double ratio) {
    const int64_t value = ToFixedPoint(ratio);
    if (value <= ToFixedPoint(thresholds[0].max)) {
        return 0;
    }
    if (value > ToFixedPoint(thresholds[1].min) && value <= ToFixedPoint(thresholds[1].max)) {
        return 1;
    }
    return value > ToFixedPoint(thresholds[2].min) ? 2 : 0;
}

int FindChannelPolicy(const FusionConfig& config, const Channels& channels) {
    if (!config.channel_count_policy_supported) {
        return -1;
    }
    for (int level = 0; level < config.channel_thresholds.size(); ++level) {
        bool matches = true;
        for (int channel = 0; channel < kChannelCount; ++channel) {
            const int max = config.channel_thresholds[level][channel];
            matches &= max == -1 || channels[channel] < max;
        }
        if (matches) {
            return level;
        }
    }
    return -1;
}

int FindCZeroLevel(const FusionConfig& config, double clear) {
    int level = 0;
    for (int candidate = 0; candidate < config.c_zero_thresholds.size(); ++candidate) {
        if (clear >= config.c_zero_thresholds[candidate]) {
            level = candidate;
        }
    }
    return level;
}

bool HasAbsoluteIrRatio(int32_t sensor_module_id) {
    constexpr int32_t kModules[] = {4, 5, 6, 8, 11};
    return std::find(std::begin(kModules), std::end(kModules), sensor_module_id) !=
           std::end(kModules);
}

double IrRatio(const FusionConfig& config, const Channels& channels) {
    const bool has_clear = ToFixedPoint(channels[3]) > 0;
    if (config.ir_ratio_formula == 2) {
        if (!has_clear) {
            return 1.0;
        }
        return std::max(1.0 - (channels[0] * 0.4379 + channels[1] * 0.243 + channels[2] * 0.2435) /
                                        channels[3],
                        0.0);
    }
    if (!has_clear) {
        return 0.0;
    }
    double ratio = (channels[0] + channels[1] + channels[2] - channels[3]) / channels[3] * 0.5;
    // Stock folds negative ratios back for these sensor modules.
    if (HasAbsoluteIrRatio(config.sensor_module_id)) {
        ratio = std::abs(ratio);
    }
    return std::max(ratio, 0.0);
}

// Black-frame profiles, and V2.1 profiles without a leakage model, report lux
// from the raw channels without screen captures.
bool UsesScreenCapture(const FusionConfig& config) {
    return !config.black_frame_supported &&
           (!config.screenshot_v2_1_supported || !config.leakage.empty());
}

double EvaluatePolynomial(const Polynomial& polynomial, double x) {
    return ((polynomial[0] * x + polynomial[1]) * x + polynomial[2]) * x + polynomial[3];
}

std::optional<double> CalculateLux(const FusionConfig& config, const Channels& channels,
                                   int32_t brightness, bool screen_off) {
    const int band = FindIrBand(config.ir_thresholds, IrRatio(config, channels));

    const std::vector<Channels>* table;
    int level;
    if (screen_off) {
        if (!config.screen_off_lux_supported) {
            return std::nullopt;
        }
        table = &config.screen_off_coefficients[band];
        level = FindCZeroLevel(config, channels[3]);
    } else {
        level = FindChannelPolicy(config, channels);
        if (level >= 0) {
            table = &config.channel_count_coefficients[band];
        } else if (config.screenshot_v2_1_supported) {
            table = &config.lux_coefficients[band];
            level = FindUpperRange(config.ir_brightness, brightness);
        } else {
            const auto& segment = config.segments[FindViewSegment(config, brightness)];
            table = &segment.lux_coefficients[band];
            level = FindViewRange(segment.ir_brightness, brightness, true);
        }
    }

    if (level < 0 || level >= table->size()) {
        return std::nullopt;
    }
    double lux = channels.dot((*table)[level]);
    if (!std::isfinite(lux)) {
        return std::nullopt;
    }
    if (ToFixedPoint(lux) < ToFixedPoint(config.low_light_accuracy)) {
        lux = 0.0;
    }
    return std::max(lux, 0.0);
}

LeakageModel LeakageTerms(double linearity, double r, double g, double b) {
    const double l2 = linearity * linearity;
    const double r2 = r * r;
    const double g2 = g * g;
    const double b2 = b * b;
    LeakageModel terms;
    terms << 1.0, linearity, r, g, b, l2, linearity * r, linearity * g, linearity * b, r2, r * g,
            r * b, g2, g * b, b2, l2 * linearity, l2 * r, l2 * g, l2 * b, linearity * r2,
            linearity * r * g, linearity * r * b, linearity * g2, linearity * g * b, linearity * b2,
            r2 * r, r2 * g, r2 * b, r * g2, r * g * b, r * b2, g2 * g, g2 * b, g * b2, b2 * b;
    return terms;
}

RatioModel RatioTerms(double r, double g, double b) {
    const double r2 = r * r;
    const double g2 = g * g;
    const double b2 = b * b;
    RatioModel terms;
    terms << 1.0, r, g, b, r2, r * g, r * b, g2, g * b, b2, r2 * r, r2 * g, r2 * b, r * g2,
            r * g * b, r * b2, g2 * g, g2 * b, g * b2, b2 * b;
    return terms;
}

std::optional<double> CalculateCorrectedLux(const FusionConfig& config,
                                            const std::vector<Channels>& calibration,
                                            const PendingEvent& pending_event,
                                            const CwbSample& sample,
                                            int32_t effective_brightness) {
    const Channels& raw_channels = pending_event.raw_channels;
    const int32_t brightness = effective_brightness;
    const int level = FindRange(config.linearity_brightness, brightness);
    if (level < 0 || level >= calibration.size()) {
        LOG(WARNING) << "FusionLight calibration invalid level ts_ns="
                     << pending_event.event.timestamp << " brightness=" << brightness
                     << " level=" << level;
        return std::nullopt;
    }
    const auto ratio_basis = RatioTerms(sample.r, sample.g, sample.b);
    Channels compensated;
    for (int channel = 0; channel < kChannelCount; ++channel) {
        const auto& polynomial = config.linearity[level][channel];
        const double x = brightness;
        const double linearity = EvaluatePolynomial(polynomial, x);
        const auto leakage_basis = LeakageTerms(linearity, sample.r, sample.g, sample.b);
        const double parameter = config.leakage[level][channel].dot(leakage_basis);
        const double ratio = config.leakage_ratio[level][channel].dot(ratio_basis);
        const double leakage = std::max(parameter * ratio * calibration[level][channel], 0.0);
        compensated[channel] = std::max(raw_channels[channel] - leakage, 0.0);
    }
    return CalculateLux(config, compensated, brightness, false);
}

Channels CalculateViewLinearity(const FusionConfig& config, int32_t brightness, bool dc_mode) {
    if (brightness == 0) {
        return Channels::Zero();
    }
    if (dc_mode && !config.fod_linearity_segment_supported) {
        return config.fod_linearity_constant;
    }
    const auto& functions = dc_mode ? config.fod_linearity : config.linearity;
    int level = FindViewRange(config.linearity_brightness, brightness, false);
    if (level >= functions.size()) {
        level = 0;
    }
    Channels linearity;
    for (int channel = 0; channel < kChannelCount; ++channel) {
        linearity[channel] = EvaluatePolynomial(functions[level][channel], brightness);
    }
    return linearity;
}

std::optional<double> CalculateViewLux(const FusionConfig& config,
                                       const std::vector<ViewCalibration>& calibration,
                                       const PendingEvent& pending_event, const CwbSample& sample,
                                       int32_t effective_brightness) {
    const int32_t brightness = effective_brightness;
    const int segment_index = FindViewSegment(config, brightness);
    if (segment_index >= calibration.size()) {
        return std::nullopt;
    }
    const auto& segment = config.segments[segment_index];
    const Eigen::Vector3d screen(sample.r, sample.g, sample.b);
    const Channels linearity = CalculateViewLinearity(config, brightness, pending_event.dc_mode);

    Channels compensated;
    for (int channel = 0; channel < kChannelCount; ++channel) {
        // R, G and B views add their leakage; the white view, driven by the
        // channel's grey level, removes the overlap between them.
        double leakage = 0.0;
        for (int view = 0; view < kChannelCount; ++view) {
            const bool white = view == kChannelCount - 1;
            const double x = white ? segment.grey_scale[channel].dot(screen) : screen[view];
            const double term = EvaluatePolynomial(segment.leakage[channel][view], x) *
                                calibration[segment_index](channel, view);
            leakage += white ? -term : term;
        }
        leakage = std::max(leakage * linearity[channel], 0.0);
        compensated[channel] = std::max(pending_event.raw_channels[channel] - leakage, 0.0);
    }
    return CalculateLux(config, compensated, brightness, false);
}

std::optional<CwbSample> SelectScreenSample(std::chrono::nanoseconds target_time,
                                            std::chrono::nanoseconds event_time,
                                            std::chrono::nanoseconds min_sample_time,
                                            std::chrono::nanoseconds max_sample_age,
                                            const std::deque<CwbSample>& samples) {
    std::optional<CwbSample> best;
    int64_t best_diff = std::numeric_limits<int64_t>::max();
    for (auto sample = samples.rbegin(); sample != samples.rend(); ++sample) {
        if (sample->frame_end <= event_time && sample->frame_end >= min_sample_time &&
            event_time - sample->frame_end <= max_sample_age) {
            const int64_t diff = std::abs((target_time - sample->frame_end).count());
            if (diff < best_diff) {
                best_diff = diff;
                best = *sample;
            }
        }
    }
    return best;
}
Event MakeFusionLightEvent(const Event& event, int32_t fusion_light_handle, float lux) {
    Event result = event;
    result.sensorHandle = fusion_light_handle;
    result.sensorType = SensorType::LIGHT;
    result.u.scalar = lux;
    return result;
}

}  // namespace

struct FusionLightProcessor::SharedState {
    explicit SharedState(EmitCallback callback) : emit(std::move(callback)) {}

    bool startDispatchLocked() {
        if (dispatching || delivery.empty()) {
            return false;
        }
        dispatching = true;
        return true;
    }

    void enqueueDeliveryLocked(Event event) { delivery.push_back(std::move(event)); }

    std::chrono::nanoseconds maxSampleAge(int64_t integration_ms) const {
        const auto effective_period = std::min(config.cwb.screenshot_period, kActiveCwbPeriod);
        return std::max(effective_period + config.cwb.valid_event_period,
                        std::chrono::milliseconds(integration_ms) + kSampleFreshnessMargin);
    }

    void finishWaitingLocked() {
        if (!waiting_for_sample.has_value()) {
            return;
        }
        const auto event_time = std::chrono::nanoseconds(waiting_for_sample->event.timestamp);
        const int64_t integration_ms = std::clamp<int64_t>(
                static_cast<int64_t>(std::lround(waiting_for_sample->event.u.data[1])), 0, 500);
        const auto max_age = maxSampleAge(integration_ms);
        const bool can_use_last_sample =
                !waiting_for_sample->requires_fresh_sample && last_screen_sample.has_value() &&
                last_screen_sample->frame_end >= min_sample_end_time &&
                last_screen_sample->frame_end <= event_time &&
                event_time - last_screen_sample->frame_end <= max_age;
        if (can_use_last_sample) {
            calibrateWithSampleLocked(*waiting_for_sample, *last_screen_sample);
            enqueueDeliveryLocked(std::move(waiting_for_sample->event));
        } else if (last_reliable_lux.has_value()) {
            waiting_for_sample->event.u.scalar = *last_reliable_lux;
            enqueueDeliveryLocked(std::move(waiting_for_sample->event));
        } else if (cwb_failed) {
            enqueueDeliveryLocked(std::move(waiting_for_sample->event));
        }
        waiting_for_sample.reset();
    }

    float applyMedianFilterLocked(std::chrono::nanoseconds event_time, float lux) {
        std::optional<std::chrono::nanoseconds> last_sample_time;
        if (!median_window.empty()) {
            last_sample_time = median_window.back().first;
            if (event_time - *last_sample_time >= kMedianResetGap) {
                median_window.clear();
                if (event_time - *last_sample_time >= kOutlierResetGap) {
                    spike_buf.clear();
                }
            }
        }
        if (last_reliable_lux.has_value() &&
            (!last_sample_time.has_value() ||
             event_time - *last_sample_time < kOutlierResetGap)) {
            const float baseline = *last_reliable_lux;
            if (!IsLuxInRange(lux, baseline)) {
                if (spike_buf.empty()) {
                    spike_buf.push_back(lux);
                    return baseline;
                }
                if (IsLuxInRange(lux, spike_buf.back())) {
                    // Two consecutive mutually consistent samples confirm a real ambient step.
                    const float confirmed_prev = spike_buf.back();
                    median_window.clear();
                    median_window.emplace_back(event_time, confirmed_prev);
                    spike_buf.clear();
                } else if (spike_buf.size() == 1) {
                    // Hold 2nd inconsistent outlier out of median_window.
                    spike_buf.push_back(lux);
                    return baseline;
                } else {
                    float seed = spike_buf[1];
                    if (IsLuxInRange(lux, spike_buf[0])) {
                        seed = spike_buf[0];
                    } else {
                        std::array<float, 3> tri = {spike_buf[0], spike_buf[1], lux};
                        std::sort(tri.begin(), tri.end());
                        seed = tri[1];
                    }
                    median_window.clear();
                    median_window.emplace_back(event_time, seed);
                    spike_buf.clear();
                }
            } else {
                spike_buf.clear();
            }
        }
        median_window.emplace_back(event_time, lux);
        while (median_window.size() > kMedianWindowSize) {
            median_window.pop_front();
        }
        if (median_window.size() == 1) {
            return median_window[0].second;
        }
        if (median_window.size() == 2) {
            return 0.5f * (median_window[0].second + median_window[1].second);
        }
        std::array<float, kMedianWindowSize> sorted = {
                median_window[0].second,
                median_window[1].second,
                median_window[2].second,
        };
        std::sort(sorted.begin(), sorted.end());
        return sorted[1];
    }

    int32_t effectiveBrightnessLocked(const PendingEvent& pending_event) const {
        if (last_event_time <= 0ns || last_event_brightness <= 0) {
            return pending_event.brightness;
        }
        const auto event_time = std::chrono::nanoseconds(pending_event.event.timestamp);
        if (event_time <= last_event_time || pending_event.brightness == last_event_brightness) {
            return pending_event.brightness;
        }
        const int64_t integration_ms = std::clamp<int64_t>(
                static_cast<int64_t>(std::lround(pending_event.event.u.data[1])), 0, 500);
        if (integration_ms <= 0) {
            return pending_event.brightness;
        }
        const auto midpoint = event_time - std::chrono::milliseconds(integration_ms / 2);
        if (midpoint <= last_event_time) {
            return last_event_brightness;
        }
        const double span_ns = static_cast<double>((event_time - last_event_time).count());
        const double t = std::clamp(
                static_cast<double>((midpoint - last_event_time).count()) / span_ns, 0.0, 1.0);
        return static_cast<int32_t>(std::lround(
                last_event_brightness + (pending_event.brightness - last_event_brightness) * t));
    }

    void calibrateWithSampleLocked(PendingEvent& pending_event, const CwbSample& sample) {
        const auto event_time = std::chrono::nanoseconds(pending_event.event.timestamp);
        const int32_t effective_brightness = effectiveBrightnessLocked(pending_event);
        const auto lux =
                config.screenshot_v2_1_supported
                        ? CalculateCorrectedLux(config, calibration, pending_event, sample,
                                                effective_brightness)
                        : CalculateViewLux(config, view_calibration, pending_event, sample,
                                           effective_brightness);
        if (lux.has_value()) {
            const float filtered_lux = applyMedianFilterLocked(event_time, static_cast<float>(*lux));
            last_reliable_lux = filtered_lux;
            pending_event.event.u.scalar = filtered_lux;
        } else if (last_reliable_lux.has_value()) {
            pending_event.event.u.scalar = *last_reliable_lux;
            LOG(WARNING) << "FusionLight fallback last_reliable_lux ts_ns="
                         << pending_event.event.timestamp
                         << " brightness=" << pending_event.brightness;
        } else {
            LOG(WARNING) << "FusionLight RAW ts_ns=" << pending_event.event.timestamp
                         << " brightness=" << pending_event.brightness
                         << " reason=invalid_calibration lux=" << pending_event.event.u.scalar;
        }
    }

    bool updateCalibrationLocked(PendingEvent& pending_event, bool wait_for_fresh_sample) {
        const auto event_time = std::chrono::nanoseconds(pending_event.event.timestamp);
        const int64_t integration_ms = std::clamp<int64_t>(
                static_cast<int64_t>(std::lround(pending_event.event.u.data[1])), 0, 500);
        const auto target_time = event_time - std::chrono::milliseconds(integration_ms / 2);
        const auto max_age = maxSampleAge(integration_ms);
        const auto sample = SelectScreenSample(target_time, event_time, min_sample_end_time,
                                               max_age, screen_samples);
        if (sample.has_value()) {
            calibrateWithSampleLocked(pending_event, *sample);
            return true;
        }
        if (!wait_for_fresh_sample && last_screen_sample.has_value() &&
            last_screen_sample->frame_end >= min_sample_end_time) {
            calibrateWithSampleLocked(pending_event, *last_screen_sample);
            return true;
        }
        if (!wait_for_fresh_sample && last_reliable_lux.has_value()) {
            pending_event.event.u.scalar = *last_reliable_lux;
            return true;
        }
        return false;
    }

    void finishWaitingWithSampleLocked() {
        if (!waiting_for_sample.has_value() || screen_samples.empty()) {
            return;
        }
        const auto& sample = screen_samples.back();
        const auto event_time = std::chrono::nanoseconds(waiting_for_sample->event.timestamp);
        const int64_t integration_ms = std::clamp<int64_t>(
                static_cast<int64_t>(std::lround(waiting_for_sample->event.u.data[1])), 0, 500);
        const auto max_age = maxSampleAge(integration_ms);
        const auto effective_period = std::min(config.cwb.screenshot_period, kActiveCwbPeriod);
        if (sample.frame_end >= min_sample_end_time &&
            ((sample.frame_end <= event_time && event_time - sample.frame_end <= max_age) ||
             (sample.frame_end >= event_time &&
              sample.frame_end - event_time <= effective_period * kSampleGracePeriods))) {
            calibrateWithSampleLocked(*waiting_for_sample, sample);
            enqueueDeliveryLocked(std::move(waiting_for_sample->event));
            waiting_for_sample.reset();
            return;
        }
        finishWaitingLocked();
    }

    void dispatch() {
        for (;;) {
            Event event;
            EmitCallback callback;
            {
                std::lock_guard lock(mutex);
                if (delivery.empty()) {
                    dispatching = false;
                    return;
                }
                event = std::move(delivery.front());
                delivery.pop_front();
                callback = emit;
            }
            if (callback) {
                callback(std::move(event));
            }
        }
    }

    std::mutex mutex;
    EmitCallback emit;
    FusionConfig config;
    std::vector<Channels> calibration;
    std::vector<ViewCalibration> view_calibration;
    std::optional<PendingEvent> waiting_for_sample;
    std::deque<Event> delivery;
    std::deque<CwbSample> screen_samples;
    std::optional<CwbSample> last_screen_sample;
    std::deque<std::pair<std::chrono::nanoseconds, float>> median_window;
    std::vector<float> spike_buf;
    std::chrono::nanoseconds min_sample_end_time{0};
    std::chrono::nanoseconds last_event_time{0};
    std::optional<float> last_reliable_lux;
    std::optional<float> last_raw_lux;
    int32_t brightness = -1;
    int32_t last_event_brightness = -1;
    bool held_straddle_sample = false;
    bool active = false;
    bool available = false;
    bool cwb_failed = false;
    bool dispatching = false;
};

bool FusionLightProcessor::initialize(const std::string& sensor_name) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    profile_sensor_name_ = sensor_name;
    return initializeLocked();
}

bool FusionLightProcessor::initializeLocked() {
    if (state_->available) {
        return true;
    }

    if (!android::base::GetBoolProperty("ro.vendor.oplus.sensor.high_pwm_rgb", false)) {
        LOG(INFO) << "High-PWM RGB property is disabled; FusionLight will pass raw lux";
        return false;
    }

    auto config = profile_sensor_name_.empty() ? std::optional<FusionConfig>{}
                                               : LoadConfig(profile_sensor_name_);
    if (!config.has_value() || !config->cwb_supported || !config->fusion_rgb_supported) {
        LOG(WARNING) << "FusionLight is disabled or unavailable; passing raw lux";
        return false;
    }

    std::vector<Channels> calibration;
    std::vector<ViewCalibration> view_calibration;
    if (!UsesScreenCapture(*config)) {
        LOG(INFO) << "FusionLight profile does not use screen captures";
    } else if (config->screenshot_v2_1_supported) {
        calibration = LoadCalibration(*config);
    } else {
        view_calibration = LoadViewCalibration(*config);
    }
    sampler_.setConfig(config->cwb);
    {
        std::lock_guard lock(state_->mutex);
        state_->config = std::move(*config);
        state_->calibration = std::move(calibration);
        state_->view_calibration = std::move(view_calibration);
        state_->available = true;
    }
    return true;
}

void FusionLightProcessor::setEnabled(bool enabled) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    if (enabled) {
        initializeLocked();
        {
            std::lock_guard lock(state_->mutex);
            state_->active = true;
            state_->screen_samples.clear();
            state_->last_screen_sample.reset();
            state_->median_window.clear();
            state_->spike_buf.clear();
            state_->waiting_for_sample.reset();
            state_->delivery.clear();
            state_->min_sample_end_time = 0ns;
            state_->last_event_time = 0ns;
            state_->last_reliable_lux.reset();
            state_->last_raw_lux.reset();
            state_->brightness = -1;
            state_->last_event_brightness = -1;
            state_->held_straddle_sample = false;
            state_->cwb_failed = false;
        }
        return;
    }

    {
        std::lock_guard lock(state_->mutex);
        state_->active = false;
    }
    sampler_.stop();
    {
        std::lock_guard lock(state_->mutex);
        state_->screen_samples.clear();
        state_->last_screen_sample.reset();
        state_->median_window.clear();
        state_->spike_buf.clear();
        state_->waiting_for_sample.reset();
        state_->delivery.clear();
        state_->min_sample_end_time = 0ns;
        state_->last_event_time = 0ns;
        state_->last_reliable_lux.reset();
        state_->last_raw_lux.reset();
        state_->brightness = -1;
        state_->last_event_brightness = -1;
        state_->held_straddle_sample = false;
        state_->cwb_failed = false;
    }
}

void FusionLightProcessor::enqueueReady(Event event) {
    bool should_dispatch = false;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active) {
            return;
        }
        state_->finishWaitingLocked();
        state_->enqueueDeliveryLocked(std::move(event));
        should_dispatch = state_->startDispatchLocked();
    }
    if (should_dispatch) {
        state_->dispatch();
    }
}

void FusionLightProcessor::processScreenOff(Event event, const Channels& raw_channels,
                                            int32_t brightness) {
    bool should_dispatch = false;
    {
        std::lock_guard lifecycle_lock(lifecycle_mutex_);
        sampler_.stop();
        {
            std::lock_guard lock(state_->mutex);
            if (!state_->active) {
                return;
            }
            const auto lux = CalculateLux(state_->config, raw_channels, brightness, true);
            if (lux.has_value()) {
                const float filtered =
                        state_->applyMedianFilterLocked(std::chrono::nanoseconds(event.timestamp),
                                                        static_cast<float>(*lux));
                event.u.scalar = filtered;
                state_->last_reliable_lux = filtered;
            }
            state_->waiting_for_sample.reset();
            state_->enqueueDeliveryLocked(std::move(event));
            should_dispatch = state_->startDispatchLocked();
            state_->screen_samples.clear();
            state_->last_screen_sample.reset();
            state_->spike_buf.clear();
            state_->min_sample_end_time = 0ns;
            state_->last_event_time = 0ns;
            state_->last_event_brightness = -1;
            state_->last_raw_lux.reset();
            state_->brightness = brightness;
            state_->held_straddle_sample = false;
            state_->cwb_failed = false;
        }
    }
    if (should_dispatch) {
        state_->dispatch();
    }
}

void FusionLightProcessor::process(const Event& event, int32_t fusion_light_handle) {
    const auto event_time = std::chrono::nanoseconds(event.timestamp);
    Event fusion_light_event = MakeFusionLightEvent(event, fusion_light_handle, event.u.data[0]);

    Channels raw_channels;
    for (int channel = 0; channel < kChannelCount; ++channel) {
        raw_channels[channel] = event.u.data[channel + 4];
        if (!std::isfinite(raw_channels[channel])) {
            enqueueReady(std::move(fusion_light_event));
            return;
        }
    }
    int32_t brightness = event.u.data[3];
    // Stock treats brightness below 2 as screen off.
    if (brightness < 2) {
        brightness = 0;
    }
    // Bit 1 of the event flags reports DC dimming.
    const bool dc_mode = static_cast<int32_t>(event.u.data[2]) & 0x2;

    bool available;
    bool screen_capture = false;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active) {
            return;
        }
        available = state_->available;
        if (available && brightness > 0) {
            screen_capture = UsesScreenCapture(state_->config);
            const auto lux =
                    screen_capture ? std::nullopt
                                   : CalculateLux(state_->config, raw_channels, brightness, false);
            if (lux.has_value()) {
                fusion_light_event.u.scalar = *lux;
            }
        }
    }
    if (!available || (brightness > 0 && !screen_capture)) {
        enqueueReady(std::move(fusion_light_event));
        return;
    }
    if (brightness <= 0) {
        processScreenOff(std::move(fusion_light_event), raw_channels, brightness);
        return;
    }

    const float raw_lux = event.u.data[0];
    bool brightness_changed = false;
    bool start_sampler = false;
    bool request_cwb = false;
    bool straddle_step = false;
    bool wait_for_fresh_sample = false;
    {
        std::lock_guard lifecycle_lock(lifecycle_mutex_);
        {
            std::lock_guard lock(state_->mutex);
            if (!state_->active) {
                return;
            }
            brightness_changed = brightness != state_->brightness;
            start_sampler = state_->brightness <= 0;
            const bool raw_lux_jumped =
                    !start_sampler && state_->last_raw_lux.has_value() &&
                    IsRawLuxJump(state_->config, state_->last_reliable_lux,
                                 *state_->last_raw_lux, raw_lux);
            const bool brightness_step_jump =
                    !start_sampler && brightness_changed && state_->brightness > 0 &&
                    std::abs(brightness - state_->brightness) >=
                            kBrightnessStepJumpThreshold * state_->brightness;
            straddle_step = brightness_step_jump && !state_->held_straddle_sample &&
                            state_->last_reliable_lux.has_value();
            request_cwb = brightness_changed || raw_lux_jumped;
            wait_for_fresh_sample = start_sampler || brightness_step_jump || raw_lux_jumped;
            if (start_sampler) {
                state_->min_sample_end_time = event_time;
                state_->last_event_time = 0ns;
                state_->last_event_brightness = -1;
                state_->last_reliable_lux.reset();
                state_->cwb_failed = false;
            } else if (raw_lux_jumped || brightness_step_jump) {
                state_->min_sample_end_time =
                        std::max(state_->min_sample_end_time, event_time);
                state_->cwb_failed = false;
            }
            if (brightness_changed) {
                state_->finishWaitingLocked();
                state_->brightness = brightness;
            }
        }
        if (start_sampler) {
            sampler_.start();
        }
        if (request_cwb) {
            sampler_.requestSample();
        }
    }
    bool should_dispatch = false;
    bool spike_request_cwb = false;
    {
        std::lock_guard lock(state_->mutex);
        if (!state_->active) {
            return;
        }
        state_->finishWaitingLocked();
        PendingEvent pending_event{std::move(fusion_light_event), raw_channels, brightness,
                                   dc_mode, wait_for_fresh_sample};
        if (straddle_step) {
            // Sensor integration window [T - integration_ms, T] straddled an abrupt
            // brightness step; hold last reliable lux for 1 sample until post-step sample.
            pending_event.event.u.scalar = *state_->last_reliable_lux;
            state_->held_straddle_sample = true;
            state_->enqueueDeliveryLocked(std::move(pending_event.event));
        } else {
            state_->held_straddle_sample = false;
            if (state_->updateCalibrationLocked(pending_event, wait_for_fresh_sample)) {
                state_->enqueueDeliveryLocked(std::move(pending_event.event));
                spike_request_cwb = !state_->spike_buf.empty();
            } else if ((start_sampler || state_->cwb_failed) &&
                       !state_->last_screen_sample.has_value() &&
                       !state_->last_reliable_lux.has_value()) {
                state_->enqueueDeliveryLocked(std::move(pending_event.event));
            } else {
                state_->waiting_for_sample = std::move(pending_event);
            }
        }
        state_->last_event_time = event_time;
        state_->last_event_brightness = brightness;
        state_->last_raw_lux = raw_lux;
        should_dispatch = state_->startDispatchLocked();
    }
    if (spike_request_cwb) {
        sampler_.requestSample();
    }
    if (should_dispatch) {
        state_->dispatch();
    }
}

void FusionLightProcessor::completeFlush(Event event) {
    bool should_dispatch = false;
    {
        std::lock_guard lock(state_->mutex);
        state_->finishWaitingLocked();
        state_->enqueueDeliveryLocked(std::move(event));
        should_dispatch = state_->startDispatchLocked();
    }
    if (should_dispatch) {
        state_->dispatch();
    }
}

FusionLightProcessor::FusionLightProcessor(EmitCallback emit_callback)
    : state_(std::make_shared<SharedState>(std::move(emit_callback))),
      sampler_([state = std::weak_ptr<SharedState>(state_)](std::optional<CwbSample> sample) {
          const auto shared_state = state.lock();
          if (shared_state == nullptr) {
              return;
          }

          bool should_dispatch = false;
          {
              std::lock_guard lock(shared_state->mutex);
              if (!shared_state->active) {
                  return;
              }
              if (!sample.has_value() || sample->frame_start <= 0ns ||
                  sample->frame_end <= sample->frame_start) {
                  shared_state->cwb_failed = true;
                  shared_state->finishWaitingLocked();
              } else if (sample->frame_end >= shared_state->min_sample_end_time) {
                  shared_state->cwb_failed = false;
                  shared_state->last_screen_sample = *sample;
                  shared_state->screen_samples.push_back(*sample);
                  while (shared_state->screen_samples.size() > kMaxScreenSamples) {
                      shared_state->screen_samples.pop_front();
                  }
                  shared_state->finishWaitingWithSampleLocked();
              }
              should_dispatch = shared_state->startDispatchLocked();
          }
          if (should_dispatch) {
              shared_state->dispatch();
          }
      }) {}

FusionLightProcessor::~FusionLightProcessor() {
    setEnabled(false);
    std::lock_guard lock(state_->mutex);
    state_->emit = nullptr;
}

}  // namespace fusionlight
}  // namespace implementation
}  // namespace subhal
}  // namespace V2_1
}  // namespace sensors
}  // namespace hardware
}  // namespace android
