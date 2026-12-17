#include "../../remote_global.h"

#ifdef HAVE_CRSF

#include "elrs_input_model.h"

namespace {

static bool claimRoutingChannel(uint8_t channel, uint16_t &used)
{
    if(channel > 16) return false;
    if(channel == 0) return true;
    const uint16_t bit = (uint16_t)1 << (channel - 1);
    if(used & bit) return false;
    used |= bit;
    return true;
}

static long clampLong(long value, long lo, long hi)
{
    return (value < lo) ? lo : ((value > hi) ? hi : value);
}

static int16_t mapAxisSegment(int16_t raw, int16_t inMin, int16_t inMax, int16_t outMin, int16_t outMax)
{
    long mapped;
    long outLo = (outMin < outMax) ? outMin : outMax;
    long outHi = (outMin > outMax) ? outMin : outMax;
    long numerator;
    long denominator;

    if(inMin == inMax) {
        return outMin;
    }

    numerator = (long)(raw - inMin) * (long)(outMax - outMin);
    denominator = (long)(inMax - inMin);

    if((numerator >= 0 && denominator > 0) || (numerator <= 0 && denominator < 0)) {
        numerator += denominator / 2;
    } else {
        numerator -= denominator / 2;
    }

    mapped = numerator / denominator + outMin;
    mapped = clampLong(mapped, outLo, outHi);

    return (int16_t)mapped;
}

static int16_t moveToward(int16_t start, int16_t target, uint16_t amount)
{
    long delta = (long)target - start;

    if(delta > 0) {
        return (int16_t)(start + (int16_t)clampLong((long)amount, 0, delta));
    }

    return (int16_t)(start - (int16_t)clampLong((long)amount, 0, -delta));
}

static int16_t mapAxisToUs(const ELRSInputAxisProfile &profile, int16_t raw)
{
    const int16_t midUs = ELRS_INPUT_US_MID;
    int16_t lowUs = profile.reverse ? ELRS_INPUT_US_MAX : ELRS_INPUT_US_MIN;
    int16_t highUs = profile.reverse ? ELRS_INPUT_US_MIN : ELRS_INPUT_US_MAX;
    int16_t lowThreshold;
    int16_t highThreshold;
    int16_t deadbandLo;
    int16_t deadbandHi;
    int16_t deadbandMin;
    int16_t deadbandMax;

    if(profile.minimum == profile.center ||
       profile.maximum == profile.center ||
       profile.minimum == profile.maximum) {
        return ELRS_INPUT_US_MID;
    }

    deadbandLo = moveToward(profile.center, profile.minimum, profile.deadband);
    deadbandHi = moveToward(profile.center, profile.maximum, profile.deadband);
    deadbandMin = (deadbandLo < deadbandHi) ? deadbandLo : deadbandHi;
    deadbandMax = (deadbandLo > deadbandHi) ? deadbandLo : deadbandHi;

    if(raw >= deadbandMin && raw <= deadbandMax) {
        return midUs;
    }

    lowThreshold = deadbandLo;
    highThreshold = deadbandHi;

    if((profile.minimum < profile.center) ? (raw < lowThreshold) : (raw > lowThreshold)) {
        int16_t mapped = mapAxisSegment(raw, lowThreshold, profile.minimum, midUs, lowUs);

        if(mapped == midUs) {
            mapped = (lowUs < midUs) ? (int16_t)(midUs - 1) : (int16_t)(midUs + 1);
        }

        return mapped;
    }

    int16_t mapped = mapAxisSegment(raw, highThreshold, profile.maximum, midUs, highUs);

    if(mapped == midUs) {
        mapped = (highUs > midUs) ? (int16_t)(midUs + 1) : (int16_t)(midUs - 1);
    }

    return mapped;
}

}

