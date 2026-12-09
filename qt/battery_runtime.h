#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

enum class BatteryFlow { Unknown, Outlet, Discharging, Charging };

struct BatteryRuntimeReading {
    BatteryFlow flow;
    std::optional<int> minutes;
};

class BatteryRuntime {
    static constexpr double capacityWh = 26.64;
    static constexpr double outletExitWatts = 0.5;
    static constexpr std::int64_t warmupMs = 20'000;
    static constexpr std::int64_t staleMs = 15'000;
    static constexpr std::int64_t refreshMs = 60'000;
    static constexpr double powerTimeConstantMs = 60'000;
    static constexpr int stepMinutes = 10;
    static constexpr double hysteresisMinutes = 2;
    BatteryFlow flow = BatteryFlow::Unknown;
    double lastWatts = 0;
    std::int64_t lastFlowSampleMs = 0;
    double filteredWatts = 0;
    std::int64_t firstSampleMs = 0;
    std::int64_t lastSampleMs = 0;
    std::int64_t lastRefreshMs = 0;
    std::optional<int> displayedMinutes;

    static std::uint64_t elapsedMs(std::int64_t nowMs, std::int64_t thenMs) {
        return static_cast<std::uint64_t>(nowMs) - static_cast<std::uint64_t>(thenMs);
    }

    void updateEstimate(double percent, double watts, std::int64_t nowMs) {
        const bool hasBaseline = filteredWatts > 0;
        const bool significantChange = hasBaseline &&
            (watts > std::fma(0.2, filteredWatts, filteredWatts) ||
             watts < std::fma(-0.2, filteredWatts, filteredWatts));
        if (!hasBaseline) firstSampleMs = nowMs;
        if (!hasBaseline || significantChange) {
            filteredWatts = watts;
        } else {
            const auto sampleGapMs = static_cast<double>(elapsedMs(nowMs, lastSampleMs));
            const double weight = -std::expm1(-sampleGapMs / powerTimeConstantMs);
            filteredWatts += (watts - filteredWatts) * weight;
        }
        lastSampleMs = nowMs;

        if (!significantChange) {
            if (!displayedMinutes && elapsedMs(nowMs, firstSampleMs) < warmupMs) return;
            if (displayedMinutes && elapsedMs(nowMs, lastRefreshMs) < refreshMs) return;
        }

        const double minutes = capacityWh * (percent / 100) / filteredWatts * 60;
        int rounded = minutes < stepMinutes ? 0 :
            static_cast<int>(std::lround(minutes / stepMinutes)) * stepMinutes;
        if (!significantChange && displayedMinutes) {
            const int previous = *displayedMinutes;
            if (previous && rounded &&
                std::abs(minutes - previous) < stepMinutes / 2. + hysteresisMinutes) {
                rounded = previous;
            } else if (!previous && minutes < stepMinutes + hysteresisMinutes) {
                rounded = 0;
            }
            rounded = std::clamp(rounded, previous - stepMinutes, previous + stepMinutes);
        }
        displayedMinutes = rounded;
        lastRefreshMs = nowMs;
    }

public:
    static constexpr double minimumDischargeWatts = 0.2;

    void reset() { *this = {}; }

    BatteryRuntimeReading update(double stateOfCharge, std::optional<double> netWatts,
                                 bool connected, bool full, std::int64_t nowMs) {
        const bool freshFlow = elapsedMs(nowMs, lastFlowSampleMs) <= staleMs;
        // A gap can hide Outlet, but only a strong reading or unplugging can leave it.
        if ((!connected && flow != BatteryFlow::Discharging) ||
            (!freshFlow && flow != BatteryFlow::Outlet)) {
            reset();
        }
        if (filteredWatts > 0 && elapsedMs(nowMs, lastSampleMs) > staleMs) {
            filteredWatts = 0;
            displayedMinutes.reset();
        }

        const bool validWatts = netWatts && std::isfinite(*netWatts);
        const double signedWatts = validWatts ? *netWatts : 0;
        const bool discharging = signedWatts < -minimumDischargeWatts;
        const bool outletFromFull = connected && full && !discharging &&
            (validWatts || flow != BatteryFlow::Discharging);
        // Unplugged positive and quiet samples are gaps in the discharge readings.
        if (!outletFromFull && (!validWatts || (!connected && !discharging))) {
            const BatteryFlow reportedFlow = freshFlow ? flow : BatteryFlow::Unknown;
            return {reportedFlow, displayedMinutes};
        }

        const double watts = std::abs(signedWatts);
        BatteryFlow nextFlow = discharging ? BatteryFlow::Discharging : BatteryFlow::Charging;
        const bool weakReversal = flow != BatteryFlow::Unknown && flow != BatteryFlow::Outlet &&
            flow != nextFlow && lastWatts <= outletExitWatts && watts <= outletExitWatts;
        if (connected && (outletFromFull || watts <= minimumDischargeWatts || weakReversal ||
                          (flow == BatteryFlow::Outlet && watts <= outletExitWatts))) {
            nextFlow = BatteryFlow::Outlet;
        }

        if (nextFlow != flow) reset();
        flow = nextFlow;
        lastWatts = watts;
        lastFlowSampleMs = nowMs;

        if (flow != BatteryFlow::Outlet && stateOfCharge >= 0 && stateOfCharge <= 100) {
            const double percent = flow == BatteryFlow::Charging ? 100 - stateOfCharge : stateOfCharge;
            updateEstimate(percent, watts, nowMs);
        }
        return {flow, displayedMinutes};
    }
};

// Count failed samples, not clock ticks (a single helper timeout is one failure).
struct BatteryTelemetryDebounce {
    int failures=0;
    bool known=false;
    void success(){failures=0;known=true;}
    bool unavailable(){return !known||++failures>=3;}
};
