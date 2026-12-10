#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

enum class BatteryFlow { Unknown, Outlet, Discharging, Charging };

struct BatteryRuntimeReading {
    BatteryFlow flow;
    std::optional<int> minutes;
};

// Count failed samples, not clock ticks (a single helper timeout is one failure).
struct BatteryTelemetryDebounce {
    static constexpr std::int64_t maxAgeMs=20'000;
    int failures=0;
    bool known=false;
    void success(){failures=0;known=true;}
    bool unavailable(){return !known||++failures>=5;}
};

class BatteryRuntime {
    static constexpr double capacityWh = 26.64;
    static constexpr double outletExitWatts = 0.5;
    static constexpr std::int64_t dischargeWarmupMs = 20'000;
    static constexpr std::uint64_t chargeSeedSpacingMs = 1'500;
    static constexpr std::uint64_t chargeSeedMaxAgeMs = 20'000;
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
    std::optional<bool> lastConnected;
    int missingPowerSamples=0;
    int missingEstimateSamples=0;
    bool hadGap=false;
    std::array<double,3> chargeSeed{};
    std::size_t chargeSeedCount=0;
    std::int64_t chargeSeedStartMs=0, chargeSeedLastMs=0;

    static std::uint64_t elapsedMs(std::int64_t nowMs, std::int64_t thenMs) {
        return static_cast<std::uint64_t>(nowMs) - static_cast<std::uint64_t>(thenMs);
    }

    void updateEstimate(double percent, double watts, std::int64_t nowMs) {
        const bool hasBaseline = filteredWatts > 0;
        const bool significantChange = flow!=BatteryFlow::Charging && hasBaseline &&
            (watts > std::fma(0.2, filteredWatts, filteredWatts) ||
             watts < std::fma(-0.2, filteredWatts, filteredWatts));
        if (!hasBaseline) firstSampleMs = nowMs;
        if (!hasBaseline && flow==BatteryFlow::Charging) {
            // Three fresh paired SOC/power samples seed the ETA without letting
            // the plug-in transient dominate a one-minute EMA.
            if(chargeSeedCount&&elapsedMs(nowMs,chargeSeedStartMs)>=chargeSeedMaxAgeMs)
                chargeSeedCount=0;
            if(chargeSeedCount&&elapsedMs(nowMs,chargeSeedLastMs)<chargeSeedSpacingMs)return;
            if(!chargeSeedCount)chargeSeedStartMs=nowMs;
            chargeSeedLastMs=nowMs;
            chargeSeed[chargeSeedCount++]=watts;
            if(chargeSeedCount<chargeSeed.size())return;
            std::sort(chargeSeed.begin(),chargeSeed.end());
            filteredWatts=chargeSeed[1];
            chargeSeedCount=0;
        } else if (!hasBaseline || significantChange) {
            filteredWatts = watts;
        } else {
            const auto realGap = elapsedMs(nowMs,lastSampleMs);
            const auto effectiveGap = flow==BatteryFlow::Charging ? std::min<std::uint64_t>(realGap,hadGap?2'000:5'000) : realGap;
            const auto sampleGapMs = static_cast<double>(effectiveGap);
            const double weight = -std::expm1(-sampleGapMs / powerTimeConstantMs);
            filteredWatts += (watts - filteredWatts) * weight;
        }
        lastSampleMs = nowMs;

        if (!significantChange) {
            if (!displayedMinutes && flow!=BatteryFlow::Charging && elapsedMs(nowMs, firstSampleMs) < dischargeWarmupMs) return;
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

    void clearEstimate(){
        filteredWatts=0;
        displayedMinutes.reset();
        chargeSeedCount=0;
    }

public:
    static constexpr double minimumDischargeWatts = 0.2;

    void reset() { *this = {}; }

    bool expired(std::int64_t nowMs) const {
        if(flow==BatteryFlow::Unknown)return false;
        const auto age=elapsedMs(nowMs,lastFlowSampleMs);
        return age>=BatteryTelemetryDebounce::maxAgeMs ||
            (flow==BatteryFlow::Discharging&&age>staleMs);
    }

    BatteryRuntimeReading update(double stateOfCharge, std::optional<double> netWatts,
                                 bool connected, bool full, std::int64_t nowMs, bool countGap=true) {
        if(filteredWatts>0&&elapsedMs(nowMs,lastSampleMs)>=BatteryTelemetryDebounce::maxAgeMs)
            clearEstimate();
        const bool validWatts = netWatts && std::isfinite(*netWatts);
        const double signedWatts = validWatts ? *netWatts : 0;
        const bool discharging = signedWatts < -minimumDischargeWatts;
        if((lastConnected&&*lastConnected!=connected)||expired(nowMs))reset();
        lastConnected=connected;
        const bool outletFromFull=connected&&full&&!discharging;
        if(!outletFromFull&&(!validWatts||(!connected&&!discharging))){
            if(countGap&&++missingPowerSamples>=5)reset();
            if(countGap&&++missingEstimateSamples>=5)clearEstimate();
            hadGap=true;
            return {flow,displayedMinutes};
        }
        missingPowerSamples=0;

        const double watts = std::abs(signedWatts);
        BatteryFlow nextFlow = discharging ? BatteryFlow::Discharging : BatteryFlow::Charging;
        const bool weakReversal = flow != BatteryFlow::Unknown && flow != BatteryFlow::Outlet &&
            flow != nextFlow && lastWatts <= outletExitWatts && watts <= outletExitWatts;
        if (connected && (outletFromFull || watts <= minimumDischargeWatts || weakReversal ||
                          (flow == BatteryFlow::Outlet && watts <= outletExitWatts))) {
            nextFlow = BatteryFlow::Outlet;
        }

        if (nextFlow != flow) reset();
        lastConnected=connected;
        flow = nextFlow;
        lastWatts = watts;
        lastFlowSampleMs = nowMs;

        if (flow != BatteryFlow::Outlet && stateOfCharge >= 0 && stateOfCharge <= 100) {
            missingEstimateSamples=0;
            const double percent = flow == BatteryFlow::Charging ? 100 - stateOfCharge : stateOfCharge;
            updateEstimate(percent, watts, nowMs);
            hadGap=false;
        }else if(flow!=BatteryFlow::Outlet){
            if(countGap&&++missingEstimateSamples>=5)clearEstimate();
            hadGap=true;
        }
        return {flow, displayedMinutes};
    }
};