int16_t elrsInputModelApplyExpo(int16_t linearUs, uint8_t expo, bool centered)
{
    linearUs = (int16_t)clampLong(linearUs, ELRS_INPUT_US_MIN, ELRS_INPUT_US_MAX);
    if(!expo || expo > 100) return linearUs;

    const int16_t origin = centered ? ELRS_INPUT_US_MID : ELRS_INPUT_US_MIN;
    const int16_t offset = linearUs - origin;
    const bool negative = offset < 0;
    const uint32_t magnitude = negative ? -offset : offset;
    const uint32_t spanSquared = centered ? 250000U : 1000000U;
    const uint32_t cube = magnitude * magnitude * magnitude;
    // Split the cubic term before weighting: cube <= 1e9, remainder * expo < 1e8.
    // Truncating that term before the final /100 preserves the original rounding.
    const uint32_t scaled = (100 - expo) * magnitude + expo * (cube / spanSquared) +
                            expo * (cube % spanSquared) / spanSquared;
    const int16_t shaped = (int16_t)((scaled + 50) / 100);
    return origin + (negative ? -shaped : shaped);
}

int16_t elrsInputModelAxisToUs(const ELRSInputAxisProfile &profile, int16_t raw)
{
    int16_t linearUs = mapAxisToUs(profile, raw);
    return elrsIsValidInputAxisProfile(profile)
        ? elrsInputModelApplyExpo(linearUs, profile.expo, true) : linearUs;
}

int16_t elrsInputModelThrottleToUs(const ELRSInputAxisProfile &profile, int16_t raw, uint16_t idleDeadband)
{
    if(!elrsIsValidInputAxisProfile(profile)) {
        return mapAxisToUs(profile, raw);
    }
    if(!idleDeadband) {
        return elrsInputModelApplyExpo(mapAxisToUs(profile, raw), profile.expo, false);
    }
    ELRSInputAxisProfile adjusted = profile;
    int16_t &idle = adjusted.reverse ? adjusted.maximum : adjusted.minimum;
    int span = (int)idle - adjusted.center;
    if(span < 0) span = -span;
    uint16_t amount = (idleDeadband < span) ? idleDeadband : (uint16_t)(span - 1);
    idle = moveToward(idle, adjusted.center, amount);
    int otherSpan = (int)(adjusted.reverse ? adjusted.minimum : adjusted.maximum) - adjusted.center;
    if(otherSpan < 0) otherSpan = -otherSpan;
    int smallerSpan = (span - amount < otherSpan) ? span - amount : otherSpan;
    // A center deadband must leave a nonzero mapping segment at both endpoints.
    adjusted.deadband = (uint16_t)clampLong(adjusted.deadband, 0, smallerSpan - 1);
    return elrsInputModelApplyExpo(mapAxisToUs(adjusted, raw), profile.expo, false);
}

ELRSOutputLimits elrsDefaultOutputLimits()
{
    return {ELRS_INPUT_US_MIN, ELRS_INPUT_US_MAX};
}

bool elrsIsValidOutputLimits(const ELRSOutputLimits &limits)
{
    return limits.minimumUs >= ELRS_INPUT_US_MIN && limits.minimumUs <= ELRS_INPUT_US_MID &&
           limits.maximumUs >= ELRS_INPUT_US_MID && limits.maximumUs <= ELRS_INPUT_US_MAX;
}

ELRSOutputLimits elrsSanitizeOutputLimits(const ELRSOutputLimits &limits)
{
    return elrsIsValidOutputLimits(limits) ? limits : elrsDefaultOutputLimits();
}

int16_t elrsApplyOutputLimits(const ELRSOutputLimits &limits, int16_t us)
{
    const ELRSOutputLimits bounds = elrsSanitizeOutputLimits(limits);
    us = (int16_t)clampLong(us, ELRS_INPUT_US_MIN, ELRS_INPUT_US_MAX);
    return (us <= ELRS_INPUT_US_MID)
        ? mapAxisSegment(us, ELRS_INPUT_US_MIN, ELRS_INPUT_US_MID, bounds.minimumUs, ELRS_INPUT_US_MID)
        : mapAxisSegment(us, ELRS_INPUT_US_MID, ELRS_INPUT_US_MAX, ELRS_INPUT_US_MID, bounds.maximumUs);
}

uint16_t elrsInputUsToCrsfTicks(int16_t us)
{
    long clampedUs = clampLong(us, ELRS_INPUT_US_MIN, ELRS_INPUT_US_MAX);
    long spanUs = ELRS_INPUT_US_MAX - ELRS_INPUT_US_MIN;
    long spanTicks = ELRS_CRSF_CHANNEL_MAX - ELRS_CRSF_CHANNEL_MIN;
    long ticks = (clampedUs - ELRS_INPUT_US_MIN) * spanTicks + (spanUs / 2);

    ticks = ticks / spanUs + ELRS_CRSF_CHANNEL_MIN;
    return (uint16_t)ticks;
}

ELRSInputAxisProfile elrsDefaultInputAxisProfile()
{
    ELRSInputAxisProfile profile;

    profile.minimum = 0;
    profile.center = 1024;
    profile.maximum = 2047;
    profile.reverse = 0;
    profile.deadband = 0;
    profile.expo = 0;

    return profile;
}

ELRSGimbalRouting elrsDefaultGimbalRouting()
{
    ELRSGimbalRouting routing;

    routing.aileronChannel = 1;
    routing.elevatorChannel = 2;
    routing.throttleChannel = 3;
    routing.rudderChannel = 4;

    return routing;
}

bool elrsIsValidInputAxisProfile(const ELRSInputAxisProfile &profile)
{
    const int low = profile.minimum < profile.maximum ? profile.minimum : profile.maximum;
    const int high = profile.minimum < profile.maximum ? profile.maximum : profile.minimum;
    return low >= 0 && high <= 2047 &&
           low + profile.deadband < profile.center && profile.center + profile.deadband < high;
}

ELRSInputAxisProfile elrsSanitizeInputAxisProfile(const ELRSInputAxisProfile &profile)
{
    if(elrsIsValidInputAxisProfile(profile)) {
        ELRSInputAxisProfile sanitized = profile;
        if(sanitized.expo > 100) sanitized.expo = 0;
        return sanitized;
    }

    return elrsDefaultInputAxisProfile();
}

bool elrsIsValidGimbalRouting(const ELRSGimbalRouting &routing)
{
    uint16_t used = 0;
    const uint8_t channels[] = {routing.aileronChannel, routing.elevatorChannel,
                              routing.throttleChannel, routing.rudderChannel};
    for(uint8_t channel : channels) {
        if(!claimRoutingChannel(channel, used)) return false;
    }
    return true;
}

ELRSGimbalRouting elrsSanitizeGimbalRouting(const ELRSGimbalRouting &routing)
{
    if(elrsIsValidGimbalRouting(routing)) {
        return routing;
    }

    return elrsDefaultGimbalRouting();
}

ELRSSwitchRouting elrsDefaultSwitchRouting()
{
    ELRSSwitchRouting routing;
    for(int i = 0; i < ELRS_SWITCH_INPUT_COUNT; i++) routing.channels[i] = 5 + i;
    return routing;
}

bool elrsIsValidSwitchRouting(const ELRSSwitchRouting &routing)
{
    uint16_t used = 0;
    for(uint8_t channel : routing.channels) {
        if(!claimRoutingChannel(channel, used)) return false;
    }
    return true;
}

ELRSSwitchRouting elrsSanitizeSwitchRouting(const ELRSSwitchRouting &routing)
{
    return elrsIsValidSwitchRouting(routing) ? routing : elrsDefaultSwitchRouting();
}

bool elrsIsValidInputRouting(const ELRSGimbalRouting &gimbals, const ELRSSwitchRouting &switches)
{
    if(!elrsIsValidGimbalRouting(gimbals) || !elrsIsValidSwitchRouting(switches)) return false;
    for(uint8_t channel : switches.channels) {
        if(channel == 0) continue;
        if(channel == gimbals.aileronChannel || channel == gimbals.elevatorChannel ||
           channel == gimbals.throttleChannel || channel == gimbals.rudderChannel) return false;
    }
    return true;
}

void elrsSanitizeInputRouting(ELRSGimbalRouting &gimbals, ELRSSwitchRouting &switches)
{
    if(!elrsIsValidInputRouting(gimbals, switches)) {
        gimbals = elrsDefaultGimbalRouting();
        switches = elrsDefaultSwitchRouting();
    }
}


namespace {
// Source 25 stays MAX; logical IDs above L08 skip it to preserve existing settings.
bool validBooleanSource(uint8_t source, uint8_t maximum)
{
    const uint8_t id = source & 0x7f;
    return id >= 5 && id <= maximum && id != 25;
}

bool readBooleanSource(uint8_t source, const ELRSLogicInputs &inputs,
                       const ELRSLogicResult &logic, bool &state)
{
    const uint8_t id = source & 0x7f;
    if(id >= 5 && id <= 16) {
        const uint16_t bit = (uint16_t)1 << (id - 5);
        if(!(inputs.validSwitches & bit)) return false;
        state = inputs.switchStates & bit;
    } else if(id >= 17 && id <= 33 && id != 25) {
        const uint16_t bit = (uint16_t)1 << (id - 17 - (id > 25));
        if(!(logic.valid & bit)) return false;
        state = logic.states & bit;
    } else return false;
    if(source & 0x80) state = !state;
    return true;
}
}

ELRSLogicConfig elrsDefaultLogicConfig() { return {}; }

bool elrsIsValidLogicConfig(const ELRSLogicConfig &config)
{
    for(uint8_t i = 0; i < ELRS_LOGIC_COUNT; i++) {
        const ELRSLogicRule &r = config.rules[i];
        if(!r.function) {
            if(r.sourceA || r.sourceB || r.threshold || r.andSwitch) return false;
            continue;
        }
        if(r.function > 5 || (r.andSwitch && !validBooleanSource(r.andSwitch, 16 + i + (i > 8)))) return false;
        if(r.function <= 2) {
            if(r.sourceA < 1 || r.sourceA > 4 || r.sourceB || r.threshold < -100 || r.threshold > 100) return false;
        } else if(!validBooleanSource(r.sourceA, 16 + i + (i > 8)) ||
                  !validBooleanSource(r.sourceB, 16 + i + (i > 8)) || r.threshold) return false;
    }
    return true;
}

ELRSLogicResult elrsEvaluateLogic(const ELRSLogicConfig &config, const ELRSLogicInputs &inputs)
{
    ELRSLogicResult result = {};
    if(!elrsIsValidLogicConfig(config)) return result;
    for(uint8_t i = 0; i < ELRS_LOGIC_COUNT; i++) {
        const ELRSLogicRule &r = config.rules[i];
        if(!r.function) continue;
        bool state, a, b;
        if(r.function <= 2) {
            const int16_t us = inputs.axesUs[r.sourceA - 1];
            if(!inputs.axesValid || us < ELRS_INPUT_US_MIN || us > ELRS_INPUT_US_MAX) continue;
            const int16_t threshold = 1500 + 5 * r.threshold;
            state = r.function == 1 ? us > threshold : us < threshold;
        } else {
            if(!readBooleanSource(r.sourceA, inputs, result, a) ||
               !readBooleanSource(r.sourceB, inputs, result, b)) continue;
            state = r.function == 3 ? a && b : r.function == 4 ? a || b : a != b;
        }
        if(r.andSwitch) {
            if(!readBooleanSource(r.andSwitch, inputs, result, a)) continue;
            state = state && a;
        }
        result.valid |= (uint16_t)1 << i;
        if(state) result.states |= (uint16_t)1 << i;
    }
    return result;
}


ELRSMixConfig elrsDefaultMixConfig() { return {}; }

bool elrsIsValidMixConfig(const ELRSMixConfig &config)
{
    for(const ELRSMixLine &r : config.lines) {
        if(!r.channel) {
            if(r.source || r.switchSource || r.weight || r.offset || r.multiplex) return false;
            continue;
        }
        if(r.channel > 16 || r.multiplex > 2 || r.weight < -100 || r.weight > 100 ||
           r.offset < -100 || r.offset > 100) return false;
        if(!((r.source >= 1 && r.source <= 4) || r.source == 25 || validBooleanSource(r.source, 33))) return false;
        if(r.switchSource && !validBooleanSource(r.switchSource, 33)) return false;
    }
    return true;
}

bool elrsIsValidModelReferences(const ELRSLogicConfig &logic, const ELRSMixConfig &mixes)
{
    if(!elrsIsValidLogicConfig(logic) || !elrsIsValidMixConfig(mixes)) return false;
    const auto exists = [&logic](uint8_t source) {
        const uint8_t id = source & 0x7f;
        if(id < 17 || id == 25) return true;
        const uint8_t index = id - 17 - (id > 25);
        return index < ELRS_LOGIC_COUNT && logic.rules[index].function != 0;
    };
    for(const auto &r : logic.rules) {
        if(!exists(r.sourceA) || !exists(r.sourceB) || !exists(r.andSwitch)) return false;
    }
    for(const auto &r : mixes.lines) {
        if(!exists(r.source) || !exists(r.switchSource)) return false;
    }
    return true;
}

ELRSMixResult elrsEvaluateMixes(const ELRSMixConfig &config, const ELRSLogicInputs &inputs,
    const ELRSLogicResult &logic, const int16_t baseChannelsUs[16], uint16_t baseClaimedChannels)
{
    ELRSMixResult result = {};
    int32_t values[16];
    for(int i = 0; i < 16; i++) {
        result.valuesUs[i] = (int16_t)clampLong(baseChannelsUs[i], 1000, 2000);
        values[i] = result.valuesUs[i] - 1500;
    }
    if(!elrsIsValidMixConfig(config)) return result;
    uint16_t targets = 0;
    for(const ELRSMixLine &r : config.lines) {
        if(!r.channel) continue;
        const uint16_t bit = (uint16_t)1 << (r.channel - 1);
        targets |= bit;
        if(!(baseClaimedChannels & bit)) values[r.channel - 1] = 0;
    }
    for(const ELRSMixLine &r : config.lines) {
        if(!r.channel) continue;
        const uint16_t bit = (uint16_t)1 << (r.channel - 1);
        bool state;
        if(r.switchSource) {
            if(!readBooleanSource(r.switchSource, inputs, logic, state)) {
                result.invalidChannels |= bit;
                continue;
            }
            if(!state) continue;
        }
        int32_t source;
        if(r.source <= 4) {
            const int16_t us = inputs.axesUs[r.source - 1];
            if(!inputs.axesValid || us < 1000 || us > 2000) {
                result.invalidChannels |= bit;
                continue;
            }
            source = us - 1500;
        } else if(r.source == 25) source = 500;
        else {
            if(!readBooleanSource(r.source, inputs, logic, state)) {
                result.invalidChannels |= bit;
                continue;
            }
            source = state ? 500 : -500;
        }
        const int32_t contribution = source * r.weight / 100 + r.offset * 5;
        int32_t &value = values[r.channel - 1];
        if(r.multiplex == 0) value += contribution;
        // Sixteen Multiply lines fit int32_t, but their products need a wider intermediate.
        else if(r.multiplex == 1) value = (int64_t)value * contribution / 500;
        else value = contribution;
    }
    for(int i = 0; i < 16; i++) {
        const uint16_t bit = (uint16_t)1 << i;
        if(targets & bit) result.valuesUs[i] = (result.invalidChannels & bit) ? 1000 :
            (int16_t)(1500 + clampLong(values[i], -500, 500));
    }
    return result;
}

bool elrsIsValidTimeTravelConfig(const ELRSTimeTravelConfig &config,
    const ELRSGimbalRouting &gimbals, const ELRSMixConfig &mixes)
{
    if(config.enabled > 1 || config.channel > 16) return false;
    if(!config.enabled) return true;
    if(!config.channel || config.channel == gimbals.aileronChannel ||
       config.channel == gimbals.elevatorChannel || config.channel == gimbals.throttleChannel ||
       config.channel == gimbals.rudderChannel) return false;
    for(const auto &line : mixes.lines) if(line.channel == config.channel) return false;
    return true;
}

#endif // HAVE_CRSF
