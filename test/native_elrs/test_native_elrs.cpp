#include <deque>
#include <cstring>
#include <string>
#include <vector>

#include <unity.h>

#include "src/CRSF/elrs_crsf_core.h"
#include "src/CRSF/elrs_input_model.h"
#include "src/CRSF/elrs_device_config.h"

namespace {

constexpr uint8_t AXIS_AILERON = 0;
constexpr uint8_t AXIS_ELEVATOR = 1;
constexpr uint8_t AXIS_RUDDER = 2;
constexpr uint8_t AXIS_THROTTLE = 3;

enum DisplayMode {
    DISPLAY_NONE = 0,
    DISPLAY_TEXT,
    DISPLAY_SPEED
};

class FakeHost : public ELRSCrsfHost {
    public:
        FakeHost()
        {
            resetCalibrationDefaults();
        }

        void resetCalibrationDefaults()
        {
            for(int i = 0; i < ELRS_GIMBAL_AXIS_COUNT; i++) {
                calibration[i].minimum = 0;
                calibration[i].center = 1024;
                calibration[i].maximum = 2047;
            }
        }

        void logMessage(const char *message) override
        {
            logs.push_back(message ? message : "");
        }

        void startSerial(uint32_t baud, bool invert) override
        {
            bauds.push_back(baud);
            inversions.push_back(invert);
            driverEnabled = false;
        }

        void stopSerial() override
        {
            stopSerialCount++;
        }

        int serialAvailable() override
        {
            return (int)rx.size();
        }

        int serialRead() override
        {
            if(rx.empty()) {
                return -1;
            }

            uint8_t value = rx.front();
            rx.pop_front();
            serialReadCount++;
            return value;
        }

        size_t serialWrite(const uint8_t *data, size_t len) override
        {
            txStarts.push_back(fakeMicros);
            writes.push_back(std::vector<uint8_t>(data, data + len));
            driverStatesDuringWrite.push_back(driverEnabled);
            if(loopbackWriteToRx) {
                for(size_t i = 0; i < len; i++) {
                    rx.push_back(data[i]);
                }
            }
            if(!rxAppendAfterWrite.empty()) {
                for(size_t i = 0; i < rxAppendAfterWrite.size(); i++) {
                    rx.push_back(rxAppendAfterWrite[i]);
                }
                rxAppendAfterWrite.clear();
            }
            return len;
        }

        void serialFlush() override
        {
            if(costedIo) advanceTime((uint32_t)((writes.back().size() * 10000000ULL + bauds.back() - 1) / bauds.back()) + extraFlushUs);
            txStops.push_back(fakeMicros);
            flushCount++;
        }

        void setDriverEnabled(bool enabled) override
        {
            if(costedIo && !enabled) advanceTime(40);
            (enabled ? oeOnTimes : oeOffTimes).push_back(fakeMicros);
            if(driverTransitions.empty() || driverTransitions.back() != enabled) {
                driverTransitions.push_back(enabled);
            }
            driverEnabled = enabled;
            if(costedIo) advanceTime(enabled ? 40 : 150);
        }

        void discardSerialInput() override
        {
            rx.clear();
            discardSerialCount++;
        }

        unsigned long microsNow() override
        {
            return fakeMicros;
        }

        unsigned long millisNow() { return fakeMillis; }

        void setTime(uint32_t ms, uint32_t us)
        {
            fakeMillis = ms;
            fakeMicros = us;
            subMillisUs = us % 1000;
        }

        void advanceTime(uint32_t us)
        {
            fakeMicros += us;
            fakeMillis += (subMillisUs + us) / 1000;
            subMillisUs = (subMillisUs + us) % 1000;
        }

        ELRSAxesResult sampleAxes(int16_t axesOut[ELRS_GIMBAL_AXIS_COUNT], uint32_t &completedAt,
                                  ELRSAxesRequest request, uint32_t) override
        {
            if(request != ELRS_AXES_POLL) axesAwaiting = true;
            if(!axesAvailable) { axesAwaiting = false; return ELRS_AXES_ERROR; }
            if(!axesAwaiting || axesPending) return ELRS_AXES_PENDING;
            advanceTime(sampleCostUs);
            sampleCompletions.push_back(fakeMicros);
            for(int i = 0; i < ELRS_GIMBAL_AXIS_COUNT; i++) axesOut[i] = axes[i];
            completedAt = fakeMillis;
            axesAwaiting = false;
            return ELRS_AXES_READY;
        }

        int16_t rawThrottleSample() const override
        {
            return useRawThrottleOverride ? rawThrottleOverride : axes[AXIS_THROTTLE];
        }

        bool readFakePowerSwitch() override
        {
            return fakePower;
        }

        bool readStopSwitch() override
        {
            return stop;
        }

        bool readButtonA() override
        {
            return buttonA;
        }

        bool readButtonB() override
        {
            return buttonB;
        }

        bool readCalibrationButton() override
        {
            return calibrationButton;
        }

        bool samplePackStates(uint8_t &states) override
        {
            if(!packAvailable) {
                return false;
            }

            states = packStates;
            return true;
        }

        void scanLocalSwitches(uint16_t states, uint16_t validMask) override
        {
            localScanCount++;
            localStates = states;
            localValidMask = validMask;
        }

        void displayOn() override
        {
            displayOnCalled = true;
        }

        void displaySetText(const char *text) override
        {
            displayMode = DISPLAY_TEXT;
            displayText = text ? text : "";
        }

        void displaySetSpeed(int speed) override
        {
            displayMode = DISPLAY_SPEED;
            displaySpeed = speed;
        }

        void displayShow() override
        {
            displayShows++;
        }

        void setPowerLed(bool state) override
        {
            powerLed = state;
        }

        bool getPowerLed() const override
        {
            return powerLed;
        }

        void setLevelMeter(bool state) override
        {
            levelMeter = state;
        }

        bool getLevelMeter() const override
        {
            return levelMeter;
        }

        void setStopLed(bool state) override
        {
            stopLed = state;
        }

        void loadCalibration(ELRSAxisCalibrationData *cal, int count) override
        {
            for(int i = 0; i < count && i < ELRS_GIMBAL_AXIS_COUNT; i++) {
                cal[i] = calibration[i];
            }
        }

        bool saveCalibration(const ELRSAxisCalibrationData *cal, int count) override
        {
            savedCalibrationCount = count;
            if(!calibrationWriteOk) return false;
            for(int i = 0; i < count && i < ELRS_GIMBAL_AXIS_COUNT; i++) {
                calibration[i] = cal[i];
            }
            return true;
        }

        void queueFrame(const std::vector<uint8_t> &frame)
        {
            for(size_t i = 0; i < frame.size(); i++) {
                rx.push_back(frame[i]);
            }
        }

        int16_t axes[ELRS_GIMBAL_AXIS_COUNT] = { 1024, 1024, 1024, 1024 };
        ELRSAxisCalibrationData calibration[ELRS_GIMBAL_AXIS_COUNT];
        bool axesAvailable = true;
        bool axesPending = false;
        bool useRawThrottleOverride = false;
        int16_t rawThrottleOverride = 0;
        bool axesAwaiting = false;
        bool fakePower = false;
        bool stop = false;
        bool buttonA = false;
        bool buttonB = false;
        bool calibrationButton = false;
        bool packAvailable = true;
        uint8_t packStates = 0;
        uint16_t localStates = 0, localValidMask = 0;
        int localScanCount = 0;

        bool soundPending = false, soundPlaying = false;
        int soundRequests = 0;
        float simulatedSpeed = 0;
        void requestTimeTravelSound(bool start) override { soundPending = start; if(start) ++soundRequests; else soundPlaying = false; }
        bool timeTravelSoundPending() const override { return soundPending; }
        bool timeTravelSoundPlaying() const override { return soundPlaying; }
        float propSpeed() const override { return simulatedSpeed; }

        bool driverEnabled = false;
        uint32_t fakeMicros = 0, fakeMillis = 0, subMillisUs = 0;
        uint32_t sampleCostUs = 0, extraFlushUs = 0;
        bool costedIo = false;
        std::vector<uint32_t> txStarts, txStops, oeOnTimes, oeOffTimes, sampleCompletions;
        int serialReadCount = 0;
        bool displayOnCalled = false;
        bool powerLed = false;
        bool levelMeter = false;
        bool stopLed = false;
        int displaySpeed = -1;
        int displayShows = 0;
        int savedCalibrationCount = 0;
        bool calibrationWriteOk = true;
        int discardSerialCount = 0;
        int stopSerialCount = 0;
        int flushCount = 0;
        DisplayMode displayMode = DISPLAY_NONE;
        std::string displayText;
        std::deque<uint8_t> rx;
        bool loopbackWriteToRx = false;
        std::vector<uint8_t> rxAppendAfterWrite;
        std::vector<std::string> logs;
        std::vector<uint32_t> bauds;
        std::vector<bool> inversions;
        std::vector<bool> driverTransitions;
        std::vector<bool> driverStatesDuringWrite;
        std::vector<std::vector<uint8_t> > writes;
};

static ELRSCrsfCoreConfig defaultConfig()
{
    ELRSCrsfCoreConfig config;
    config.haveButtonPack = true;
    config.usePowerLed = false;
    config.useLevelMeter = false;
    config.powerLedOnFakePower = true;
    config.levelMeterOnFakePower = true;
    return config;
}

static void enableAllLogicAndMixes(ELRSCrsfCoreConfig &config)
{
    for(uint8_t i = 0; i < ELRS_LOGIC_COUNT; i++) {
        config.logic.rules[i] = {3, 133, (uint8_t)(i ? 16 + i + (i > 8) : 134), 0, 0};
        config.mixes.lines[i] = {(uint8_t)(i + 1), (uint8_t)(17 + i + (i >= 8)), 0, 100, 0, 2};
    }
}

static std::vector<uint8_t> makeFrame(uint8_t type, const std::vector<uint8_t> &payload)
{
    std::vector<uint8_t> frame;
    frame.push_back(0xC8);
    frame.push_back((uint8_t)(payload.size() + 2));
    frame.push_back(type);
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.push_back(ELRSCrsfCore::crc8D5(&frame[2], payload.size() + 1));
    return frame;
}

static std::vector<uint8_t> makeFrameWithSync(uint8_t syncByte, uint8_t type, const std::vector<uint8_t> &payload)
{
    std::vector<uint8_t> frame = makeFrame(type, payload);

    frame[0] = syncByte;
    return frame;
}

static std::vector<uint8_t> makeExtendedFrame(uint8_t syncByte, uint8_t type, uint8_t dest, uint8_t orig, const std::vector<uint8_t> &payload)
{
    std::vector<uint8_t> frame;

    frame.push_back(syncByte);
    frame.push_back((uint8_t)(payload.size() + 4));
    frame.push_back(type);
    frame.push_back(dest);
    frame.push_back(orig);
    frame.insert(frame.end(), payload.begin(), payload.end());
    frame.push_back(ELRSCrsfCore::crc8D5(&frame[2], payload.size() + 3));

    return frame;
}

static std::vector<uint8_t> makeDeviceInfoFrame(const char *name, uint8_t fieldCount)
{
    std::vector<uint8_t> payload;
    const char *deviceName = name ? name : "ExpressLRS TX";

    payload.insert(payload.end(), deviceName, deviceName + strlen(deviceName) + 1);
    payload.push_back(0x45);
    payload.push_back(0x4C);
    payload.push_back(0x52);
    payload.push_back(0x53);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(fieldCount);
    payload.push_back(0x00);

    return makeExtendedFrame(0xEE, 0x29, 0xEA, 0xEE, payload);
}

static std::vector<uint8_t> makeTextSelectionEntryFrame(uint8_t fieldId, const char *name, const char *options, uint8_t value, uint8_t maxValue, const char *unit = "")
{
    std::vector<uint8_t> payload;

    payload.push_back(fieldId);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x09);
    payload.insert(payload.end(), name, name + strlen(name) + 1);
    payload.insert(payload.end(), options, options + strlen(options) + 1);
    payload.push_back(value);
    payload.push_back(0x00);
    payload.push_back(maxValue);
    payload.push_back(0x00);
    payload.insert(payload.end(), unit, unit + strlen(unit) + 1);

    return makeExtendedFrame(0xEE, 0x2B, 0xEA, 0xEE, payload);
}

static std::vector<uint8_t> makeTextSelectionEntryData(const char *name, const char *options, uint8_t value, uint8_t maxValue)
{
    std::vector<uint8_t> data;

    data.push_back(0x00);
    data.push_back(0x09);
    data.insert(data.end(), name, name + strlen(name) + 1);
    data.insert(data.end(), options, options + strlen(options) + 1);
    data.push_back(value);
    data.push_back(0x00);
    data.push_back(maxValue);
    data.push_back(0x00);
    data.push_back(0x00);

    return data;
}

static std::vector<uint8_t> makeParameterEntryFrame(uint8_t fieldId, const char *name, uint8_t type)
{
    std::vector<uint8_t> payload;

    payload.push_back(fieldId);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(type);
    payload.insert(payload.end(), name, name + strlen(name) + 1);

    return makeExtendedFrame(0xEE, 0x2B, 0xEA, 0xEE, payload);
}

static std::vector<uint8_t> makeParameterChunkFrame(uint8_t fieldId, uint8_t chunksRemain, const std::vector<uint8_t> &chunkData)
{
    std::vector<uint8_t> payload;

    payload.push_back(fieldId);
    payload.push_back(chunksRemain);
    payload.insert(payload.end(), chunkData.begin(), chunkData.end());

    return makeExtendedFrame(0xEE, 0x2B, 0xEA, 0xEE, payload);
}

static int countWrittenFrameType(const FakeHost &host, uint8_t type)
{
    int count = 0;

    for(size_t i = 0; i < host.writes.size(); i++) {
        if(host.writes[i].size() >= 3 && host.writes[i][2] == type) {
            count++;
        }
    }

    return count;
}

static const std::vector<uint8_t> *findWrittenFrameType(const FakeHost &host, uint8_t type, int occurrence)
{
    int seen = 0;

    for(size_t i = 0; i < host.writes.size(); i++) {
        if(host.writes[i].size() >= 3 && host.writes[i][2] == type) {
            if(seen == occurrence) {
                return &host.writes[i];
            }
            seen++;
        }
    }

    return NULL;
}

static std::string writtenFrameTypes(const FakeHost &host)
{
    std::string result;

    for(size_t i = 0; i < host.writes.size(); i++) {
        char buf[8];

        if(i) {
            result += ' ';
        }
        if(host.writes[i].size() >= 3) {
            snprintf(buf, sizeof(buf), "%02X", host.writes[i][2]);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        result += buf;
    }

    return result;
}

static bool logsContain(const FakeHost &host, const char *needle)
{
    if(!needle || !*needle) {
        return false;
    }

    for(size_t i = 0; i < host.logs.size(); i++) {
        if(host.logs[i].find(needle) != std::string::npos) {
            return true;
        }
    }

    return false;
}

static std::vector<uint8_t> makeGarbage()
{
    return std::vector<uint8_t>{ 0x00, 0x7F, 0x81, 0x42, 0x18, 0xFF, 0x10 };
}

static void queueBytes(FakeHost &host, const std::vector<uint8_t> &bytes)
{
    for(size_t i = 0; i < bytes.size(); i++) {
        host.rx.push_back(bytes[i]);
    }
}

static ELRSCrsfStatus statusOf(ELRSCrsfCore &core)
{
    return core.getStatus();
}

static void loopAt(ELRSCrsfCore &core, FakeHost &host, unsigned long nowMs, unsigned long nowUs, int battWarn = 0)
{
    host.setTime((uint32_t)nowMs, (uint32_t)nowUs);
    core.loop(host, nowMs, nowUs, battWarn);
}

static void loopAtMs(ELRSCrsfCore &core, FakeHost &host, uint32_t nowMs, int battWarn)
{
    loopAt(core, host, nowMs, (uint32_t)(nowMs * 1000U), battWarn);
}

static bool beginAt(ELRSCrsfCore &core, FakeHost &host, const ELRSCrsfCoreConfig &config, uint32_t ms, uint32_t us)
{
    host.setTime(ms, us);
    return core.begin(host, config, ms, us);
}

static bool beginAt(ELRSCrsfCore &core, FakeHost &host, const ELRSCrsfCoreConfig &config, uint32_t ms)
{
    return beginAt(core, host, config, ms, (uint32_t)(ms * 1000U));
}

static void transportAt(ELRSCrsfTransport &transport, FakeHost &host, uint32_t ms, uint32_t us)
{
    host.setTime(ms, us);
    transport.loop(host, ms, us);
}

static void beginAt(ELRSCrsfTransport &transport, FakeHost &host, const ELRSCrsfTransportConfig &config, uint32_t ms, uint32_t us)
{
    host.setTime(ms, us);
    transport.begin(host, config, ms, us);
}

static void test_tx_deadline_advances_past_real_io_completion()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.propControls = true;
    config.haveButtonPack = false;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    host.costedIo = true;
    host.sampleCostUs = 2810;
    loopAt(core, host, 5, 5000);
    TEST_ASSERT_EQUAL_UINT32(7810, host.sampleCompletions.back());
    TEST_ASSERT_EQUAL_UINT32(7850, host.txStarts[0]);
    TEST_ASSERT_EQUAL_UINT32(8500, host.txStops[0]);
    TEST_ASSERT_EQUAL_UINT32(8540, host.oeOffTimes.back());
    loopAt(core, host, host.fakeMillis, host.fakeMicros);
    if(host.txStarts.size() > 1) printf("HP-1 baseline: TX interval=%luus OE off=%luus\n",
        (unsigned long)(host.txStarts[1] - host.txStarts[0]),
        (unsigned long)(host.oeOnTimes.back() - host.oeOffTimes[host.oeOffTimes.size() - 2]));
    TEST_ASSERT_EQUAL_UINT32(1, host.writes.size());
    host.sampleCostUs = 0;
    for(uint32_t us = host.fakeMicros; us <= 16000; us += 10) loopAt(core, host, us / 1000, us);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(4000, host.oeOnTimes[1] - host.oeOnTimes[0]);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3270, host.oeOnTimes[1] - host.oeOffTimes[1]);
    printf("HP-1 repaired: TX interval=%luus OE off=%luus\n",
        (unsigned long)(host.txStarts[1] - host.txStarts[0]),
        (unsigned long)(host.oeOnTimes[1] - host.oeOffTimes[1]));
}

static void test_late_tx_preserves_receive_opportunity()
{
    const uint16_t rates[] = {50, 100, 150, 250, 500};
    for(uint16_t rate : rates) {
        for(uint32_t frameLen : {6U, 26U, 64U}) {
            for(uint32_t delay : {201U, 1000U, 1990U, 0U, UINT32_MAX}) {
                FakeHost host;
                ELRSCrsfTransport transport;
                ELRSCrsfTransportConfig config;
                config.packetRateHz = rate;
                config.baudRate = elrsCrsfRecommendedBaudRate(rate);
                transport.begin(host, config, 0, 0);
                if(frameLen != 26) {
                    const std::vector<uint8_t> service = makeFrame(0x28, std::vector<uint8_t>(frameLen - 4, 0));
                    TEST_ASSERT_TRUE(transport.queueServiceFrame(service.data(), service.size()));
                }
                host.costedIo = true;
                const uint32_t period = 1000000U / rate;
                const uint32_t wireUs = (frameLen * 10000000U + config.baudRate - 1) / config.baudRate;
                // Completion falls just BEFORE or AFTER the next deadline.
                uint32_t start = delay == 0 ? period - wireUs - 230 - 10 :
                    (delay == UINT32_MAX ? period - wireUs - 230 + 990 : delay);
                transportAt(transport, host, start / 1000, start);
                const uint32_t off = host.oeOffTimes.back();
                const uint32_t on = host.oeOnTimes.back();
                for(uint32_t us = host.fakeMicros; host.txStarts.size() < 2; us += 10)
                    transportAt(transport, host, us / 1000, us);
                TEST_ASSERT_GREATER_OR_EQUAL_UINT32(period, host.oeOnTimes.back() - on);
                TEST_ASSERT_GREATER_OR_EQUAL_UINT32(period - 40 - wireUs - 40, host.oeOnTimes.back() - off);
            }
        }
    }
}

static void test_bounded_polling_jitter_keeps_healthy_tx_cadence()
{
    for(uint16_t rate : {50, 100, 150, 250, 500}) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSCrsfTransportConfig config;
        config.packetRateHz = rate;
        config.baudRate = elrsCrsfRecommendedBaudRate(rate);
        transport.begin(host, config, 0, 0);
        host.costedIo = true;
        for(uint32_t slot = 0; slot < 31; slot++) {
            const uint32_t deadline = (uint32_t)((uint64_t)slot * 1000000 / rate);
            const uint32_t jitter = (slot % 3) * 90; // Independently bounded at 180us.
            transportAt(transport, host, (deadline + jitter) / 1000, deadline + jitter);
            TEST_ASSERT_EQUAL_UINT32(slot + 1, host.txStarts.size());
            TEST_ASSERT_EQUAL_UINT32(deadline + jitter + 40, host.txStarts.back());
        }
    }
}

static void test_full_logic_mixes_keep_costed_500hz_io_cadence()
{
    std::vector<uint32_t> baselineTx, baselineSamples;
    for(bool enabled : {false, true}) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.transport.packetRateHz = 500;
        config.transport.baudRate = 921600;
        if(enabled) enableAllLogicAndMixes(config);
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
        host.costedIo = true;
        host.sampleCostUs = 80;
        const auto reply = makeFrame(0x28, {1, 2});
        const int initialScanCount = host.localScanCount;
        for(uint32_t slot = 0; slot < 50; slot++) {
            const uint32_t deadline = slot * 2000;
            const uint32_t jitter = (slot % 3) * 60; // ADC + polling delay stays within the existing 200us allowance.
            if(slot == 4) host.queueFrame(reply);
            host.stop = slot >= 25;
            loopAt(core, host, (deadline + jitter) / 1000, deadline + jitter);
            TEST_ASSERT_EQUAL_UINT32(slot + 1, host.txStarts.size());
            TEST_ASSERT_GREATER_OR_EQUAL_UINT32(deadline + 40, host.txStarts.back());
            TEST_ASSERT_LESS_OR_EQUAL_UINT32(deadline + 120 + 80 + 40, host.txStarts.back());
            if(slot) {
                TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1800, host.txStarts[slot] - host.txStarts[slot - 1]);
                TEST_ASSERT_LESS_OR_EQUAL_UINT32(2200, host.txStarts[slot] - host.txStarts[slot - 1]);
                TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1300, host.oeOnTimes.back() - host.oeOffTimes[host.oeOffTimes.size() - 2]);
            }
            for(uint8_t ch = 8; ch < 16; ch++) TEST_ASSERT_EQUAL_UINT16(enabled && !host.stop ? 1811 : 172, core.channelAt(ch));
            TEST_ASSERT_FALSE(host.driverEnabled);
        }
        TEST_ASSERT_EQUAL_UINT32(reply.size(), host.serialReadCount);
        TEST_ASSERT_EQUAL_UINT32(initialScanCount + 50, host.localScanCount);
        TEST_ASSERT_TRUE(statusOf(core).replyActive);
        TEST_ASSERT_TRUE(statusOf(core).lastRawFrameCrcValid);
        if(!enabled) { baselineTx = host.txStarts; baselineSamples = host.sampleCompletions; }
        else {
            TEST_ASSERT_EQUAL_UINT32(baselineSamples.size(), host.sampleCompletions.size());
            TEST_ASSERT_EQUAL_UINT32_ARRAY(baselineTx.data(), host.txStarts.data(), baselineTx.size());
            TEST_ASSERT_EQUAL_UINT32_ARRAY(baselineSamples.data(), host.sampleCompletions.data(), baselineSamples.size());
        }
    }
}

static void test_tx_pacing_retains_fractional_periods_and_rollover()
{
    for(uint16_t rate : {50, 100, 150, 250, 500}) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSCrsfTransportConfig config;
        config.packetRateHz = rate;
        config.baudRate = elrsCrsfRecommendedBaudRate(rate);
        const uint32_t start = UINT32_MAX - 20000;
        host.setTime(4000000, start); // millis is deliberately in another rollover domain.
        transport.begin(host, config, host.fakeMillis, start);
        host.costedIo = true;
        for(uint32_t slot = 0; slot <= 30; slot++) {
            const uint32_t elapsed = (uint32_t)((uint64_t)slot * 1000000 / rate);
            transportAt(transport, host, 4000000 + elapsed / 1000, start + elapsed);
            TEST_ASSERT_EQUAL_UINT32(slot + 1, host.txStarts.size());
            TEST_ASSERT_EQUAL_UINT32(start + elapsed + 40, host.txStarts.back());
        }
        const uint32_t paused = start + 1000000;
        transportAt(transport, host, 4001000, paused);
        const size_t count = host.txStarts.size();
        transportAt(transport, host, host.fakeMillis, host.fakeMicros);
        TEST_ASSERT_EQUAL_UINT32(count, host.txStarts.size());
        const uint32_t period = (1000000 + rate - 1) / rate;
        transportAt(transport, host, 4001000 + period / 1000, paused + period);
        TEST_ASSERT_EQUAL_UINT32(count + 1, host.txStarts.size());
    }
}

static void test_costed_service_slots_keep_rc_and_real_reply_deadlines()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 500;
    config.baudRate = 921600;
    transport.begin(host, config, 0, 0);
    host.costedIo = true;
    host.extraFlushUs = 1500; // Real completion crosses a millisecond boundary.
    const std::vector<uint8_t> ping = makeFrame(0x28, {0xEE, 0xEA});
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    transportAt(transport, host, UINT32_MAX - 249, 0);
    const uint32_t releasedMs = host.fakeMillis;
    TEST_ASSERT_EQUAL_UINT32(releasedMs, transport.status().lastTxAt);
    host.extraFlushUs = 0;
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    for(uint32_t us = 2000; us < 100000; us += 2000)
        transportAt(transport, host, (uint32_t)(releasedMs + us / 1000), us);
    TEST_ASSERT_GREATER_THAN_INT(40, countWrittenFrameType(host, 0x16));
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    transportAt(transport, host, releasedMs + 249, 249000);
    TEST_ASSERT_EQUAL_UINT32(0, transport.status().lastReplyTimeoutAt);
    // A later service slot refreshes the transaction deadline; RC never pauses for it.
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x28));
}

static void test_pending_axes_keep_filter_and_rc_slots()
{
    for(bool enabled : {false, true}) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.propControls = true;
        config.transport.packetRateHz = 500;
        if(enabled) enableAllLogicAndMixes(config);
        host.axes[0] = 1800;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        host.axesPending = true;
        int16_t axes[4];
        for(uint32_t ms = 2; ms <= 100; ms += 2) {
            loopAt(core, host, ms, ms * 1000);
            TEST_ASSERT_TRUE(core.readFilteredAxes(axes));
            TEST_ASSERT_EQUAL_INT16(1800, axes[0]);
            for(uint8_t ch = 8; ch < 16; ch++) TEST_ASSERT_EQUAL_UINT16(enabled ? 1811 : 172, core.channelAt(ch));
            TEST_ASSERT_FALSE(statusOf(core).faultFlags & (ELRS_FAULT_ADC_MISSING | ELRS_FAULT_ADC_STALE));
        }
        TEST_ASSERT_EQUAL_UINT32(50, host.txStarts.size());
        loopAt(core, host, 101, 101000);
        TEST_ASSERT_FALSE(core.readFilteredAxes(axes));
        TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    }
}

static void test_new_identical_samples_and_separate_input_rollover()
{
    for(uint32_t origin : {0U, UINT32_MAX - 50}) {
        FakeHost host;
        ELRSCrsfCore core;
        TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), origin, UINT32_MAX - 1000));
        for(uint32_t elapsed = 20; elapsed <= 300; elapsed += 20) {
            loopAt(core, host, origin + elapsed, (uint32_t)(UINT32_MAX - 1000 + elapsed * 1000));
            TEST_ASSERT_FALSE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);
        }
        host.axesPending = true;
        loopAt(core, host, origin + 400, 1000);
        int16_t axes[4]; TEST_ASSERT_TRUE(core.readFilteredAxes(axes));
        loopAt(core, host, origin + 401, 2000);
        TEST_ASSERT_FALSE(core.readFilteredAxes(axes));
        TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);
    }
}

static void test_rc_frame_packing_and_driver_enable()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    static const uint8_t expectedFrame[26] = {
        0xC8, 0x18, 0x16, 0x13, 0x07, 0x1F, 0x2B, 0x26, 0x3E, 0x71, 0x56, 0x4C, 0x9C,
        0x15, 0xAC, 0x98, 0x38, 0x2B, 0x26, 0xCE, 0x0A, 0x56, 0x4C, 0x7C, 0xE2, 0xB8
    };

    host.axes[AXIS_AILERON] = 2047;
    host.axes[AXIS_ELEVATOR] = 1024;
    host.axes[AXIS_THROTTLE] = 1024;
    host.axes[AXIS_RUDDER] = 2047;
    host.stop = true;
    host.buttonA = true;
    host.packStates = 0b11001010;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    host.axes[AXIS_THROTTLE] = 0;
    loopAtMs(core, host, 10, 0);

    TEST_ASSERT_EQUAL_UINT32(400000, host.bauds[0]);
    TEST_ASSERT_FALSE(host.inversions[0]);
    TEST_ASSERT_EQUAL_INT(1, host.stopSerialCount);
    TEST_ASSERT_EQUAL_INT(1, host.discardSerialCount);
    TEST_ASSERT_EQUAL_INT(1, host.flushCount);
    TEST_ASSERT_EQUAL_INT(1, (int)host.writes.size());
    TEST_ASSERT_TRUE(host.driverStatesDuringWrite[0]);
    TEST_ASSERT_FALSE(host.driverEnabled);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(2, (int)host.driverTransitions.size());
    TEST_ASSERT_TRUE(host.driverTransitions[host.driverTransitions.size() - 2]);
    TEST_ASSERT_FALSE(host.driverTransitions[host.driverTransitions.size() - 1]);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedFrame, host.writes[0].data(), 26);
}

static void test_transport_inversion_setting_is_passed_to_hal()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.invertLine = true;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    TEST_ASSERT_EQUAL_UINT32(400000, host.bauds[0]);
    TEST_ASSERT_TRUE(host.inversions[0]);
    TEST_ASSERT_TRUE(statusOf(core).invertLine);
}

static void test_transport_debug_suppresses_raw_frame_dumps_by_default()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.debugEnabled = true;
    config.transport.rawFrameDebugEnabled = false;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    loopAtMs(core, host, 10, 0);

    TEST_ASSERT_TRUE(logsContain(host, "ELRS/CRSF transport: UART"));
    TEST_ASSERT_FALSE(logsContain(host, "ELRS/CRSF TX len="));
    TEST_ASSERT_FALSE(logsContain(host, "ELRS/CRSF RX len="));
    TEST_ASSERT_TRUE(statusOf(core).debugEnabled);
    TEST_ASSERT_FALSE(statusOf(core).rawFrameDebugEnabled);
}

static void test_transport_raw_frame_dump_requires_explicit_opt_in()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.debugEnabled = true;
    config.transport.rawFrameDebugEnabled = true;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    host.queueFrame(makeDeviceInfoFrame("RM Ranger Micro", 33));
    loopAt(core, host, 100, 100000);

#ifdef REMOTE_CRSF_NO_RAW_DUMPS
    TEST_ASSERT_FALSE(logsContain(host, "ELRS/CRSF RX len=36"));
    TEST_ASSERT_FALSE(statusOf(core).rawFrameDebugEnabled);
#else
    TEST_ASSERT_TRUE(logsContain(host, "ELRS/CRSF RX len=36"));
    TEST_ASSERT_TRUE(statusOf(core).rawFrameDebugEnabled);
#endif
    TEST_ASSERT_EQUAL_HEX8(0x29, statusOf(core).lastRawFrameType);
    TEST_ASSERT_EQUAL_UINT8(36, statusOf(core).lastRawFrameLength);
}

static void test_transport_raw_frame_dump_logs_non_rc_replies_only()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.debugEnabled = true;
    config.transport.rawFrameDebugEnabled = true;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);

    host.queueFrame(makeDeviceInfoFrame("RM Ranger Micro", 33));
    loopAt(core, host, 100, 100000);

#ifdef REMOTE_CRSF_NO_RAW_DUMPS
    TEST_ASSERT_FALSE(logsContain(host, "ELRS/CRSF RX len=36"));
#else
    TEST_ASSERT_TRUE(logsContain(host, "ELRS/CRSF RX len=36"));
#endif
    TEST_ASSERT_FALSE(logsContain(host, "ELRS/CRSF TX len="));
}

static void test_ads1015_single_ended_config_uses_4v096_range()
{
    TEST_ASSERT_EQUAL_HEX8(0xC3, elrsAds1015SingleEndedConfigHighByte(0));
    TEST_ASSERT_EQUAL_HEX8(0xD3, elrsAds1015SingleEndedConfigHighByte(1));
    TEST_ASSERT_EQUAL_HEX8(0xE3, elrsAds1015SingleEndedConfigHighByte(2));
    TEST_ASSERT_EQUAL_HEX8(0xF3, elrsAds1015SingleEndedConfigHighByte(3));
}

static void test_adc_debug_log_only_emits_on_axis_change()
{
    int16_t previous[ELRS_GIMBAL_AXIS_COUNT] = { 357, 334, 341, 2047 };
    int16_t same[ELRS_GIMBAL_AXIS_COUNT] = { 357, 334, 341, 2047 };
    int16_t smallJitter[ELRS_GIMBAL_AXIS_COUNT] = { 357, 334, 356, 2047 };
    int16_t changed[ELRS_GIMBAL_AXIS_COUNT] = { 357, 334, 362, 2047 };

    TEST_ASSERT_FALSE(elrsAxesChanged(same, previous, ELRS_GIMBAL_AXIS_COUNT));
    TEST_ASSERT_FALSE(elrsAxesChanged(smallJitter, previous, ELRS_GIMBAL_AXIS_COUNT, 20));
    TEST_ASSERT_TRUE(elrsAxesChanged(changed, previous, ELRS_GIMBAL_AXIS_COUNT, 20));
}

static void test_light_iir_filter_moves_quarter_step_toward_sample()
{
    TEST_ASSERT_EQUAL_INT16(1100, elrsIirFilterStep(1000, 1400, 2));
    TEST_ASSERT_EQUAL_INT16(1300, elrsIirFilterStep(1400, 1000, 2));
}

static void test_light_iir_filter_converges_on_small_stable_changes()
{
    for(int16_t sample : {997, 999, 1000, 1001, 1003}) {
        int16_t filtered = 1000;
        for(int i = 0; i < 5; i++) filtered = elrsIirFilterStep(filtered, sample, 2);
        TEST_ASSERT_EQUAL_INT16(sample, filtered);
    }
}

static void test_one_euro_filter_suppresses_jitter_and_tracks_steps()
{
    float adaptiveNoise = 0.0f, quarterNoise = 0.0f;
    ELRSOneEuroFilter filter;
    int16_t quarter = 1000;
    uint32_t at = 0;
    for(int i = 0; i < 200; i++) {
        const int16_t sample = (i & 1) ? 1004 : 996;
        at += 4000;
        const int16_t adaptive = filter.update(sample, at);
        if(i > 20) {
            adaptiveNoise += (adaptive - 1000) * (adaptive - 1000);
            quarterNoise += (quarter - 1000) * (quarter - 1000);
        }
        quarter = elrsIirFilterStep(quarter, sample, 2);
    }
    TEST_ASSERT_TRUE(adaptiveNoise < quarterNoise * 0.5f);
    const float adaptiveRms = sqrtf(adaptiveNoise / 179.0f);
    const float quarterRms = sqrtf(quarterNoise / 179.0f);
    TEST_ASSERT_TRUE(adaptiveRms < 0.35f);
    TEST_ASSERT_TRUE(quarterRms > 0.65f);

    filter.reset();
    for(int i = 0; i <= 100; i++)
        quarter = filter.update((int16_t)(1000 + i), (uint32_t)(200000 + i * 20000));
    TEST_ASSERT_TRUE(quarter >= 1090);
    TEST_ASSERT_TRUE(quarter <= 1100);

    for(uint32_t intervalUs : {2000U, 4000U, 20000U}) {
        filter.reset();
        TEST_ASSERT_EQUAL_INT16(1000, filter.update(1000, 100000));
        const int16_t adaptiveStep = filter.update(1400, 100000 + intervalUs);
        TEST_ASSERT_TRUE(adaptiveStep > 1100);
        if(intervalUs == 2000U) TEST_ASSERT_INT16_WITHIN(5, 1156, adaptiveStep);
        if(intervalUs == 4000U) TEST_ASSERT_INT16_WITHIN(5, 1223, adaptiveStep);
        if(intervalUs == 20000U) TEST_ASSERT_INT16_WITHIN(5, 1341, adaptiveStep);
    }
    filter.reset();
    filter.update(1000, UINT32_MAX - 1000U);
    TEST_ASSERT_TRUE(filter.update(1400, 3000U) > 1100);
    const int16_t before = filter.update(1500, 3000U);
    TEST_ASSERT_EQUAL_INT16(before, filter.update(0, 3000U));
    TEST_ASSERT_EQUAL_INT16(0, filter.update(0, 103001U));
}

static void test_output_limits_scale_each_side_of_neutral()
{
    const ELRSOutputLimits limits = {1200, 1800};
    const int16_t inputs[] = {1000, 1250, 1500, 1750, 2000};
    const int16_t expected[] = {1200, 1350, 1500, 1650, 1800};
    for(int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_INT16(expected[i], elrsApplyOutputLimits(limits, inputs[i]));
    }
    const ELRSOutputLimits asymmetric = {1100, 1800};
    TEST_ASSERT_EQUAL_INT16(1300, elrsApplyOutputLimits(asymmetric, 1250));
    TEST_ASSERT_EQUAL_INT16(1650, elrsApplyOutputLimits(asymmetric, 1750));
    const ELRSOutputLimits defaults = elrsDefaultOutputLimits();
    for(int16_t us = 1000; us <= 2000; us++) {
        TEST_ASSERT_EQUAL_INT16(us, elrsApplyOutputLimits(defaults, us));
    }
}

static void test_output_limits_validate_and_clamp()
{
    const ELRSOutputLimits limits = {1200, 1800};
    TEST_ASSERT_TRUE(elrsIsValidOutputLimits(limits));
    TEST_ASSERT_EQUAL_INT16(1200, elrsApplyOutputLimits(limits, -32768));
    TEST_ASSERT_EQUAL_INT16(1800, elrsApplyOutputLimits(limits, 32767));
    const ELRSOutputLimits neutral = {1500, 1500};
    TEST_ASSERT_TRUE(elrsIsValidOutputLimits(neutral));
    TEST_ASSERT_EQUAL_INT16(1500, elrsApplyOutputLimits(neutral, 1000));
    TEST_ASSERT_EQUAL_INT16(1500, elrsApplyOutputLimits(neutral, 2000));
    const ELRSOutputLimits oneSided[] = {{1500, 1800}, {1200, 1500}};
    for(const auto &value : oneSided) TEST_ASSERT_TRUE(elrsIsValidOutputLimits(value));
    const ELRSOutputLimits invalid[] = {{999, 2000}, {1000, 2001}, {1501, 1800}, {1200, 1499}, {0, 0}, {65535, 65535}};
    for(const auto &value : invalid) {
        TEST_ASSERT_FALSE(elrsIsValidOutputLimits(value));
        const ELRSOutputLimits sanitized = elrsSanitizeOutputLimits(value);
        TEST_ASSERT_EQUAL_UINT16(1000, sanitized.minimumUs);
        TEST_ASSERT_EQUAL_UINT16(2000, sanitized.maximumUs);
    }
}

static void test_output_limits_follow_axes_through_reverse_and_routing()
{
    const ELRSOutputLimits limits[] = {{1100,1700}, {1200,1800}, {1300,1900}, {1400,1600}};
    const uint16_t lowTicks[] = {336, 500, 664, 828};
    const uint16_t highTicks[] = {1319, 1483, 1647, 1155};
    const uint8_t channels[] = {4, 3, 1, 2};
    for(int descending = 0; descending < 2; descending++) {
        for(int reverse = 0; reverse < 2; reverse++) {
            FakeHost host;
            ELRSCrsfCore core;
            ELRSCrsfCoreConfig config = defaultConfig();
            config.inputRouting = {4, 3, 2, 1};
            config.throttleIdleDeadband = 0;
            for(int axis = 0; axis < 4; axis++) {
                config.outputLimits[axis] = limits[axis];
                config.axisProfiles[axis] = elrsDefaultInputAxisProfile();
                config.axisProfiles[axis].minimum = descending ? 1800 : 300;
                config.axisProfiles[axis].center = 900;
                config.axisProfiles[axis].maximum = descending ? 300 : 1800;
                config.axisProfiles[axis].reverse = reverse;
                host.axes[axis] = 900;
            }
            TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
            for(int point = 0; point < 3; point++) {
                uint16_t expectedChannels[16];
                for(int i = 0; i < 16; i++) expectedChannels[i] = 172;
                for(int axis = 0; axis < 4; axis++) {
                    const auto &profile = config.axisProfiles[axis];
                    host.axes[axis] = point == 0 ? profile.minimum : point == 1 ? profile.center : profile.maximum;
                    expectedChannels[channels[axis] - 1] = point == 1 ? 992 : (point == reverse * 2 ? lowTicks[axis] : highTicks[axis]);
                }
                host.writes.clear();
                loopAtMs(core, host, 20 * (point + 1), 0);
                for(int axis = 0; axis < 4; axis++) {
                    TEST_ASSERT_EQUAL_UINT16(expectedChannels[channels[axis] - 1], core.channelAt(channels[axis] - 1));
                }
                uint8_t expectedFrame[26];
                ELRSCrsfCore::packRcChannelsFrame(expectedChannels, expectedFrame, sizeof(expectedFrame));
                TEST_ASSERT_FALSE(host.writes.empty());
                TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedFrame, host.writes[0].data(), 26);
            }
        }
    }
}

// Missing centered shaping, shaping before deadband/reversal, or shaping throttle
// twice would break these literal outputs through the existing public APIs.
static void test_gimbal_curve_values_and_bounds()
{
    const int16_t inputs[] = {1000, 1250, 1500, 1750, 2000};
    const uint8_t strengths[] = {0, 40, 100};
    const int16_t centeredValues[][5] = {{1000, 1250, 1500, 1750, 2000}, {1000, 1325, 1500, 1675, 2000}, {1000, 1437, 1500, 1563, 2000}};
    const int16_t throttleValues[][5] = {{1000, 1250, 1500, 1750, 2000}, {1000, 1156, 1350, 1619, 2000}, {1000, 1016, 1125, 1422, 2000}};
    for(int row = 0; row < 3; row++) {
        for(int i = 0; i < 5; i++) {
            TEST_ASSERT_EQUAL_INT16(centeredValues[row][i], elrsInputModelApplyExpo(inputs[i], strengths[row], true));
            TEST_ASSERT_EQUAL_INT16(throttleValues[row][i], elrsInputModelApplyExpo(inputs[i], strengths[row], false));
        }
    }
    for(int strength = 0; strength <= 100; strength++) {
        for(bool centered : {false, true}) {
            int16_t previous = 1000;
            TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelApplyExpo(500, strength, centered));
            TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelApplyExpo(2500, strength, centered));
            TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelApplyExpo(1000, strength, centered));
            TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelApplyExpo(2000, strength, centered));
            for(int16_t input = 1000; input <= 2000; input++) {
                int16_t output = elrsInputModelApplyExpo(input, strength, centered);
                TEST_ASSERT_TRUE(output >= 1000 && output <= 2000);
                TEST_ASSERT_TRUE(output >= previous);
                if(!strength) TEST_ASSERT_EQUAL_INT16(input, output);
                if(centered) {
                    TEST_ASSERT_EQUAL_INT16(3000 - output, elrsInputModelApplyExpo(3000 - input, strength, true));
                    TEST_ASSERT_TRUE(input <= 1500 ? (output >= input && output <= 1500) : (output <= input && output >= 1500));
                } else {
                    TEST_ASSERT_TRUE(output <= input);
                }
                previous = output;
            }
        }
    }
    for(uint8_t strength : {101, 255}) {
        for(bool centered : {false, true}) {
            TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelApplyExpo(500, strength, centered));
            TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelApplyExpo(2500, strength, centered));
            for(int16_t input = 1000; input <= 2000; input++) TEST_ASSERT_EQUAL_INT16(input, elrsInputModelApplyExpo(input, strength, centered));
        }
    }
}

static void test_gimbal_curve_matches_original_integer_rounding()
{
    for(bool centered : {false, true}) {
        for(int strength = 0; strength <= 255; strength++) {
            for(int input = 1000; input <= 2000; input++) {
                const int16_t origin = centered ? 1500 : 1000;
                const int64_t span = centered ? 500 : 1000;
                int64_t magnitude = (int64_t)input - origin;
                const bool negative = magnitude < 0;
                if(negative) magnitude = -magnitude;
                const int64_t denominator = 100 * span * span;
                const int64_t numerator = (100 - strength) * magnitude * span * span +
                                          strength * magnitude * magnitude * magnitude;
                const int16_t shaped = (int16_t)((numerator + denominator / 2) / denominator);
                const int16_t expected = !strength || strength > 100 ? input :
                    origin + (negative ? -shaped : shaped);
                TEST_ASSERT_EQUAL_INT16(expected, elrsInputModelApplyExpo(input, strength, centered));
            }
            for(int16_t input : {-32768, 999, 2001, 32767}) {
                TEST_ASSERT_EQUAL_INT16(input < 1000 ? 1000 : 2000,
                                       elrsInputModelApplyExpo(input, strength, centered));
            }
        }
    }
}

static void test_throttle_curves_preserve_idle_center_and_endpoints()
{
    for(uint8_t strength : {40, 100}) {
        for(int narrow = 0; narrow <= 2; narrow++) {
            for(int descending = 0; descending <= 1; descending++) {
                for(int reverse = 0; reverse <= 1; reverse++) {
                    for(uint16_t band : {0, 5, 32}) {
                        int16_t lo = narrow ? 1000 : 300;
                        int16_t mid = narrow == 2 ? 1001 : (narrow ? 1010 : 900);
                        int16_t hi = narrow == 2 ? 1002 : (narrow ? 1020 : 1500);
                        ELRSInputAxisProfile profile = {descending ? hi : lo, mid, descending ? lo : hi, (uint16_t)reverse, 0, strength};
                        int idle = reverse ? profile.maximum : profile.minimum;
                        int full = reverse ? profile.minimum : profile.maximum;
                        int direction = full > idle ? 1 : -1;
                        TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, idle, band));
                        TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, full, band));
                        TEST_ASSERT_EQUAL_INT16(strength == 40 ? 1350 : 1125, elrsInputModelThrottleToUs(profile, mid, band));
                        FakeHost host;
                        ELRSCrsfCore core;
                        ELRSCrsfCoreConfig config = defaultConfig();
                        config.axisProfiles[AXIS_THROTTLE] = profile;
                        config.throttleIdleDeadband = band;
                        host.axes[AXIS_THROTTLE] = mid;
                        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
                        TEST_ASSERT_EQUAL_UINT16(strength == 40 ? 746 : 377, core.channelAt(2));
                        host.axes[AXIS_THROTTLE] = full;
                        loopAtMs(core, host, 20, 0);
                        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(2));
                        host.axes[AXIS_THROTTLE] = idle;
                        loopAtMs(core, host, 40, 0);
                        TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
                        if(band) {
                            int span = direction * (mid - idle);
                            int amount = band < span ? band : span - 1;
                            host.axes[AXIS_THROTTLE] = idle + direction * amount;
                            loopAtMs(core, host, 60, 0);
                            TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
                        }
                        if(!narrow && !band) {
                            TEST_ASSERT_EQUAL_INT16(strength == 40 ? 1156 : 1016, elrsInputModelThrottleToUs(profile, idle + direction * 300, 0));
                            TEST_ASSERT_EQUAL_INT16(strength == 40 ? 1619 : 1422, elrsInputModelThrottleToUs(profile, mid + direction * 300, 0));
                        }
                        // Center deadband is resolved before the idle curve, even
                        // when a large band leaves only one count at an endpoint.
                        profile.deadband = narrow == 2 ? 0 : (narrow ? 9 : 20);
                        TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, idle, band));
                        TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, full, band));
                        TEST_ASSERT_EQUAL_INT16(strength == 40 ? 1350 : 1125, elrsInputModelThrottleToUs(profile, mid, band));
                    }
                }
            }
        }
    }
}

static void test_output_limits_preserve_safe_neutral_and_idle()
{
    for(int scenario = 0; scenario < 3; scenario++) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.inputRouting = {4, 3, 2, 1};
        for(auto &limits : config.outputLimits) limits = {1200, 1800};
        for(auto &profile : config.axisProfiles) profile.expo = 100;
        host.axes[AXIS_THROTTLE] = 1024;
        host.axesAvailable = scenario != 0;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        if(scenario) {
            host.axes[AXIS_THROTTLE] = 0;
            loopAtMs(core, host, 20, 0);
            TEST_ASSERT_EQUAL_UINT16(500, core.channelAt(1));
            if(scenario == 1) host.axesAvailable = false;
            else core.startSelfTest(0);
            loopAtMs(core, host, 150, 0);
        }
        for(int channel = 0; channel < 4; channel++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
    }
}

static void test_output_limits_runtime_invalid_pairs_use_defaults()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.outputLimits[0] = {1600, 1700};
    host.axes[0] = 0;
    beginAt(core, host, config, 0);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(0));
    host.axes[0] = 2047;
    loopAtMs(core, host, 20, 0);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(0));
}

static void test_gimbal_curves_keep_direct_safe_outputs_and_reseed_on_recovery()
{
    for(uint8_t strength : {40, 100}) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.adcHysteresis = 32;
        config.throttleIdleDeadband = 5;
        for(int axis = 0; axis < 4; axis++) config.axisProfiles[axis] = {300, 900, 1500, 0, 0, strength};
        host.axesAvailable = false;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_MISSING);
        for(int channel : {0, 1, 3}) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
        host.axesAvailable = true;
        for(int axis = 0; axis < 4; axis++) host.axes[axis] = 900;
        loopAtMs(core, host, 20, 0);
        TEST_ASSERT_FALSE(statusOf(core).faultFlags & (ELRS_FAULT_ADC_MISSING | ELRS_FAULT_ADC_STALE));
        TEST_ASSERT_EQUAL_UINT16(strength == 40 ? 746 : 377, core.channelAt(2));
        // Return to idle must bypass even a 32-count hold. At strength 100,
        // nearest-us rounding extends idle beyond the raw five-count band.
        host.axes[AXIS_THROTTLE] = strength == 40 ? 330 : 400;
        loopAtMs(core, host, 40, 0);
        TEST_ASSERT_TRUE(core.channelAt(2) > 172);
        host.axes[AXIS_THROTTLE] = strength == 40 ? 305 : 380;
        loopAtMs(core, host, 60, 0);
        TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
        host.axes[AXIS_THROTTLE] = 600;
        loopAtMs(core, host, 80, 0);
        uint16_t beforeFailure = core.channelAt(2);
        host.axesAvailable = false;
        loopAtMs(core, host, 100, 0);
        // A failed sample clears the raw hold, and fresh recovery reseeds it.
        host.axesAvailable = true;
        host.axes[AXIS_THROTTLE] = 620;
        loopAtMs(core, host, 120, 0);
        TEST_ASSERT_TRUE(core.channelAt(2) > beforeFailure);
        host.axesAvailable = false;
        loopAtMs(core, host, 260, 0);
        TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);
        for(int channel : {0, 1, 3}) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
        host.axesAvailable = true;
        for(int axis = 0; axis < 4; axis++) host.axes[axis] = 900;
        loopAtMs(core, host, 280, 0);
        TEST_ASSERT_FALSE(statusOf(core).faultFlags & (ELRS_FAULT_ADC_MISSING | ELRS_FAULT_ADC_STALE));
        for(int channel : {0, 1, 3}) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
        TEST_ASSERT_EQUAL_UINT16(strength == 40 ? 746 : 377, core.channelAt(2));
        core.startSelfTest(280);
        loopAtMs(core, host, 290, 0);
        TEST_ASSERT_TRUE(statusOf(core).selfTestActive);
        for(int channel : {0, 1, 3}) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    }
}

static void test_gimbal_curves_preserve_neutral_direction_and_deadbands()
{
    for(uint8_t strength : {40, 100}) {
        for(int axis = AXIS_AILERON; axis <= AXIS_RUDDER; axis++) {
            for(int descending = 0; descending <= 1; descending++) {
                for(int reverse = 0; reverse <= 1; reverse++) {
                    ELRSInputAxisProfile profile = {300, 900, 1500, (uint16_t)reverse, 20, strength};
                    if(descending) { profile.minimum = 1500; profile.maximum = 300; }
                    int direction = descending ? -1 : 1;
                    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 900));
                    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 880));
                    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 920));
                    TEST_ASSERT_EQUAL_INT16(reverse ? 2000 : 1000, elrsInputModelAxisToUs(profile, profile.minimum));
                    TEST_ASSERT_EQUAL_INT16(reverse ? 1000 : 2000, elrsInputModelAxisToUs(profile, profile.maximum));
                    int16_t below = strength == 40 ? 1325 : 1437;
                    int16_t above = strength == 40 ? 1675 : 1563;
                    TEST_ASSERT_EQUAL_INT16(reverse ? above : below, elrsInputModelAxisToUs(profile, 900 - direction * 310));
                    TEST_ASSERT_EQUAL_INT16(reverse ? below : above, elrsInputModelAxisToUs(profile, 900 + direction * 310));
                    // Exercise each physical centered axis through the core, too.
                    FakeHost host;
                    ELRSCrsfCore core;
                    ELRSCrsfCoreConfig config = defaultConfig();
                    config.axisProfiles[axis] = profile;
                    host.axes[axis] = 900 - direction * 310;
                    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
                    uint8_t channel = axis == AXIS_RUDDER ? 3 : axis;
                    TEST_ASSERT_EQUAL_UINT16(reverse ? (strength == 40 ? 1278 : 1095) : (strength == 40 ? 705 : 888), core.channelAt(channel));
                }
            }
        }
    }
}

static void test_gimbal_curve_sanitization_preserves_profiles()
{
    for(uint8_t strength : {40, 100, 101, 255}) {
        ELRSInputAxisProfile profile = {1800, 1000, 300, 1, 20, strength};
        ELRSInputAxisProfile sanitized = elrsSanitizeInputAxisProfile(profile);
        TEST_ASSERT_EQUAL_INT16(1800, sanitized.minimum);
        TEST_ASSERT_EQUAL_INT16(1000, sanitized.center);
        TEST_ASSERT_EQUAL_INT16(300, sanitized.maximum);
        TEST_ASSERT_EQUAL_UINT16(1, sanitized.reverse);
        TEST_ASSERT_EQUAL_UINT16(20, sanitized.deadband);
        TEST_ASSERT_EQUAL_UINT8(strength <= 100 ? strength : 0, sanitized.expo);
        profile.minimum = profile.center;
        sanitized = elrsSanitizeInputAxisProfile(profile);
        TEST_ASSERT_EQUAL_INT16(0, sanitized.minimum);
        TEST_ASSERT_EQUAL_INT16(1024, sanitized.center);
        TEST_ASSERT_EQUAL_INT16(2047, sanitized.maximum);
        TEST_ASSERT_EQUAL_UINT16(0, sanitized.reverse);
        TEST_ASSERT_EQUAL_UINT16(0, sanitized.deadband);
        TEST_ASSERT_EQUAL_UINT8(0, sanitized.expo);
        TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1000));
        TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelThrottleToUs(profile, 1000, 0));
        TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelThrottleToUs(profile, 1000, 32));
    }
}

static void test_gimbal_curves_are_independent_and_follow_channel_routing()
{
    const uint8_t strengths[] = {40, 0, 100, 40};
    const uint16_t expected[] = {705, 582, 888, 428};
    for(int permuted = 0; permuted <= 1; permuted++) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.throttleIdleDeadband = 0;
        const uint8_t channels[2][4] = {{0, 1, 3, 2}, {2, 3, 1, 0}};
        if(permuted) config.inputRouting = {3, 4, 1, 2};
        for(int axis = 0; axis < 4; axis++) {
            config.axisProfiles[axis] = {300, 900, 1500, 0, 0, strengths[axis]};
            host.axes[axis] = 600;
        }
        host.axes[AXIS_THROTTLE] = 900;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        host.axes[AXIS_THROTTLE] = 600; loopAtMs(core, host, 20, 0);
        for(int axis = 0; axis < 4; axis++) TEST_ASSERT_EQUAL_UINT16(expected[axis], core.channelAt(channels[permuted][axis]));
        // Changing Elevator cannot change the other three physical outputs.
        config.axisProfiles[AXIS_ELEVATOR].expo = 100;
        host.axes[AXIS_THROTTLE] = 900;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 20));
        host.axes[AXIS_THROTTLE] = 600; loopAtMs(core, host, 40, 0);
        TEST_ASSERT_EQUAL_UINT16(888, core.channelAt(channels[permuted][AXIS_ELEVATOR]));
        for(int axis : {AXIS_AILERON, AXIS_RUDDER, AXIS_THROTTLE}) TEST_ASSERT_EQUAL_UINT16(expected[axis], core.channelAt(channels[permuted][axis]));
        // Curves shape calibrated input before travel limits scale each physical axis.
        config.axisProfiles[AXIS_ELEVATOR].expo = strengths[AXIS_ELEVATOR];
        for(auto &limits : config.outputLimits) limits = {1200, 1800};
        host.axes[AXIS_THROTTLE] = 900;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 40));
        host.axes[AXIS_THROTTLE] = 600; loopAtMs(core, host, 60, 0);
        const uint16_t limited[] = {819, 746, 929, 654};
        for(int axis = 0; axis < 4; axis++) TEST_ASSERT_EQUAL_UINT16(limited[axis], core.channelAt(channels[permuted][axis]));
    }
}

static void test_input_model_center_maps_to_1500_us()
{
    const ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1024));
}

static void test_input_model_min_max_map_to_1000_and_2000_us()
{
    const ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 0));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 2047));
}

static void test_input_model_reverse_flips_output()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    profile.reverse = 1;

    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 0));
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 2047));
}

static void test_input_model_1500_us_maps_to_crsf_mid_ticks()
{
    TEST_ASSERT_EQUAL_UINT16(992, elrsInputUsToCrsfTicks(1500));
}

static void test_input_model_deadband_holds_output_at_1500_us_near_center()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    profile.deadband = 20;

    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1004));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1024));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1044));
}

static void test_input_model_deadband_only_affects_center_band()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();
    int16_t belowMid;
    int16_t aboveMid;

    profile.deadband = 20;

    belowMid = elrsInputModelAxisToUs(profile, 1003);
    aboveMid = elrsInputModelAxisToUs(profile, 1045);

    TEST_ASSERT_TRUE(belowMid < 1500);
    TEST_ASSERT_TRUE(aboveMid > 1500);
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 0));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 2047));
}

static void test_input_model_default_profile_matches_raw_adc_defaults()
{
    const ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    TEST_ASSERT_EQUAL_INT16(0, profile.minimum);
    TEST_ASSERT_EQUAL_INT16(1024, profile.center);
    TEST_ASSERT_EQUAL_INT16(2047, profile.maximum);
    TEST_ASSERT_EQUAL_UINT16(0, profile.reverse);
    TEST_ASSERT_EQUAL_UINT16(0, profile.deadband);
    TEST_ASSERT_EQUAL_UINT8(0, profile.expo);
}

static void test_input_model_raw_three_point_profile_maps_exact_endpoints_and_center()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    profile.minimum = 350;
    profile.center = 900;
    profile.maximum = 1500;

    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 350));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 900));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 1500));
}

static void test_input_model_descending_raw_profile_maps_exact_endpoints_and_center()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    profile.minimum = 1800;
    profile.center = 1000;
    profile.maximum = 300;

    TEST_ASSERT_TRUE(elrsIsValidInputAxisProfile(profile));
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 1800));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1000));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 300));
}

static void test_input_model_descending_raw_profile_can_be_reversed()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();

    profile.minimum = 1800;
    profile.center = 1000;
    profile.maximum = 300;
    profile.reverse = 1;

    TEST_ASSERT_TRUE(elrsIsValidInputAxisProfile(profile));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelAxisToUs(profile, 1800));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelAxisToUs(profile, 1000));
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelAxisToUs(profile, 300));
}

static void test_input_model_default_gimbal_routing_matches_current_banner_order()
{
    const ELRSGimbalRouting routing = elrsDefaultGimbalRouting();

    TEST_ASSERT_EQUAL_UINT8(0, ELRS_GIMBAL_INPUT_AILERON);
    TEST_ASSERT_EQUAL_UINT8(1, ELRS_GIMBAL_INPUT_ELEVATOR);
    TEST_ASSERT_EQUAL_UINT8(2, ELRS_GIMBAL_INPUT_RUDDER);
    TEST_ASSERT_EQUAL_UINT8(3, ELRS_GIMBAL_INPUT_THROTTLE);
    TEST_ASSERT_EQUAL_UINT8(1, routing.aileronChannel);
    TEST_ASSERT_EQUAL_UINT8(2, routing.elevatorChannel);
    TEST_ASSERT_EQUAL_UINT8(3, routing.throttleChannel);
    TEST_ASSERT_EQUAL_UINT8(4, routing.rudderChannel);
}

static void test_input_model_invalid_profile_normalizes_to_default()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();
    ELRSInputAxisProfile normalized;

    profile.minimum = -1024;
    profile.center = 0;
    profile.maximum = 1023;
    profile.reverse = 1;
    profile.deadband = 42;
    profile.expo = 7;

    normalized = elrsSanitizeInputAxisProfile(profile);

    TEST_ASSERT_EQUAL_INT16(0, normalized.minimum);
    TEST_ASSERT_EQUAL_INT16(1024, normalized.center);
    TEST_ASSERT_EQUAL_INT16(2047, normalized.maximum);
    TEST_ASSERT_EQUAL_UINT16(0, normalized.reverse);
    TEST_ASSERT_EQUAL_UINT16(0, normalized.deadband);
    TEST_ASSERT_EQUAL_UINT8(0, normalized.expo);
}

static void test_input_model_invalid_routing_normalizes_to_default()
{
    ELRSGimbalRouting routing = elrsDefaultGimbalRouting();
    ELRSGimbalRouting normalized;

    routing.aileronChannel = 255;
    routing.elevatorChannel = 17;

    normalized = elrsSanitizeGimbalRouting(routing);

    TEST_ASSERT_EQUAL_UINT8(1, normalized.aileronChannel);
    TEST_ASSERT_EQUAL_UINT8(2, normalized.elevatorChannel);
    TEST_ASSERT_EQUAL_UINT8(3, normalized.throttleChannel);
    TEST_ASSERT_EQUAL_UINT8(4, normalized.rudderChannel);
}

static void test_input_model_duplicate_routing_normalizes_to_default()
{
    ELRSGimbalRouting routing = elrsDefaultGimbalRouting();
    ELRSGimbalRouting normalized;

    routing.aileronChannel = 6;
    routing.elevatorChannel = 6;
    routing.throttleChannel = 7;
    routing.rudderChannel = 8;

    normalized = elrsSanitizeGimbalRouting(routing);

    TEST_ASSERT_EQUAL_UINT8(1, normalized.aileronChannel);
    TEST_ASSERT_EQUAL_UINT8(2, normalized.elevatorChannel);
    TEST_ASSERT_EQUAL_UINT8(3, normalized.throttleChannel);
    TEST_ASSERT_EQUAL_UINT8(4, normalized.rudderChannel);
}

static void test_echoed_tx_frame_is_ignored_as_reply()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    loopAtMs(core, host, 10, 0);

    TEST_ASSERT_EQUAL_INT(1, (int)host.writes.size());
    host.queueFrame(host.writes[0]);
    loopAtMs(core, host, 11, 0);

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_FALSE(status.replyActive);
    TEST_ASSERT_FALSE(status.synced);
    TEST_ASSERT_FALSE(status.everReplied);
    TEST_ASSERT_EQUAL_UINT32(0, status.lastReplyAt);
    TEST_ASSERT_EQUAL_UINT32(0, status.lastRxAt);
}

static void test_delayed_echoed_tx_frame_is_ignored_as_reply()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    loopAtMs(core, host, 10, 0);

    TEST_ASSERT_EQUAL_INT(1, (int)host.writes.size());
    host.queueFrame(host.writes[0]);
    loopAtMs(core, host, 16, 0);

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_FALSE(status.replyActive);
    TEST_ASSERT_FALSE(status.synced);
    TEST_ASSERT_FALSE(status.everReplied);
    TEST_ASSERT_EQUAL_UINT32(0, status.lastReplyAt);
    TEST_ASSERT_EQUAL_UINT32(0, status.lastRxAt);
}

static void test_rc_frames_do_not_arm_reply_timeouts()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.replyTimeoutMs = 20;
    config.transport.packetRateHz = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    loopAtMs(core, host, 10, 0);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);

    loopAtMs(core, host, 35, 0);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);
    TEST_ASSERT_EQUAL_INT(2, (int)host.writes.size());
}

static void test_service_frame_reply_timeout_is_reported()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.replyTimeoutMs = 20;
    config.transport.packetRateHz = 500;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));

    loopAt(core, host, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);

    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1002, 1002000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);

    loopAt(core, host, 1023, 1023000);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);
    loopAt(core, host, 1253, 1253000);
    TEST_ASSERT_EQUAL_UINT32(1253, statusOf(core).lastReplyTimeoutAt);
}

static void test_service_reply_without_telemetry_does_not_report_replies_lost()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.replyTimeoutMs = 20;
    config.transport.packetRateHz = 500;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));

    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1002, 1002000);

    host.queueFrame(makeDeviceInfoFrame("RM Ranger Micro", 33));
    loopAt(core, host, 1003, 1003000);

    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
    loopAt(core, host, 4005, 4005000);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
    TEST_ASSERT_FALSE(logsContain(host, "replies lost"));
}

static void test_unknown_frame_updates_raw_frame_status()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x28, std::vector<uint8_t>{ 0x01, 0x02 }));

    loopAtMs(core, host, 100, 0);

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_TRUE(status.replyActive);
    TEST_ASSERT_TRUE(status.synced);
    TEST_ASSERT_FALSE(status.telemetryActive);
    TEST_ASSERT_TRUE(status.everReplied);
    TEST_ASSERT_TRUE(status.everSynced);
    TEST_ASSERT_EQUAL_UINT8(0xC8, status.lastRawFrameSyncByte);
    TEST_ASSERT_EQUAL_UINT8(0x28, status.lastRawFrameType);
    TEST_ASSERT_EQUAL_UINT8(6, status.lastRawFrameLength);
    TEST_ASSERT_TRUE(status.lastRawFrameCrcValid);
    TEST_ASSERT_EQUAL_UINT32(100, status.lastReplyAt);
    TEST_ASSERT_EQUAL_UINT32(100, status.lastRxAt);
}

static void test_packet_rate_scheduler_50_100_150_250hz()
{
    FakeHost host50;
    FakeHost host100;
    FakeHost host150;
    FakeHost host250;
    FakeHost host500;
    ELRSCrsfCore core50;
    ELRSCrsfCore core100;
    ELRSCrsfCore core150;
    ELRSCrsfCore core250;
    ELRSCrsfCore core500;
    ELRSCrsfCoreConfig config50 = defaultConfig();
    ELRSCrsfCoreConfig config100 = defaultConfig();
    ELRSCrsfCoreConfig config150 = defaultConfig();
    ELRSCrsfCoreConfig config250 = defaultConfig();
    ELRSCrsfCoreConfig config500 = defaultConfig();

    config50.transport.packetRateHz = 50;
    config100.transport.packetRateHz = 100;
    config150.transport.packetRateHz = 150;
    config250.transport.packetRateHz = 250;
    config500.transport.packetRateHz = 500;
    enableAllLogicAndMixes(config500);

    TEST_ASSERT_TRUE(beginAt(core50, host50, config50, 0, 0));
    TEST_ASSERT_TRUE(beginAt(core100, host100, config100, 0, 0));
    TEST_ASSERT_TRUE(beginAt(core150, host150, config150, 0, 0));
    TEST_ASSERT_TRUE(beginAt(core250, host250, config250, 0, 0));
    TEST_ASSERT_TRUE(beginAt(core500, host500, config500, 0, 0));

    loopAt(core50, host50, 0, 0);
    loopAt(core100, host100, 0, 0);
    loopAt(core150, host150, 0, 0);
    loopAt(core250, host250, 0, 0);
    loopAt(core500, host500, 0, 0);

    TEST_ASSERT_EQUAL_INT(1, (int)host50.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host100.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host150.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host250.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host500.writes.size());
    for(uint8_t ch = 8; ch < 16; ch++) TEST_ASSERT_EQUAL_UINT16(1811, core500.channelAt(ch));

    loopAt(core50, host50, 19, 19999);
    loopAt(core100, host100, 9, 9999);
    loopAt(core150, host150, 6, 6665);
    loopAt(core250, host250, 3, 3999);
    loopAt(core500, host500, 1, 1999);

    TEST_ASSERT_EQUAL_INT(1, (int)host50.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host100.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host150.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host250.writes.size());
    TEST_ASSERT_EQUAL_INT(1, (int)host500.writes.size());
    for(uint8_t ch = 8; ch < 16; ch++) TEST_ASSERT_EQUAL_UINT16(1811, core500.channelAt(ch));

    loopAt(core50, host50, 20, 20000);
    loopAt(core100, host100, 10, 10000);
    loopAt(core150, host150, 6, 6666);
    loopAt(core250, host250, 4, 4000);
    loopAt(core500, host500, 2, 2000);

    TEST_ASSERT_EQUAL_INT(2, (int)host50.writes.size());
    TEST_ASSERT_EQUAL_INT(2, (int)host100.writes.size());
    TEST_ASSERT_EQUAL_INT(2, (int)host150.writes.size());
    TEST_ASSERT_EQUAL_INT(2, (int)host250.writes.size());
    TEST_ASSERT_EQUAL_INT(2, (int)host500.writes.size());

    loopAt(core150, host150, 13, 13332);
    TEST_ASSERT_EQUAL_INT(2, (int)host150.writes.size());
    loopAt(core150, host150, 13, 13333);
    TEST_ASSERT_EQUAL_INT(3, (int)host150.writes.size());
    loopAt(core150, host150, 19, 19999);
    TEST_ASSERT_EQUAL_INT(3, (int)host150.writes.size());
    loopAt(core150, host150, 20, 20000);
    TEST_ASSERT_EQUAL_INT(4, (int)host150.writes.size());

    TEST_ASSERT_EQUAL_UINT16(50, statusOf(core50).packetRateHz);
    TEST_ASSERT_EQUAL_UINT16(100, statusOf(core100).packetRateHz);
    TEST_ASSERT_EQUAL_UINT16(150, statusOf(core150).packetRateHz);
    TEST_ASSERT_EQUAL_UINT16(250, statusOf(core250).packetRateHz);
    TEST_ASSERT_EQUAL_UINT16(500, statusOf(core500).packetRateHz);
}

static void test_elrs_crsf_baud_matches_expresslrs_external_module_rate_requirements()
{
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(ELRS_PACKET_RATE_50HZ));
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(ELRS_PACKET_RATE_100HZ));
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(ELRS_PACKET_RATE_150HZ));
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(ELRS_PACKET_RATE_250HZ));
    TEST_ASSERT_EQUAL_UINT32(921600UL, elrsCrsfRecommendedBaudRate(ELRS_PACKET_RATE_500HZ));
}

static void test_invalid_packet_rate_uses_default_baud()
{
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(0));
    TEST_ASSERT_EQUAL_UINT32(400000UL, elrsCrsfRecommendedBaudRate(999));
}

static void test_500hz_shared_bus_uses_longer_reply_window()
{
    TEST_ASSERT_EQUAL_UINT16(20, elrsCrsfModuleReplyTimeoutMs(ELRS_PACKET_RATE_50HZ));
    TEST_ASSERT_EQUAL_UINT16(20, elrsCrsfModuleReplyTimeoutMs(ELRS_PACKET_RATE_250HZ));
    TEST_ASSERT_EQUAL_UINT16(50, elrsCrsfModuleReplyTimeoutMs(ELRS_PACKET_RATE_500HZ));
}

static void test_shared_bus_driver_turnaround_guards_are_nonzero()
{
    TEST_ASSERT_EQUAL_UINT16(40, elrsCrsfDriverEnableSetupUs());
    TEST_ASSERT_EQUAL_UINT16(40, elrsCrsfDriverDisableHoldUs());
    TEST_ASSERT_EQUAL_UINT16(150, elrsCrsfDriverReleaseGuardUs());
}

static void test_self_test_emits_known_frame()
{
    FakeHost host;
    ELRSCrsfCore core;
    uint16_t channels[16];
    uint8_t expected[26];

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    core.startSelfTest(0);
    loopAtMs(core, host, 10, 0);

    channels[0] = 992;
    channels[1] = 992;
    channels[2] = 992;
    channels[3] = 992;
    channels[4] = 1811;
    for(int i = 5; i < 16; i++) {
        channels[i] = 172;
    }

    TEST_ASSERT_EQUAL_UINT32(26, ELRSCrsfCore::packRcChannelsFrame(channels, expected, sizeof(expected)));
    TEST_ASSERT_TRUE(statusOf(core).selfTestActive);
    TEST_ASSERT_EQUAL_INT(1, (int)host.writes.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, host.writes[0].data(), 26);
}

static void test_channel_packing_matches_wire_bytes_and_respects_buffer_size()
{
    const uint16_t channels[16] = {0,172,992,1811,2047,65535,2048,1024,1,2,3,4,5,6,7,8};
    const uint8_t expected[26] = {0xc8,0x18,0x16,0x00,0x60,0x05,0xf8,0x26,0xfe,0xff,0xff,
        0x03,0x00,0x80,0x01,0x10,0xc0,0x00,0x08,0x50,0x00,0x03,0x1c,0x00,0x01,0x3f};
    uint8_t buffer[28];
    memset(buffer, 0xa5, sizeof(buffer));
    TEST_ASSERT_EQUAL_UINT32(0, ELRSCrsfTransport::packRcChannelsFrame(channels, buffer + 1, 25));
    for(uint8_t byte : buffer) TEST_ASSERT_EQUAL_HEX8(0xa5, byte);
    TEST_ASSERT_EQUAL_UINT32(26, ELRSCrsfTransport::packRcChannelsFrame(channels, buffer + 1, 26));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, buffer + 1, sizeof(expected));
    TEST_ASSERT_EQUAL_HEX8(0xa5, buffer[0]);
    TEST_ASSERT_EQUAL_HEX8(0xa5, buffer[27]);
}

static void test_adc_missing_at_boot_sets_fault_and_safe_channels()
{
    FakeHost host;
    ELRSCrsfCore core;

    host.axesAvailable = false;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_TRUE(status.faultFlags & ELRS_FAULT_ADC_MISSING);
    TEST_ASSERT_FALSE(status.faultFlags & ELRS_FAULT_ADC_STALE);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(3));
}

static void test_adc_stale_after_valid_samples_uses_safe_fallback()
{
    FakeHost host;
    ELRSCrsfCore core;

    host.axes[AXIS_AILERON] = 1800;
    host.axes[AXIS_ELEVATOR] = 900;
    host.axes[AXIS_THROTTLE] = 1500;
    host.axes[AXIS_RUDDER] = 1100;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    loopAtMs(core, host, 20, 0);

    TEST_ASSERT_FALSE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);

    host.axesAvailable = false;
    loopAtMs(core, host, 150, 0);

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_TRUE(status.faultFlags & ELRS_FAULT_ADC_STALE);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(3));
}

static void test_adc_fault_and_self_test_keep_remapped_throttle_neutral()
{
    for(int scenario = 0; scenario < 3; scenario++) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.inputRouting = elrsDefaultGimbalRouting();
        config.inputRouting.elevatorChannel = 3;
        config.inputRouting.throttleChannel = 2;
        host.axes[AXIS_THROTTLE] = 1024;
        host.axesAvailable = scenario != 0;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        if(scenario) {
            host.axes[AXIS_THROTTLE] = 0;
            loopAtMs(core, host, 20, 0);
            TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(1));
            if(scenario == 1) host.axesAvailable = false;
            else core.startSelfTest(0);
            loopAtMs(core, host, 150, 0);
        }
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(1));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    }
}

static void test_button_pack_stale_holds_last_valid_states()
{
    FakeHost host;
    ELRSCrsfCore core;

    host.packStates = 0b10101010;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    loopAtMs(core, host, 20, 0);

    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(11));

    host.packAvailable = false;
    loopAtMs(core, host, 160, 0);

    ELRSCrsfStatus status = statusOf(core);
    TEST_ASSERT_TRUE(status.faultFlags & ELRS_FAULT_BUTTONPACK_STALE);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(11));
}

static void test_button_pack_missing_at_boot_defaults_low()
{
    FakeHost host;
    ELRSCrsfCore core;

    host.packAvailable = false;
    host.packStates = 0xFF;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    loopAtMs(core, host, 20, 0);

    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(10));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(11));
}

static void test_status_fault_transitions_clear_on_recovery()
{
    FakeHost host;
    ELRSCrsfCore core;

    host.axesAvailable = false;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_MISSING);

    host.axesAvailable = true;
    host.axes[AXIS_AILERON] = 1200;
    host.axes[AXIS_ELEVATOR] = 1300;
    host.axes[AXIS_THROTTLE] = 1400;
    host.axes[AXIS_RUDDER] = 1500;
    loopAtMs(core, host, 30, 0);
    TEST_ASSERT_FALSE(statusOf(core).faultFlags & ELRS_FAULT_ADC_MISSING);

    host.packStates = 0b00001111;
    loopAtMs(core, host, 40, 0);
    TEST_ASSERT_FALSE(statusOf(core).faultFlags & ELRS_FAULT_BUTTONPACK_STALE);

    host.packAvailable = false;
    loopAtMs(core, host, 160, 0);
    TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_BUTTONPACK_STALE);

    host.packAvailable = true;
    host.packStates = 0b11110000;
    loopAtMs(core, host, 170, 0);
    TEST_ASSERT_FALSE(statusOf(core).faultFlags & ELRS_FAULT_BUTTONPACK_STALE);
}

static void test_control_mapping_and_reversed_axis_calibration()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    host.axes[AXIS_AILERON] = 2047;
    host.axes[AXIS_ELEVATOR] = 1024;
    host.axes[AXIS_THROTTLE] = 1024;
    host.axes[AXIS_RUDDER] = 2047;
    host.stop = true;
    host.fakePower = true;
    host.buttonA = true;
    host.buttonB = true;
    host.packStates = 0b10100101;
    config.axisProfiles[AXIS_RUDDER] = elrsDefaultInputAxisProfile();
    config.axisProfiles[AXIS_RUDDER].reverse = 1;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    host.axes[AXIS_THROTTLE] = 0;
    loopAtMs(core, host, 10, 0);

    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(3));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(4));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(5));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(6));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(7));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(10));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(11));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(12));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(13));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(14));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));

    host.axes[AXIS_RUDDER] = 0;
    loopAtMs(core, host, 20, 0);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(3));
}

static void test_axis_order_aileron_elevator_throttle_rudder_matches_runtime_banner()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_EQUAL_UINT8(0, AXIS_AILERON);
    TEST_ASSERT_EQUAL_UINT8(1, AXIS_ELEVATOR);
    TEST_ASSERT_EQUAL_UINT8(2, AXIS_RUDDER);
    TEST_ASSERT_EQUAL_UINT8(3, AXIS_THROTTLE);

    host.axes[AXIS_THROTTLE] = 1024;
    host.axes[AXIS_RUDDER] = 512;
    host.axes[AXIS_ELEVATOR] = 1536;
    host.axes[AXIS_AILERON] = 2047;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.axes[AXIS_THROTTLE] = 0;
    loopAt(core, host, 20, 20000);

    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(1401, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(582, core.channelAt(3));
}

static void test_nondefault_axis_profile_changes_runtime_output_scaling()
{
    FakeHost defaultHost;
    FakeHost profiledHost;
    ELRSCrsfCore defaultCore;
    ELRSCrsfCore profiledCore;
    ELRSCrsfCoreConfig defaultCfg = defaultConfig();
    ELRSCrsfCoreConfig profiledCfg = defaultConfig();

    defaultHost.axes[AXIS_AILERON] = 900;
    profiledHost.axes[AXIS_AILERON] = 900;
    profiledCfg.axisProfiles[AXIS_AILERON].minimum = 350;
    profiledCfg.axisProfiles[AXIS_AILERON].center = 900;
    profiledCfg.axisProfiles[AXIS_AILERON].maximum = 1500;

    TEST_ASSERT_TRUE(defaultCore.begin(defaultHost, defaultCfg, 0));
    TEST_ASSERT_TRUE(profiledCore.begin(profiledHost, profiledCfg, 0));

    loopAt(defaultCore, defaultHost, 20, 20000);
    loopAt(profiledCore, profiledHost, 20, 20000);

    TEST_ASSERT_NOT_EQUAL(defaultCore.channelAt(0), profiledCore.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(992, profiledCore.channelAt(0));
}

static void test_out_of_range_axis_profile_is_sanitized_before_runtime_mapping()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    host.axes[AXIS_AILERON] = 1024;
    host.calibration[AXIS_AILERON].minimum = 700;
    host.calibration[AXIS_AILERON].center = 900;
    host.calibration[AXIS_AILERON].maximum = 1100;

    config.axisProfiles[AXIS_AILERON].minimum = -1024;
    config.axisProfiles[AXIS_AILERON].center = 0;
    config.axisProfiles[AXIS_AILERON].maximum = 1023;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    loopAt(core, host, 20, 20000);

    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
}

static void test_gimbal_routing_collision_uses_defaults()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.inputRouting.aileronChannel = 6;
    config.inputRouting.elevatorChannel = 8;
    config.inputRouting.throttleChannel = 5;
    config.inputRouting.rudderChannel = 9;

    host.axes[AXIS_AILERON] = 1024;
    host.axes[AXIS_ELEVATOR] = 0;
    host.axes[AXIS_THROTTLE] = 1024;
    host.axes[AXIS_RUDDER] = 512;
    host.stop = true;
    host.fakePower = true;
    host.buttonA = true;
    host.buttonB = true;
    host.packStates = 0b00000001;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    loopAt(core, host, 20, 20000);

    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(582, core.channelAt(3));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(4));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(5));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(6));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(7));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(9));
}

static void test_telemetry_parsing_and_bad_crc_rejection()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> badLink;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    host.queueFrame(makeFrame(0x08, std::vector<uint8_t>{ 0, 126, 0, 0, 0, 0, 0, 77 }));
    host.queueFrame(makeFrame(0x02, std::vector<uint8_t>{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 126, 0, 0, 0, 0, 0 }));
    host.queueFrame(makeFrame(0x0A, std::vector<uint8_t>{ 0x00, 0x4D }));

    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(core.synced());
    TEST_ASSERT_TRUE(core.telemetryActive());
    TEST_ASSERT_EQUAL_UINT8(88, core.linkQuality());
    TEST_ASSERT_EQUAL_UINT8(77, core.remoteBatteryPercent());
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 12.6f, core.remoteBatteryVoltage());
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 12.6f, core.getStatus().remoteBatteryVoltage);
    TEST_ASSERT_EQUAL_UINT16(126, core.gpsSpeed10());
    TEST_ASSERT_EQUAL_UINT16(77, core.airspeed10());

    badLink = makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 5, 0, 0, 0, 0, 0, 0, 0 });
    badLink[badLink.size() - 1] ^= 0xFF;
    host.queueFrame(badLink);
    loopAtMs(core, host, 200, 0);

    TEST_ASSERT_EQUAL_UINT8(88, core.linkQuality());
}

static void test_non_c8_sync_frame_is_accepted()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrameWithSync(0x00, 0x14, std::vector<uint8_t>{ 0, 0, 68, 0, 0, 0, 0, 0, 0, 0 }));

    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(statusOf(core).replyActive);
    TEST_ASSERT_TRUE(core.synced());
    TEST_ASSERT_TRUE(core.telemetryActive());
    TEST_ASSERT_EQUAL_UINT8(0x00, statusOf(core).lastRawFrameSyncByte);
    TEST_ASSERT_EQUAL_UINT8(68, core.linkQuality());
}

static void test_parser_recovers_after_garbage_before_valid_frame()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, makeGarbage());
    queueBytes(host, makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 67, 0, 0, 0, 0, 0, 0, 0 }));

    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(core.synced());
    TEST_ASSERT_EQUAL_UINT8(67, core.linkQuality());
}

static void test_parser_recovers_after_bad_crc_followed_by_valid_frame()
{
    FakeHost host;
    ELRSCrsfCore core;

    std::vector<uint8_t> bad = makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 12, 0, 0, 0, 0, 0, 0, 0 });
    bad.back() ^= 0xFF;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, bad);
    queueBytes(host, makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 91, 0, 0, 0, 0, 0, 0, 0 }));

    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(core.synced());
    TEST_ASSERT_EQUAL_UINT8(91, core.linkQuality());
}

static void test_parser_resyncs_link_stats_inside_bad_crc_candidate()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> candidate{0xC8, 62};
    const std::vector<uint8_t> reply = makeFrame(0x14, {0, 0, 92, 0, 0, 0, 0, 0, 0, 0});

    candidate.insert(candidate.end(), reply.begin(), reply.end());
    candidate.resize(63, 0x7F);
    candidate.push_back(ELRSCrsfTransport::crc8D5(candidate.data() + 2, candidate.size() - 2) ^ 0xFF);

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, candidate);
    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_EQUAL_UINT8(92, core.linkQuality());
}

static void test_parser_resyncs_device_info_inside_bad_crc_candidate()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> candidate{0xC8, 62};
    std::vector<uint8_t> reply = makeDeviceInfoFrame("ELRS", 3);

    reply[0] = 0xC8;
    candidate.insert(candidate.end(), reply.begin(), reply.end());
    candidate.resize(63, 0x7F);
    candidate.push_back(ELRSCrsfTransport::crc8D5(candidate.data() + 2, candidate.size() - 2) ^ 0xFF);

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, candidate);
    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_EQUAL_STRING("ELRS", statusOf(core).moduleName);
}

static void test_parser_rejects_unsupported_sync_in_recovered_suffix()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> candidate{0xC8, 62};
    const std::vector<uint8_t> reply = makeFrame(0x14, {0, 0, 92, 0, 0, 0, 0, 0, 0, 0});
    std::vector<uint8_t> unsupported = makeFrame(0x14, {0, 0, 11, 0, 0, 0, 0, 0, 0, 0});
    unsupported[0] = 0x55;

    candidate.insert(candidate.end(), reply.begin(), reply.end());
    candidate.insert(candidate.end(), unsupported.begin(), unsupported.end());
    candidate.resize(63, 0x7F);
    candidate.push_back(ELRSCrsfTransport::crc8D5(candidate.data() + 2, candidate.size() - 2) ^ 0xFF);

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, candidate);
    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_EQUAL_UINT8(92, core.linkQuality());
}

static void test_parser_keeps_multiple_valid_embedded_frames()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> candidate{0xC8, 62};
    const std::vector<uint8_t> first = makeFrame(0x14, {0, 0, 92, 0, 0, 0, 0, 0, 0, 0});
    const std::vector<uint8_t> second = makeFrame(0x14, {0, 0, 95, 0, 0, 0, 0, 0, 0, 0});

    candidate.insert(candidate.end(), first.begin(), first.end());
    candidate.insert(candidate.end(), second.begin(), second.end());
    candidate.resize(63, 0x7F);
    candidate.push_back(ELRSCrsfTransport::crc8D5(candidate.data() + 2, candidate.size() - 2) ^ 0xFF);

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, candidate);
    loopAtMs(core, host, 100, 0);

    TEST_ASSERT_EQUAL_UINT8(95, core.linkQuality());
}

static void test_parser_keeps_delayed_uart_remainder_of_valid_frame()
{
    FakeHost host;
    ELRSCrsfCore core;
    const std::vector<uint8_t> reply = makeFrame(0x14, {0, 0, 94, 0, 0, 0, 0, 0, 0, 0});

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, std::vector<uint8_t>(reply.begin(), reply.begin() + 3));
    loopAtMs(core, host, 100, 0);

    queueBytes(host, std::vector<uint8_t>(reply.begin() + 3, reply.end()));
    loopAtMs(core, host, 110, 0);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_EQUAL_UINT8(94, core.linkQuality());
}

static void test_parser_bounds_rx_bytes_per_loop()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    queueBytes(host, std::vector<uint8_t>(128, 0xFF));

    loopAtMs(core, host, 100, 0);
    TEST_ASSERT_EQUAL_INT(64, host.serialReadCount);
    TEST_ASSERT_EQUAL_INT(64, host.serialAvailable());

    loopAtMs(core, host, 101, 0);
    TEST_ASSERT_EQUAL_INT(128, host.serialReadCount);
    TEST_ASSERT_EQUAL_INT(0, host.serialAvailable());
}

static void test_comm_codes_show_no_sync_until_valid_frame()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));

    loopAtMs(core, host, 2000, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NRY, statusOf(core).commCode);
    TEST_ASSERT_FALSE(statusOf(core).everSynced);
    TEST_ASSERT_FALSE(statusOf(core).replyActive);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("NRY", host.displayText.c_str());
    TEST_ASSERT_EQUAL_INT(1, (int)host.writes.size());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 73, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 2100, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
    TEST_ASSERT_TRUE(statusOf(core).everSynced);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("NRY", host.displayText.c_str());

    loopAtMs(core, host, 3800, 0);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("73", host.displayText.c_str());
}

static void test_lost_telemetry_sets_los_until_valid_frame()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 44, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
    TEST_ASSERT_TRUE(statusOf(core).everSynced);

    loopAtMs(core, host, 2100, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_RLS, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("RLS", host.displayText.c_str());
    TEST_ASSERT_EQUAL_INT(2, (int)host.writes.size());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 45, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 2200, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
    TEST_ASSERT_TRUE(statusOf(core).everSynced);
}

static void test_crc_burst_sets_crc_comm_code()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> bad = makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 12, 0, 0, 0, 0, 0, 0, 0 });

    bad.back() ^= 0xFF;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 55, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    host.queueFrame(bad);
    loopAtMs(core, host, 1200, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);

    host.queueFrame(bad);
    loopAtMs(core, host, 1300, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);

    host.queueFrame(bad);
    loopAtMs(core, host, 1400, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_CRC, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("CRC", host.displayText.c_str());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 56, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
}

static void test_frame_burst_sets_frm_comm_code()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 61, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1200, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);

    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1300, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);

    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1400, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_FRM, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("FRM", host.displayText.c_str());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 62, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_NONE, statusOf(core).commCode);
}

static void test_display_policy_prefers_gps_then_airspeed_then_link_quality()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    host.queueFrame(makeFrame(0x02, std::vector<uint8_t>{ 0, 0, 0, 0, 0, 0, 0, 0, 0x04, 0xCE, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    host.queueFrame(makeFrame(0x0A, std::vector<uint8_t>{ 0x00, 0x4D }));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("HI", host.displayText.c_str());
    TEST_ASSERT_EQUAL(ELRSCrsfCore::SPEED_SOURCE_GPS, core.activeSpeedSource());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 2301, 0);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("7.7", host.displayText.c_str());
    TEST_ASSERT_EQUAL(ELRSCrsfCore::SPEED_SOURCE_AIRSPEED, core.activeSpeedSource());

    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 3600, 0);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("88", host.displayText.c_str());
    TEST_ASSERT_EQUAL(ELRSCrsfCore::SPEED_SOURCE_NONE, core.activeSpeedSource());
}

static void test_speed_units_default_to_kmh()
{
    TEST_ASSERT_EQUAL_UINT8(ELRS_SPEED_UNITS_KMH, elrsSpeedUnitsOrDefault(ELRS_SPEED_UNITS_KMH));
    TEST_ASSERT_EQUAL_UINT8(ELRS_SPEED_UNITS_MPH, elrsSpeedUnitsOrDefault(ELRS_SPEED_UNITS_MPH));
    TEST_ASSERT_EQUAL_UINT8(ELRS_SPEED_UNITS_KMH, elrsSpeedUnitsOrDefault(99));
}

static void test_speed_display_can_convert_kmh_to_mph()
{
    FakeHost hostKmh;
    FakeHost hostMph;
    ELRSCrsfCore coreKmh;
    ELRSCrsfCore coreMph;
    ELRSCrsfCoreConfig configKmh = defaultConfig();
    ELRSCrsfCoreConfig configMph = defaultConfig();

    configMph.speedDisplayUnits = ELRS_SPEED_UNITS_MPH;

    TEST_ASSERT_TRUE(beginAt(coreKmh, hostKmh, configKmh, 0));
    TEST_ASSERT_TRUE(beginAt(coreMph, hostMph, configMph, 0));

    hostKmh.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    hostKmh.queueFrame(makeFrame(0x02, std::vector<uint8_t>{ 0, 0, 0, 0, 0, 0, 0, 0, 0x04, 0xCE, 0, 0, 0, 0, 0 }));
    hostMph.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    hostMph.queueFrame(makeFrame(0x02, std::vector<uint8_t>{ 0, 0, 0, 0, 0, 0, 0, 0, 0x04, 0xCE, 0, 0, 0, 0, 0 }));

    loopAtMs(coreKmh, hostKmh, 100, 0);
    loopAtMs(coreMph, hostMph, 100, 0);
    hostKmh.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    hostMph.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 88, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(coreKmh, hostKmh, 1500, 0);
    loopAtMs(coreMph, hostMph, 1500, 0);

    TEST_ASSERT_EQUAL(DISPLAY_TEXT, hostKmh.displayMode);
    TEST_ASSERT_EQUAL_STRING("HI", hostKmh.displayText.c_str());
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, hostMph.displayMode);
    TEST_ASSERT_EQUAL_STRING("76.4", hostMph.displayText.c_str());
}

static void test_battery_overlay_beats_comm_overlay()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 42, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    loopAtMs(core, host, 30000, 1);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_RLS, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("BAT", host.displayText.c_str());
}

static void test_calibration_prompt_beats_comm_overlay()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 42, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    host.calibrationButton = true;
    loopAtMs(core, host, 200, 0);
    loopAtMs(core, host, 300, 0);
    loopAtMs(core, host, 2301, 0);

    TEST_ASSERT_TRUE(core.isCalibrating());
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_RLS, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("CEN", host.displayText.c_str());
}

static void test_adc_overlay_beats_comm_overlay()
{
    FakeHost host;
    ELRSCrsfCore core;
    std::vector<uint8_t> bad = makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 12, 0, 0, 0, 0, 0, 0, 0 });

    bad.back() ^= 0xFF;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 52, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);

    host.axesAvailable = false;
    host.queueFrame(bad);
    loopAtMs(core, host, 250, 0);
    host.queueFrame(bad);
    loopAtMs(core, host, 350, 0);
    host.queueFrame(bad);
    loopAtMs(core, host, 450, 0);

    TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_ADC_STALE);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_CRC, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("ADC", host.displayText.c_str());
}

static void test_button_pack_overlay_beats_comm_overlay()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 57, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);
    loopAtMs(core, host, 120, 0);

    host.packAvailable = false;
    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1300, 0);
    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1400, 0);
    queueBytes(host, std::vector<uint8_t>{ 0xC8, 0x01 });
    loopAtMs(core, host, 1500, 0);

    TEST_ASSERT_TRUE(statusOf(core).faultFlags & ELRS_FAULT_BUTTONPACK_STALE);
    TEST_ASSERT_EQUAL_UINT8(ELRS_COMM_FRM, statusOf(core).commCode);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("BPK", host.displayText.c_str());
}

static void test_battery_overlay_and_calibration_prompt_still_override_normal_display()
{
    FakeHost host;
    ELRSCrsfCore core;

    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{ 0, 0, 42, 0, 0, 0, 0, 0, 0, 0 }));
    loopAtMs(core, host, 100, 0);
    loopAtMs(core, host, 1200, 0);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("42", host.displayText.c_str());

    loopAtMs(core, host, 60000, 1);
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("BAT", host.displayText.c_str());

    host.calibrationButton = true;
    loopAtMs(core, host, 61100, 0);
    loopAtMs(core, host, 61200, 0);
    loopAtMs(core, host, 63301, 0);
    TEST_ASSERT_TRUE(core.isCalibrating());
    TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
    TEST_ASSERT_EQUAL_STRING("CEN", host.displayText.c_str());
}

static void test_expired_overlays_do_not_return_after_millis_rollover()
{
    // Run both the ADC fault overlay and the communication-only overlay paths.
    for(int adcFault = 0; adcFault < 2; adcFault++) {
        FakeHost host;
        ELRSCrsfCore core;
        TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0, 0));
        host.axesAvailable = !adcFault;
        loopAt(core, host, 3600000UL, 1000, 0);
        TEST_ASSERT_EQUAL_STRING(adcFault ? "ADC" : "NRY", host.displayText.c_str());

        host.axesAvailable = true;
        const unsigned long times[] = {3600200UL, 3602000UL, 0xffffff00UL, 100UL};
        for(unsigned long now : times) {
            host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
            loopAt(core, host, now, 2000, 0);
            if(now != 3600200UL) TEST_ASSERT_EQUAL_STRING("88", host.displayText.c_str());
        }
        TEST_ASSERT_EQUAL_UINT8(ELRS_FAULT_NONE, core.getStatus().faultFlags);
    }
}

static void test_adc_overlay_expires_across_millis_rollover()
{
    // The second start makes the expiry deadline exactly zero after rollover.
    const unsigned long starts[] = {0xfffffe00UL, 0xfffffc18UL};
    for(unsigned long start : starts) {
        FakeHost host;
        ELRSCrsfCore core;
        TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), start - 2000, 0));
        host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
        loopAt(core, host, start - 300, 1000, 0);
        TEST_ASSERT_EQUAL_STRING("88", host.displayText.c_str());

        host.axesAvailable = false;
        host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
        loopAt(core, host, start, 2000, 0);
        TEST_ASSERT_EQUAL_STRING("ADC", host.displayText.c_str());
        host.axesAvailable = true;
        const unsigned long offsets[] = {200, 700, 1000, 1200};
        for(unsigned long offset : offsets) {
            host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
            const uint32_t now = (uint32_t)(start + offset);
            loopAt(core, host, now, 2000 + offset, 0);
            TEST_ASSERT_EQUAL_STRING(offset < 1000 ? "ADC" : "88", host.displayText.c_str());
        }
        TEST_ASSERT_EQUAL_UINT8(ELRS_FAULT_NONE, core.getStatus().faultFlags);
    }
}

static void test_comm_overlay_expires_across_millis_rollover()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0xfffff000UL, 0));
    loopAt(core, host, 0xfffffe00UL, 1000, 0);
    TEST_ASSERT_EQUAL_STRING("NRY", host.displayText.c_str());
    const unsigned long times[] = {0xffffff00UL, 100UL, 1000UL};
    for(unsigned long now : times) {
        host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
        loopAt(core, host, now, 2000, 0);
        TEST_ASSERT_EQUAL_STRING(now == 1000UL ? "88" : "NRY", host.displayText.c_str());
    }
}

static void test_telemetry_received_at_millis_zero_is_fresh()
{
    for(int source = 0; source < 5; source++) {
        FakeHost host;
        ELRSCrsfCore core;
        TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0xffffff00UL, 0));
        if(source == 0) host.queueFrame(makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
        if(source == 1 || source == 3) host.queueFrame(makeFrame(0x02, {0, 0, 0, 0, 0, 0, 0, 0, 0, (uint8_t)(source == 1 ? 126 : 0), 0, 0, 0, 0, 0}));
        if(source == 2 || source == 4) host.queueFrame(makeFrame(0x0A, {0, (uint8_t)(source == 2 ? 77 : 0)}));
        loopAt(core, host, 0, 1000, 0);
        loopAt(core, host, 1000, 2000, 0);
        if(source == 0) {
            TEST_ASSERT_EQUAL_STRING("88", host.displayText.c_str());
        } else {
            TEST_ASSERT_EQUAL(DISPLAY_TEXT, host.displayMode);
            TEST_ASSERT_EQUAL_STRING(source == 1 ? "12.6" : (source == 2 ? "7.7" : "0.0"), host.displayText.c_str());
        }
        loopAt(core, host, 2501, 3000, 0);
        TEST_ASSERT_EQUAL(ELRSCrsfCore::SPEED_SOURCE_NONE, core.activeSpeedSource());
        loopAt(core, host, 0xffffff00UL, 4000, 0);
        loopAt(core, host, 1000, 5000, 0);
        TEST_ASSERT_EQUAL(ELRSCrsfCore::SPEED_SOURCE_NONE, core.activeSpeedSource());
    }
}

static void test_self_test_expires_across_millis_rollover()
{
    const unsigned long starts[] = {0xfffffe00UL, 0xfffffc18UL};
    for(unsigned long start : starts) {
        FakeHost host;
        ELRSCrsfCore core;
        TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), start - 2000, 0));
        core.startSelfTest(start, 1000);
        for(unsigned long offset : {0UL, 200UL, 999UL, 1000UL}) {
            loopAt(core, host, (uint32_t)(start + offset), 1000 + offset, 0);
            TEST_ASSERT_EQUAL(offset < 1000, core.getStatus().selfTestActive);
        }
    }
}

static bool feedDevice(ELRSDeviceConfig &device, const std::vector<uint8_t> &frame, uint32_t now)
{
    return device.onFrame(frame[2], frame.data() + 3, frame.size() - 4, now);
}

static void deviceStep(ELRSDeviceConfig &device, ELRSCrsfTransport &transport, FakeHost &host, uint32_t now,
                       const ELRSConfigSafety &safety = ELRSConfigSafety())
{
    host.setTime(now, now * 1000);
    device.tick(transport, safety, now);
    transport.loop(host, now, now * 1000);
    device.tick(transport, safety, now);
}

static void discoverDevice(ELRSDeviceConfig &device, ELRSCrsfTransport &transport, FakeHost &host, uint8_t fields = 3)
{
    transport.begin(host, ELRSCrsfTransportConfig(), 0, 0);
    TEST_ASSERT_TRUE(device.discover(1));
    deviceStep(device, transport, host, 0);
    TEST_ASSERT_TRUE(feedDevice(device, makeDeviceInfoFrame("Any ELRS manufacturer", fields), 1));
    deviceStep(device, transport, host, 501);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
}

static void test_device_scan_routes_tx_and_rx()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto rx = makeDeviceInfoFrame("PWM receiver", 8);
    rx[4] = 0xEC;
    TEST_ASSERT_TRUE(feedDevice(device, rx, 502));
    TEST_ASSERT_EQUAL_UINT8(2, device.deviceCount());
    TEST_ASSERT_EQUAL_UINT8(0xEC, device.deviceAt(1)->address);
    TEST_ASSERT_TRUE(device.read(0xEC, 2, device.deviceAt(1)->generation, 2));
    deviceStep(device, transport, host, 601);
    const auto &request = host.writes.back();
    TEST_ASSERT_EQUAL_HEX8(0x2C, request[2]);
    TEST_ASSERT_EQUAL_HEX8(0xEC, request[3]);
    TEST_ASSERT_EQUAL_HEX8(0xEF, request[4]);
    TEST_ASSERT_EQUAL_UINT8(2, request[5]);
    auto reply = makeTextSelectionEntryFrame(2, "Protocol", "CRSF;SBUS", 0, 1);
    TEST_ASSERT_FALSE(feedDevice(device, reply, 602));
    reply[4] = 0xEC;
    TEST_ASSERT_TRUE(feedDevice(device, reply, 602));
    TEST_ASSERT_EQUAL_STRING("Protocol", device.parameter()->name());
}

static void test_chunk_retry_does_not_duplicate()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    auto data = makeTextSelectionEntryData("Packet Rate", "50Hz;100Hz Full;200Hz", 1, 2);
    std::vector<uint8_t> first(data.begin(), data.begin() + 16), last(data.begin() + 16, data.end());
    auto chunk = makeParameterChunkFrame(1, 1, first);
    TEST_ASSERT_TRUE(feedDevice(device, chunk, 601));
    deviceStep(device, transport, host, 700);
    TEST_ASSERT_FALSE(feedDevice(device, chunk, 701));
    deviceStep(device, transport, host, 1201);
    deviceStep(device, transport, host, 1220);
    TEST_ASSERT_EQUAL_HEX8(0x2C, host.writes.back()[2]);
    TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[6]);
    TEST_ASSERT_TRUE(feedDevice(device, makeParameterChunkFrame(1, 0, last), 1221));
    TEST_ASSERT_EQUAL_STRING("50Hz;100Hz Full;200Hz", device.parameter()->options());
    TEST_ASSERT_EQUAL_INT32(1, device.parameter()->value.raw);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
}

static void test_field_options_keep_empty_indices()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    TEST_ASSERT_TRUE(feedDevice(device, makeTextSelectionEntryFrame(1, "Antenna Mode", "Gemini;;;Switch", 3, 3), 601));
    const char *option;
    size_t length;
    TEST_ASSERT_TRUE(device.parameter()->optionAt(3, option, length));
    TEST_ASSERT_EQUAL_STRING("Switch", std::string(option, length).c_str());
    TEST_ASSERT_FALSE(device.parameter()->optionAt(1, option, length));
    TEST_ASSERT_EQUAL_INT32(3, device.parameter()->value.raw);
}

static void test_parameter_read_has_total_deadline_even_when_chunks_arrive()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    for(int chunk = 0; chunk < 155 && device.busy(); chunk++) {
        feedDevice(device, makeParameterChunkFrame(1, 249 - chunk, {'x'}), 601 + chunk * 200);
        deviceStep(device, transport, host, 800 + chunk * 200);
    }
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Failed, (int)device.status().state);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Timeout, (int)device.status().error);
}

static void test_descriptor_limits_and_hidden_types()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    auto hidden = makeTextSelectionEntryFrame(1, "Backpack", "Off;On", 0, 1);
    hidden[8] = 0x89;
    TEST_ASSERT_TRUE(feedDevice(device, hidden, 601));
    TEST_ASSERT_TRUE(device.parameter()->hidden());
    TEST_ASSERT_EQUAL_UINT8(9, device.parameter()->type);

    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 3));
    deviceStep(device, transport, host, 800);
    std::vector<uint8_t> oversized(56, 'x');
    for(int chunk = 0; chunk < 5; chunk++) {
        feedDevice(device, makeParameterChunkFrame(1, 4 - chunk, oversized), 801 + chunk * 100);
        deviceStep(device, transport, host, 900 + chunk * 100);
    }
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Failed, (int)device.status().state);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::TooLarge, (int)device.status().error);
    TEST_ASSERT_NULL(device.parameter());

    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 4));
    deviceStep(device, transport, host, 1500);
    TEST_ASSERT_FALSE(feedDevice(device, makeParameterChunkFrame(1, 0, {0, 9, 'x'}), 1501));
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Malformed, (int)device.status().error);
}

static void test_field_decoder_handles_signed_integer_and_family_options()
{
    const char *names[] = {"SX128x vendor", "SX127x vendor", "Gemini vendor", "Dual LR1121 vendor"};
    const char *rates[] = {"F500;F1000", "50Hz;100Hz Full", "250Hz;333Hz Full", "X150;X100 Full"};
    for(int family = 0; family < 4; family++) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        transport.begin(host, ELRSCrsfTransportConfig(), 0, 0);
        TEST_ASSERT_TRUE(device.discover(1));
        deviceStep(device, transport, host, 0);
        feedDevice(device, makeDeviceInfoFrame(names[family], 3), 1);
        deviceStep(device, transport, host, 501);
        TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
        deviceStep(device, transport, host, 600);
        TEST_ASSERT_TRUE(feedDevice(device, makeTextSelectionEntryFrame(1, "Packet Rate", rates[family], 1, 1), 601));
        TEST_ASSERT_EQUAL_STRING(rates[family], device.parameter()->options());
        TEST_ASSERT_TRUE(device.read(0xEE, 2, device.deviceAt(0)->generation, 3));
        deviceStep(device, transport, host, 800);
        TEST_ASSERT_TRUE(feedDevice(device, makeParameterChunkFrame(2, 0,
            {0, 3, 'T', 'r', 'i', 'm', 0, 0xff, 0xfb, 0xff, 0x9c, 0, 100, 0, 0, 0}), 801));
        TEST_ASSERT_EQUAL_INT32(-5, device.parameter()->value.raw);
        TEST_ASSERT_EQUAL_INT32(-100, device.parameter()->minimum.raw);
    }
}

static void test_transport_service_queue_cannot_overwrite_and_reports_actual_send()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    transport.begin(host, ELRSCrsfTransportConfig(), 0, 0);
    auto ping = makeExtendedFrame(0xC8, 0x28, 0, 0xEA, {});
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    TEST_ASSERT_FALSE(transport.queueServiceFrame(ping.data(), ping.size()));
    TEST_ASSERT_EQUAL_UINT32(0, transport.serviceTxCount());
    host.setTime(10, 10000);
    transport.loop(host, 10, 10000);
    TEST_ASSERT_EQUAL_UINT32(1, transport.serviceTxCount());
    TEST_ASSERT_EQUAL_UINT32(10, transport.lastServiceTxAt());
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    TEST_ASSERT_TRUE(transport.cancelServiceFrame());
    TEST_ASSERT_FALSE(transport.hasPendingServiceFrame());
}

static std::vector<uint8_t> modelMatchEntry(uint8_t id, uint8_t field = 1)
{
    auto data = makeTextSelectionEntryData("Model Match", "Off;On", 0, 1);
    data.pop_back();
    std::string unit = " (ID: " + std::to_string(id) + ")";
    data.insert(data.end(), unit.begin(), unit.end());
    data.push_back(0);
    return makeParameterChunkFrame(field, 0, data);
}

static void feedRadioStatus(ELRSDeviceConfig &device, uint32_t now, uint8_t flags = 0)
{
    TEST_ASSERT_TRUE(feedDevice(device, makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE,
        {0, 0, 10, flags, 0}), now));
}

static ELRSConfigSafety maintenanceSafety()
{
    ELRSConfigSafety safety;
    safety.maintenance = true;
    return safety;
}

static ELRSParameterView preparePowerWrite(ELRSDeviceConfig &device, ELRSCrsfTransport &transport, FakeHost &host)
{
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 601);
    return *device.parameter();
}

static void test_crsf_reply_is_not_rf_connection()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0, 0));
    host.queueFrame(makeDeviceInfoFrame("ELRS", 3));
    loopAt(core, host, 1, 1000);
    TEST_ASSERT_TRUE(core.getStatus().synced);
    TEST_ASSERT_FALSE(core.deviceConfig().radioStatus(1).rfConnectionKnown);
    feedRadioStatus(core.deviceConfig(), 2, 1);
    TEST_ASSERT_TRUE(core.deviceConfig().radioStatus(2).rfConnected);
    TEST_ASSERT_FALSE(core.deviceConfig().radioStatus(1003).rfConnectionKnown);
}

static void test_off_race_stale_status_blocks_mutation()
{
    for(int condition = 0; condition < 6; condition++) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        auto expected = preparePowerWrite(device, transport, host);
        auto safety = maintenanceSafety();
        feedRadioStatus(device, condition == 0 ? 1 : 700, condition == 1 ? 8 : 0);
        if(condition == 2) safety.fakePower = true;
        if(condition == 3) safety.calibrating = true;
        if(condition == 4) safety.selfTest = true;
        if(condition == 5) safety.storageBusy = true;
        TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
        deviceStep(device, transport, host, 1500, safety);
        feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 1501);
        deviceStep(device, transport, host, 1600, safety);
        for(const auto &frame : host.writes) if(frame[2] == 0x2D) TEST_ASSERT_EQUAL_UINT8(0, frame[5]);
        TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 4) || device.busy());
    }
}

static void test_final_ch5_blocks_stop_named_safe()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    auto expected = preparePowerWrite(device, transport, host);
    auto safety = maintenanceSafety();
    safety.finalCh5Ticks = 1811;
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 801);
    deviceStep(device, transport, host, 900, safety);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Unsafe, (int)device.status().error);
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_unsafe_transition_cancels_unsent_write()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    auto expected = preparePowerWrite(device, transport, host);
    auto safety = maintenanceSafety();
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 801);
    device.tick(transport, safety, 802);
    TEST_ASSERT_TRUE(transport.hasPendingServiceFrame());
    safety.fakePower = true;
    device.tick(transport, safety, 900);
    TEST_ASSERT_FALSE(transport.hasPendingServiceFrame());
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Unsafe, (int)device.status().error);
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_core_rechecks_fresh_radio_status_before_mutation_tx()
{
    for(bool backlog : {false, true}) {
        for(uint8_t flags : {uint8_t(0), uint8_t(1), uint8_t(8), uint8_t(9)}) {
            FakeHost host;
            ELRSCrsfCore core;
            beginAt(core, host, defaultConfig(), 0, 0);
            core.setDeviceConfigAccess(true, false);
            auto &device = core.deviceConfig();
            TEST_ASSERT_TRUE(device.discover(1));
            loopAt(core, host, 0, 0);
            host.queueFrame(makeDeviceInfoFrame("ExpressLRS TX", 3));
            loopAt(core, host, 1, 1000);
            host.queueFrame(makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE, {0, 0, 10, 0, 0}));
            loopAt(core, host, 2, 2000);
            loopAt(core, host, 501, 501000);
            TEST_ASSERT_TRUE(device.write(0xEE, 1, device.deviceAt(0)->generation,
                                          ELRSParameterValue(9, 0), ELRSParameterValue(9, 1), 3));
            loopAt(core, host, 600, 600000);
            host.queueFrame(makeTextSelectionEntryFrame(1, "Packet Rate", "50Hz;250Hz", 0, 1));
            loopAt(core, host, 601, 601000);
            if(backlog) {
                std::vector<uint8_t> echo;
                for(const auto &frame : host.writes) if(frame[2] == 0x16) echo = frame;
                TEST_ASSERT_EQUAL_UINT(26, echo.size());
                for(unsigned i = 0; i < 3; ++i) host.queueFrame(echo);
            }
            host.queueFrame(makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE, {0, 0, 10, flags, 0}));
            loopAt(core, host, 700, 700000);

            unsigned writes = 0;
            for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5] == 1) ++writes;
            if(backlog) {
                TEST_ASSERT_EQUAL_UINT(0, writes);
                loopAt(core, host, 710, 710000);
                writes = 0;
                for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5] == 1) ++writes;
            }
            TEST_ASSERT_EQUAL_UINT(flags == 0 ? 1 : 0, writes);
            if(flags) TEST_ASSERT_EQUAL((int)ELRSDeviceError::Unsafe, (int)device.status().error);
        }
    }
}

static void test_readback_rejection_is_not_success()
{
    for(int accepted = 0; accepted < 2; accepted++) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        auto expected = preparePowerWrite(device, transport, host);
        auto safety = maintenanceSafety();
        feedRadioStatus(device, 700);
        TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
        deviceStep(device, transport, host, 800, safety);
        feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 801);
        deviceStep(device, transport, host, 900, safety);
        TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
        TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[6]);
        TEST_ASSERT_TRUE(device.busy());
        deviceStep(device, transport, host, 1000, safety);
        TEST_ASSERT_EQUAL_HEX8(0x2C, host.writes.back()[2]);
        feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", accepted, 1), 1001);
        TEST_ASSERT_EQUAL((int)(accepted ? ELRSOperationState::Complete : ELRSOperationState::Failed), (int)device.status().state);
        TEST_ASSERT_NOT_NULL(device.parameter());
        TEST_ASSERT_EQUAL_INT32(accepted, device.parameter()->value.raw);
    }
}

static void test_write_requires_same_descriptor_on_readback()
{
    for(auto reply : {makeTextSelectionEntryFrame(1, "Dynamic", "250;2000", 1, 1),
                      makeTextSelectionEntryFrame(1, "Max Power", "250;500", 1, 1),
                      makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 1, 1, "W")}) {
        FakeHost host; ELRSCrsfTransport transport; ELRSDeviceConfig device;
        auto expected = preparePowerWrite(device, transport, host);
        feedRadioStatus(device, 700);
        TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
        deviceStep(device, transport, host, 800, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 801));
        deviceStep(device, transport, host, 900, maintenanceSafety());
        deviceStep(device, transport, host, 1000, maintenanceSafety());
        TEST_ASSERT_FALSE(feedDevice(device, reply, 1001));
        TEST_ASSERT_EQUAL((int)ELRSOperationState::OutcomeUnknown, (int)device.status().state);
    }
}

static void test_profile_selection_rejects_repurposed_field()
{
    for(bool beforeWrite : {true, false}) {
        FakeHost host; ELRSCrsfTransport transport; ELRSDeviceConfig device;
        discoverDevice(device, transport, host);
        const auto generation = device.deviceAt(0)->generation;
        TEST_ASSERT_TRUE(device.read(0xEE, 1, generation, 2));
        deviceStep(device, transport, host, 600);
        TEST_ASSERT_TRUE(feedDevice(device, modelMatchEntry(7), 601));
        feedRadioStatus(device, 700);
        TEST_ASSERT_TRUE(device.selectModel(8, generation, 3));
        deviceStep(device, transport, host, 800, maintenanceSafety());
        auto changed = makeTextSelectionEntryFrame(1, "Dynamic", "Off;On", 0, 1, " (ID: 8)");
        if(!beforeWrite) {
            TEST_ASSERT_TRUE(feedDevice(device, modelMatchEntry(7), 801));
            deviceStep(device, transport, host, 900, maintenanceSafety());
            TEST_ASSERT_FALSE(device.modelIdKnown());
            deviceStep(device, transport, host, 1000, maintenanceSafety());
        }
        TEST_ASSERT_FALSE(feedDevice(device, changed, beforeWrite ? 801 : 1001));
        TEST_ASSERT_FALSE(device.modelIdKnown());
        TEST_ASSERT_FALSE(device.busy());
        if(!beforeWrite) TEST_ASSERT_EQUAL((int)ELRSOperationState::OutcomeUnknown, (int)device.status().state);
    }
}

static void test_failed_profile_refresh_invalidates_previous_id()
{
    FakeHost host; ELRSCrsfTransport transport; ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    const auto generation = device.deviceAt(0)->generation;
    TEST_ASSERT_TRUE(device.read(0xEE, 1, generation, 2));
    deviceStep(device, transport, host, 600);
    TEST_ASSERT_TRUE(feedDevice(device, modelMatchEntry(7), 601));
    TEST_ASSERT_TRUE(device.modelIdKnown());
    TEST_ASSERT_TRUE(device.read(0xEE, 1, generation, 3));
    deviceStep(device, transport, host, 700);
    TEST_ASSERT_FALSE(feedDevice(device, makeParameterChunkFrame(1, 0, {0, 9, 'M'}), 701));
    TEST_ASSERT_FALSE(device.modelIdKnown());
}

static void test_id_63_allowed_64_rejected()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto safety = maintenanceSafety();
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    feedDevice(device, modelMatchEntry(7), 601);
    feedRadioStatus(device, 700);
    TEST_ASSERT_FALSE(device.selectModel(64, device.deviceAt(0)->generation, 3));
    TEST_ASSERT_TRUE(device.selectModel(63, device.deviceAt(0)->generation, 4));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, modelMatchEntry(7), 801);
    deviceStep(device, transport, host, 900, safety);
    const auto &frame = host.writes.back();
    TEST_ASSERT_EQUAL_HEX8(0x32, frame[2]);
    TEST_ASSERT_EQUAL_HEX8(0x10, frame[5]);
    TEST_ASSERT_EQUAL_HEX8(0x05, frame[6]);
    TEST_ASSERT_EQUAL_UINT8(63, frame[7]);
    uint8_t crc = 0;
    for(size_t i = 2; i < 8; i++) for(int bit = 0; bit < 8; bit++) {
        uint8_t input = bit == 0 ? frame[i] : 0;
        if(bit == 0) crc ^= input;
        crc = (crc & 0x80) ? (crc << 1) ^ 0xBA : crc << 1;
    }
    TEST_ASSERT_EQUAL_HEX8(crc, frame[8]);
    deviceStep(device, transport, host, 1000, safety);
    feedDevice(device, modelMatchEntry(63), 1001);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
    TEST_ASSERT_EQUAL_UINT8(63, device.modelId());
}

static void test_module_swap_invalidates_pending_write()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    auto expected = preparePowerWrite(device, transport, host);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    feedDevice(device, makeDeviceInfoFrame("Different module", 4), 800);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Stale, (int)device.status().error);
    TEST_ASSERT_FALSE(device.read(0xEE, 1, expected.generation, 4));
}

static void test_module_swap_invalidates_cached_model_id()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    feedDevice(device, modelMatchEntry(9), 601);
    TEST_ASSERT_TRUE(device.modelIdKnown());
    TEST_ASSERT_EQUAL_UINT8(9, device.modelId());

    feedDevice(device, makeDeviceInfoFrame("Different module", 4), 700);
    TEST_ASSERT_FALSE(device.modelIdKnown());
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 3));
    deviceStep(device, transport, host, 800);
    feedDevice(device, modelMatchEntry(42), 801);
    TEST_ASSERT_TRUE(device.modelIdKnown());
    TEST_ASSERT_EQUAL_UINT8(42, device.modelId());
}

static void test_band_change_refreshes_rate_antenna_and_power()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto safety = maintenanceSafety();
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    feedDevice(device, makeTextSelectionEntryFrame(1, "RF Band", "868MHz;2.4GHz;X-Band", 0, 2), 601);
    auto old = *device.parameter();
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, old.generation, old.value, ELRSParameterValue(9, 2), 3));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "RF Band", "868MHz;2.4GHz;X-Band", 0, 2), 801);
    deviceStep(device, transport, host, 900, safety);
    deviceStep(device, transport, host, 1000, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "RF Band", "868MHz;2.4GHz;X-Band", 2, 2), 1001);
    TEST_ASSERT_NOT_EQUAL(old.generation, device.deviceAt(0)->generation);
    TEST_ASSERT_FALSE(device.read(0xEE, 2, old.generation, 4));
}

static void test_crossband_forced_gemini_is_not_overridden()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto safety = maintenanceSafety();
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Antenna Mode", "Gemini;;;", 0, 3), 601);
    auto expected = *device.parameter();
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 2), 3));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Antenna Mode", "Gemini;;;", 0, 3), 801);
    deviceStep(device, transport, host, 900, safety);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Unsupported, (int)device.status().error);
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_busy_write_cannot_change_inflight_value()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    auto expected = preparePowerWrite(device, transport, host);
    auto safety = maintenanceSafety();
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    TEST_ASSERT_FALSE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 0), 4));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1), 801);
    deviceStep(device, transport, host, 900, safety);
    TEST_ASSERT_EQUAL_UINT32(3, device.status().id);
    TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[6]);
}

static void test_changed_descriptor_blocks_old_option_index()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    auto expected = preparePowerWrite(device, transport, host);
    auto safety = maintenanceSafety();
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    deviceStep(device, transport, host, 800, safety);
    feedDevice(device, makeTextSelectionEntryFrame(1, "Max Power", "250;25/1000", 0, 1), 801);
    deviceStep(device, transport, host, 900, safety);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Stale, (int)device.status().error);
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_non_elrs_device_cannot_supply_elrs_safety_status()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto other = makeDeviceInfoFrame("Other CRSF protocol", 3);
    const size_t serial = 5 + strlen("Other CRSF protocol") + 1;
    other[serial] = 0;
    feedDevice(device, other, 502);
    TEST_ASSERT_FALSE(feedDevice(device, makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE, {0, 0, 10, 0, 0}), 600));
    TEST_ASSERT_FALSE(device.radioStatus(600).armedKnown);
    TEST_ASSERT_FALSE(device.readRadioStatus(2));
}

static void test_scalar_power_never_matches_a_composite_power_option()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    auto data = makeTextSelectionEntryData("Max Power", "25/250;25/1000;2000", 0, 2);
    data.pop_back(); data.insert(data.end(), {'m', 'W', 0});
    feedDevice(device, makeParameterChunkFrame(1, 0, data), 601);
    ELRSSelectionPreference preference;
    uint8_t index = 255;
    TEST_ASSERT_FALSE(elrsMatchSelection(*device.parameter(), preference, index));
    strcpy(preference.label, "25/1000");
    TEST_ASSERT_TRUE(elrsMatchSelection(*device.parameter(), preference, index));
    TEST_ASSERT_EQUAL_UINT8(1, index);
    strcpy(preference.label, "2000");
    TEST_ASSERT_TRUE(elrsMatchSelection(*device.parameter(), preference, index));
    TEST_ASSERT_EQUAL_UINT8(2, index);
}

static std::vector<uint8_t> commandEntry(const char *name, uint8_t state, const char *info = "")
{
    std::vector<uint8_t> data = {0, 13};
    data.insert(data.end(), name, name + strlen(name) + 1);
    data.push_back(state); data.push_back(200);
    data.insert(data.end(), info, info + strlen(info) + 1);
    return makeParameterChunkFrame(1, 0, data);
}

static void prepareCommand(ELRSDeviceConfig &device, ELRSCrsfTransport &transport, FakeHost &host, const char *name)
{
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry(name, 0), 601));
    TEST_ASSERT_TRUE(device.mutationSupported());
    feedRadioStatus(device, 700, 1);
    TEST_ASSERT_TRUE(device.command(0xEE, 1, device.deviceAt(0)->generation, 1, 3));
    deviceStep(device, transport, host, 800, maintenanceSafety());
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry(name, 0), 801));
    deviceStep(device, transport, host, 900, maintenanceSafety());
}

static void test_command_cannot_change_between_confirmation_and_send()
{
    FakeHost host; ELRSCrsfTransport transport; ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    const auto generation = device.deviceAt(0)->generation;
    TEST_ASSERT_TRUE(device.read(0xEE, 1, generation, 2));
    deviceStep(device, transport, host, 600);
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry("Enable WiFi", 0), 601));
    const auto hash = device.parameter()->value.descriptorHash;
    feedRadioStatus(device, 700);
    TEST_ASSERT_TRUE(device.command(0xEE, 1, generation, 1, 3, hash));
    deviceStep(device, transport, host, 800, maintenanceSafety());
    TEST_ASSERT_FALSE(device.command(0xEE, 1, generation, 5, 3));
    TEST_ASSERT_FALSE(feedDevice(device, commandEntry("Bind", 0), 801));
    deviceStep(device, transport, host, 900, maintenanceSafety());
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_command_confirmation_query_and_cancel_are_distinct()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    prepareCommand(device, transport, host, "Enable WiFi");
    TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
    TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[6]);
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry("Enable WiFi", 3, "Enter WiFi Update?"), 901));
    TEST_ASSERT_EQUAL((int)ELRSOperationState::ConfirmationRequired, (int)device.status().state);
    deviceStep(device, transport, host, 1000, maintenanceSafety());
    TEST_ASSERT_FALSE(device.command(0xEE, 1, device.deviceAt(0)->generation, 4, 99));
    TEST_ASSERT_TRUE(device.command(0xEE, 1, device.deviceAt(0)->generation, 4, 3));
    deviceStep(device, transport, host, 1020, maintenanceSafety());
    TEST_ASSERT_EQUAL_UINT8(4, host.writes.back()[6]);
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry("Enable WiFi", 2, "WiFi Running..."), 1021));
    feedRadioStatus(device, 1200);
    deviceStep(device, transport, host, 1240, maintenanceSafety());
    TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
    TEST_ASSERT_EQUAL_UINT8(6, host.writes.back()[6]);
    TEST_ASSERT_TRUE(device.command(0xEE, 1, device.deviceAt(0)->generation, 5, 3));
    deviceStep(device, transport, host, 1340, maintenanceSafety());
    TEST_ASSERT_EQUAL_UINT8(5, host.writes.back()[6]);
    feedDevice(device, commandEntry("Enable WiFi", 0), 1341);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Cancelled, (int)device.status().state);
}

static void check_duplicate_descriptor_before_mutation(bool command)
{
    for(bool probeWait : {false, true}) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        auto expected = preparePowerWrite(device, transport, host);
        if(!probeWait) feedRadioStatus(device, 700);
        if(command) TEST_ASSERT_TRUE(device.command(0xEE, 1, expected.generation, 1, 3));
        else TEST_ASSERT_TRUE(device.write(0xEE, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
        const auto reply = command ? commandEntry("Bind", 0) :
            makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 0, 1);
        deviceStep(device, transport, host, 800, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, reply, 801));
        if(probeWait) {
            device.tick(transport, maintenanceSafety(), 802);
            TEST_ASSERT_TRUE(transport.hasPendingServiceFrame());
        }
        TEST_ASSERT_FALSE(feedDevice(device, reply, 803));
        TEST_ASSERT_EQUAL((int)ELRSOperationState::Queued, (int)device.status().state);
        deviceStep(device, transport, host, 900, maintenanceSafety());
        if(probeWait) {
            TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
            TEST_ASSERT_EQUAL_UINT8(0, host.writes.back()[5]);
            feedRadioStatus(device, 901);
            deviceStep(device, transport, host, 1000, maintenanceSafety());
        }
        int mutations = 0;
        for(const auto &frame : host.writes)
            if(frame[2] == 0x2D && frame[5] == 1 && frame[6] == 1) ++mutations;
        TEST_ASSERT_EQUAL_INT(1, mutations);
        if(command) TEST_ASSERT_TRUE(feedDevice(device, reply, 1001));
        else {
            deviceStep(device, transport, host, 1100, maintenanceSafety());
            TEST_ASSERT_TRUE(feedDevice(device,
                makeTextSelectionEntryFrame(1, "Max Power", "250;2000", 1, 1), 1101));
        }
        TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
    }
}

static void test_duplicate_descriptor_cannot_complete_unsent_command()
{
    check_duplicate_descriptor_before_mutation(true);
}

static void test_duplicate_descriptor_cannot_reject_unsent_write()
{
    check_duplicate_descriptor_before_mutation(false);
}

static void test_command_lost_ack_does_not_repeat_start()
{
    for(const char *name : {"Bind", "BLE Joystick", "Enable Rx WiFi"}) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        prepareCommand(device, transport, host, name);
        for(uint32_t now = 1000; now <= 5000; now += 20) deviceStep(device, transport, host, now, maintenanceSafety());
        int starts = 0;
        for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5] == 1 && frame[6] == 1) starts++;
        TEST_ASSERT_EQUAL_INT(1, starts);
        TEST_ASSERT_EQUAL((int)ELRSOperationState::OutcomeUnknown, (int)device.status().state);
    }
}

static void test_command_status_chunks_use_queries_without_resetting_command()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    prepareCommand(device, transport, host, "Bind");
    auto frame = commandEntry("Bind", 2, "Binding receiver, waiting for response");
    std::vector<uint8_t> data(frame.begin() + 7, frame.end() - 1);
    TEST_ASSERT_TRUE(feedDevice(device, makeParameterChunkFrame(1, 1, std::vector<uint8_t>(data.begin(), data.begin() + 18)), 901));
    deviceStep(device, transport, host, 1020, maintenanceSafety());
    TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
    TEST_ASSERT_EQUAL_UINT8(6, host.writes.back()[6]);
    TEST_ASSERT_TRUE(feedDevice(device, makeParameterChunkFrame(1, 0, std::vector<uint8_t>(data.begin() + 18, data.end())), 1021));
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Running, (int)device.status().state);
    TEST_ASSERT_EQUAL_STRING("Binding receiver, waiting for response", device.status().message);
    deviceStep(device, transport, host, 1240, maintenanceSafety());
    TEST_ASSERT_TRUE(feedDevice(device, commandEntry("Bind", 0), 1241));
    TEST_ASSERT_EQUAL_STRING("Command acknowledged; verify receiver link and Model Match", device.status().message);
}

static void test_missing_backpack_command_never_guesses_a_field()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host, 1);
    TEST_ASSERT_FALSE(device.command(0xEE, 2, device.deviceAt(0)->generation, 1, 3));
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_serial_mode_refreshes_sibling_outputs()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto rx = makeDeviceInfoFrame("PWM RX", 4); rx[4] = 0xEC; feedDevice(device, rx, 502);
    TEST_ASSERT_TRUE(device.read(0xEC, 1, device.deviceAt(1)->generation, 2));
    deviceStep(device, transport, host, 600);
    auto value = makeTextSelectionEntryFrame(1, "Output Mode", "50Hz;Serial TX", 0, 1); value[4] = 0xEC;
    feedDevice(device, value, 601);
    auto expected = *device.parameter();
    feedRadioStatus(device, 700, 1);
    TEST_ASSERT_TRUE(device.write(0xEC, 1, expected.generation, expected.value, ELRSParameterValue(9, 1), 3));
    deviceStep(device, transport, host, 800, maintenanceSafety()); feedDevice(device, value, 801);
    deviceStep(device, transport, host, 900, maintenanceSafety());
    deviceStep(device, transport, host, 1000, maintenanceSafety());
    value = makeTextSelectionEntryFrame(1, "Output Mode", "50Hz;Serial TX", 1, 1); value[4] = 0xEC;
    feedDevice(device, value, 1001);
    TEST_ASSERT_NOT_EQUAL(expected.generation, device.deviceAt(1)->generation);
    TEST_ASSERT_FALSE(device.read(0xEC, 2, expected.generation, 4));
}

enum class ReceiverReadback { Verified, InvalidField, InvalidValue, SwappedOptions };

static void checkReceiverAssignment(const char *name, uint8_t type, const char *value, ReceiverReadback expected)
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto rx = makeDeviceInfoFrame("Connected RX", 3); rx[4] = 0xEC; feedDevice(device, rx, 502);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600);
    auto modelData = makeTextSelectionEntryData("Model Match", "Off;On", 1, 1);
    modelData.pop_back();
    const char *unit = " (ID: 7)";
    modelData.insert(modelData.end(), unit, unit + strlen(unit) + 1);
    const auto model = makeParameterChunkFrame(1, 0, modelData);
    feedDevice(device, model, 601);
    TEST_ASSERT_TRUE(device.read(0xEC, 2, device.deviceAt(1)->generation, 3));
    deviceStep(device, transport, host, 700);
    auto info = makeParameterChunkFrame(2, 0, {0, 12, 'M', 'o', 'd', 'e', 'l', ' ', 'I', 'd', 0, '3', 0}); info[4] = 0xEC;
    feedDevice(device, info, 701);
    feedRadioStatus(device, 750, 5);
    TEST_ASSERT_TRUE(device.assignReceiver(0xEC, 7, device.deviceAt(1)->generation, 4));
    deviceStep(device, transport, host, 800, maintenanceSafety());
    if(expected == ReceiverReadback::SwappedOptions) {
        auto swapped = makeTextSelectionEntryFrame(1, "Model Match", "On;Off", 0, 1, unit);
        TEST_ASSERT_FALSE(feedDevice(device, swapped, 801));
        TEST_ASSERT_FALSE(device.busy());
        return;
    }
    feedDevice(device, model, 801);
    deviceStep(device, transport, host, 900, maintenanceSafety());
    TEST_ASSERT_EQUAL_HEX8(0x2D, host.writes.back()[2]);
    TEST_ASSERT_EQUAL_HEX8(0xEE, host.writes.back()[3]);
    TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[5]);
    TEST_ASSERT_EQUAL_UINT8(1, host.writes.back()[6]);
    deviceStep(device, transport, host, 1000, maintenanceSafety());
    TEST_ASSERT_EQUAL_HEX8(0xEC, host.writes.back()[3]);
    TEST_ASSERT_EQUAL_UINT8(2, host.writes.back()[5]);
    std::vector<uint8_t> data = {0, type};
    data.insert(data.end(), name, name + strlen(name) + 1);
    data.insert(data.end(), value, value + strlen(value) + 1);
    info = makeParameterChunkFrame(2, 0, data);
    info[4] = 0xEC;
    feedDevice(device, info, 1001);
    if(expected == ReceiverReadback::Verified) {
        TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
    } else {
        TEST_ASSERT_EQUAL((int)ELRSOperationState::Failed, (int)device.status().state);
        TEST_ASSERT_EQUAL((int)ELRSDeviceError::Rejected, (int)device.status().error);
        TEST_ASSERT_EQUAL(expected == ReceiverReadback::InvalidValue,
                          device.assignReceiver(0xEC, 7, device.deviceAt(1)->generation, 5));
    }
    for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5]) TEST_ASSERT_EQUAL_HEX8(0xEE, frame[3]);
}

static void test_assign_rx_id_does_not_write_info_field()
{
    checkReceiverAssignment("Model Id", 12, "7", ReceiverReadback::Verified);
    checkReceiverAssignment("Model ID", 12, "7", ReceiverReadback::Verified);
}

static void test_receiver_assignment_rejects_repurposed_field()
{
    checkReceiverAssignment("Model Id", 12, "7", ReceiverReadback::SwappedOptions);
    checkReceiverAssignment("Status", 12, "7", ReceiverReadback::InvalidField);
}

static void test_receiver_assignment_rejects_hidden_or_wrong_type()
{
    checkReceiverAssignment("Model Id", 12 | 0x80, "7", ReceiverReadback::InvalidField);
    checkReceiverAssignment("Model Id", 10, "7", ReceiverReadback::InvalidField);
}

static void test_receiver_assignment_requires_matching_numeric_id()
{
    for(const char *value : {"3", "", "7x"})
        checkReceiverAssignment("Model Id", 12, value, ReceiverReadback::InvalidValue);
}

static void test_parameter_parents_detect_cycles_and_reset_on_replacement()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto readFolder = [&](uint8_t field, uint8_t parent, uint32_t now) {
        TEST_ASSERT_TRUE(device.read(0xEE, field, device.deviceAt(0)->generation, now));
        deviceStep(device, transport, host, now);
        feedDevice(device, makeParameterChunkFrame(field, 0, {parent, 11, 'F', 0, 0xff}), now + 1);
    };
    readFolder(1, 2, 600);  // The parent has not been read yet.
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
    readFolder(2, 1, 700);
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Malformed, (int)device.status().error);
    readFolder(2, 0, 800);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
    TEST_ASSERT_TRUE(feedDevice(device, makeDeviceInfoFrame("Replacement TX", 3), 900));
    readFolder(2, 1, 1000);
    TEST_ASSERT_EQUAL((int)ELRSOperationState::Complete, (int)device.status().state);
}

static void test_rx_wifi_requires_connected_receiver()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 2));
    deviceStep(device, transport, host, 600); feedDevice(device, commandEntry("Enable Rx WiFi", 0), 601);
    feedRadioStatus(device, 700, 0);
    TEST_ASSERT_TRUE(device.command(0xEE, 1, device.deviceAt(0)->generation, 1, 3));
    deviceStep(device, transport, host, 800, maintenanceSafety()); feedDevice(device, commandEntry("Enable Rx WiFi", 0), 801);
    deviceStep(device, transport, host, 900, maintenanceSafety());
    TEST_ASSERT_EQUAL((int)ELRSDeviceError::Unsafe, (int)device.status().error);
    TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
}

static void test_receiver_model_field_must_be_rediscovered()
{
    for(bool rediscover : {false, true}) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSDeviceConfig device;
        discoverDevice(device, transport, host);
        auto rx = makeDeviceInfoFrame("Connected RX", 3); rx[4] = 0xEC;
        TEST_ASSERT_TRUE(feedDevice(device, rx, 502));
        TEST_ASSERT_TRUE(device.read(0xEC, 2, device.deviceAt(1)->generation, 2));
        deviceStep(device, transport, host, 600);
        auto info = makeParameterChunkFrame(2, 0, {0, 12, 'M', 'o', 'd', 'e', 'l', ' ', 'I', 'd', 0, '3', 0});
        info[4] = 0xEC;
        TEST_ASSERT_TRUE(feedDevice(device, info, 601));
        if(rediscover) {
            TEST_ASSERT_TRUE(device.discover(3));
            deviceStep(device, transport, host, 700);
            TEST_ASSERT_TRUE(feedDevice(device, makeDeviceInfoFrame("Any ELRS manufacturer", 3), 701));
            deviceStep(device, transport, host, 1201);
        }
        else { rx = makeDeviceInfoFrame("Replacement RX", 3); rx[4] = 0xEC; }
        TEST_ASSERT_TRUE(feedDevice(device, rx, 1202));
        TEST_ASSERT_TRUE(device.read(0xEE, 1, device.deviceAt(0)->generation, 3));
        deviceStep(device, transport, host, 1300);
        TEST_ASSERT_TRUE(feedDevice(device, modelMatchEntry(7), 1301));
        TEST_ASSERT_FALSE(device.assignReceiver(0xEC, 7, device.deviceAt(0)->generation, 4));
        TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x2D));
        // The replacement moved Model Id from field 2 to field 3.
        TEST_ASSERT_TRUE(device.read(0xEC, 3, device.deviceAt(1)->generation, 5));
        deviceStep(device, transport, host, 1400);
        info[5] = 3;
        TEST_ASSERT_TRUE(feedDevice(device, info, 1401));
        TEST_ASSERT_TRUE(device.assignReceiver(0xEC, 7, device.deviceAt(0)->generation, 6));
        deviceStep(device, transport, host, 1500, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, modelMatchEntry(7), 1501));
        feedRadioStatus(device, 1502, 5);
        deviceStep(device, transport, host, 1600, maintenanceSafety());
        deviceStep(device, transport, host, 1700, maintenanceSafety());
        TEST_ASSERT_EQUAL_HEX8(0x2C, host.writes.back()[2]);
        TEST_ASSERT_EQUAL_HEX8(0xEC, host.writes.back()[3]);
        TEST_ASSERT_EQUAL_UINT8(3, host.writes.back()[5]);
    }
}

static std::vector<uint8_t> rxNumber(uint8_t field, const char *name, uint8_t value, uint8_t minimum, uint8_t maximum)
{
    std::vector<uint8_t> data = {0, 0};
    data.insert(data.end(), name, name + strlen(name) + 1);
    data.insert(data.end(), {value, minimum, maximum, 0, 0});
    auto frame = makeParameterChunkFrame(field, 0, data); frame[4] = 0xEC;
    return frame;
}

static void test_pwm_capture_sweeps_each_pin_and_restores_cursor()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSDeviceConfig device;
    discoverDevice(device, transport, host);
    auto rx = makeDeviceInfoFrame("PWM RX", 4); rx[4] = 0xEC; feedDevice(device, rx, 502);
    uint8_t cursor = 1;
    uint32_t now = 600, operation = 2;
    int inputs[2] = {}, modes[2] = {}, inversions[2] = {};
    auto read = [&](uint8_t field, const char *name, uint8_t value, uint8_t minimum, uint8_t maximum) {
        TEST_ASSERT_TRUE(device.read(0xEC, field, device.deviceAt(1)->generation, operation++));
        deviceStep(device, transport, host, now, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, rxNumber(field, name, value, minimum, maximum), now + 1));
        now += 120;
    };
    auto select = [&](uint8_t target) {
        read(1, "Output Ch", cursor, 1, 2);
        auto expected = *device.parameter();
        feedRadioStatus(device, now, 1);
        TEST_ASSERT_TRUE(device.write(0xEC, 1, expected.generation, expected.value, ELRSParameterValue(0, target), operation++));
        deviceStep(device, transport, host, now, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, rxNumber(1, "Output Ch", cursor, 1, 2), now + 1));
        now += 120;
        deviceStep(device, transport, host, now, maintenanceSafety());
        TEST_ASSERT_EQUAL_UINT8(target, host.writes.back()[6]);
        cursor = target;
        now += 120;
        deviceStep(device, transport, host, now, maintenanceSafety());
        TEST_ASSERT_TRUE(feedDevice(device, rxNumber(1, "Output Ch", cursor, 1, 2), now + 1));
        now += 120;
    };
    for(uint8_t pin = 1; pin <= 2; pin++) {
        if(cursor != pin) select(pin);
        read(2, "Input Ch", pin == 1 ? 5 : 9, 1, 16);
        inputs[pin - 1] = device.parameter()->value.raw;
        TEST_ASSERT_TRUE(device.read(0xEC, 3, device.deviceAt(1)->generation, operation++));
        deviceStep(device, transport, host, now, maintenanceSafety());
        auto mode = makeTextSelectionEntryFrame(3, "Output Mode", "50Hz;Serial TX", pin - 1, 1); mode[4] = 0xEC;
        TEST_ASSERT_TRUE(feedDevice(device, mode, now + 1));
        modes[pin - 1] = device.parameter()->value.raw;
        now += 120;
        read(4, "Invert", pin - 1, 0, 1);
        inversions[pin - 1] = device.parameter()->value.raw;
    }
    select(1);
    TEST_ASSERT_EQUAL_INT(5, inputs[0]); TEST_ASSERT_EQUAL_INT(9, inputs[1]);
    TEST_ASSERT_EQUAL_INT(0, modes[0]); TEST_ASSERT_EQUAL_INT(1, modes[1]);
    TEST_ASSERT_EQUAL_INT(0, inversions[0]); TEST_ASSERT_EQUAL_INT(1, inversions[1]);
    TEST_ASSERT_EQUAL_UINT8(1, cursor);
}

static void driveModuleReplies(ELRSCrsfCore &core, FakeHost &host, uint8_t values[3], uint32_t origin = 0,
                               uint32_t first = 0, uint32_t last = 5000, const char *powerOptions = "10;25;100;250;500;1000")
{
    const char *names[] = {"Telem Ratio", "Max Power", "Dynamic"};
    const char *options[] = {"Std;1:2;1:4;1:8;Off", powerOptions, "Off;Dyn;AUX9"};
    uint8_t powerMaximum = 0;
    for(const char *text = powerOptions; *text; text++) if(*text == ';') powerMaximum++;
    size_t handled = host.writes.size();
    for(uint32_t elapsed = first; elapsed <= last; elapsed += 20) {
        loopAt(core, host, (uint32_t)(origin + elapsed), elapsed * 1000);
        while(handled < host.writes.size()) {
            const auto frame = host.writes[handled++];
            if(frame[2] == 0x28) host.queueFrame(makeDeviceInfoFrame("Another ELRS vendor", 4));
            else if(frame[2] == 0x2C && frame[5] == 4) host.queueFrame(modelMatchEntry(0, 4));
            else if(frame[2] == 0x2C && frame[5] >= 1 && frame[5] <= 3) {
                auto data = makeTextSelectionEntryData(names[frame[5] - 1], options[frame[5] - 1],
                    values[frame[5] - 1], frame[5] == 1 ? 4 : frame[5] == 2 ? powerMaximum : 2);
                if(frame[5] == 2) { data.pop_back(); data.insert(data.end(), {'m', 'W', 0}); }
                host.queueFrame(makeParameterChunkFrame(frame[5], 0, data));
            }
            else if(frame[2] == 0x2D && frame[5] == 0)
                host.queueFrame(makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE, {0, 0, 10, 0, 0}));
            else if(frame[2] == 0x2D && frame[5] <= 3) values[frame[5] - 1] = frame[6];
        }
    }
}

static void test_module_settings_are_discovered_and_written()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.transport.packetRateHz = 50;
    strcpy(config.radio.telemetry, "1:4");
    strcpy(config.radio.maxPower.label, "500");
    strcpy(config.radio.dynamic, "Dyn");

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    uint8_t values[3] = {0, 3, 0};
    driveModuleReplies(core, host, values);
    TEST_ASSERT_EQUAL_UINT8(2, values[0]);
    TEST_ASSERT_EQUAL_UINT8(4, values[1]);
    TEST_ASSERT_EQUAL_UINT8(1, values[2]);
    int writes = 0;
    for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5]) {
        TEST_ASSERT_EQUAL_UINT8(++writes, frame[5]);
        TEST_ASSERT_EQUAL_HEX8(0xEF, frame[4]);
    }
    TEST_ASSERT_EQUAL_INT(3, writes);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
}

static void test_startup_never_guesses_a_paired_band_power()
{
    FakeHost host;
    ELRSCrsfCore core;
    auto config = defaultConfig();
    strcpy(config.radio.maxPower.label, "1000");
    beginAt(core, host, config, 0, 0);
    uint8_t values[3] = {0, 0, 0};
    driveModuleReplies(core, host, values, 0, 0, 5000, "10/10;25/1000");
    TEST_ASSERT_EQUAL_UINT8(0, values[1]);
    for(const auto &frame : host.writes) if(frame[2] == 0x2D) TEST_ASSERT_EQUAL_UINT8(0, frame[5]);
}

static void test_verified_manual_preferences_do_not_restart_configuration()
{
    FakeHost host;ELRSCrsfCore core;beginAt(core,host,defaultConfig(),0,0);
    ELRSRadioPreferences preferences;preferences.modelId=12;
    TEST_ASSERT_TRUE(core.setRadioPreferences(preferences,0,false,false));
    for(uint32_t now=0;now<5000;now+=20)loopAt(core,host,now,now*1000);
    TEST_ASSERT_EQUAL_UINT32(0,core.deviceConfig().status().id);
}

static void test_manual_maintenance_suspends_automatic_configuration()
{
    FakeHost host;ELRSCrsfCore core;beginAt(core,host,defaultConfig(),0,0);core.setDeviceConfigAccess(true,false);
    size_t handled=0;
    for(uint32_t now=0;now<5000;now+=20){loopAt(core,host,now,now*1000);while(handled<host.writes.size()){auto frame=host.writes[handled++];if(frame[2]==0x28)host.queueFrame(makeDeviceInfoFrame("ELRS",3));}}
    for(const auto &frame:host.writes)TEST_ASSERT_NOT_EQUAL(0x2C,frame[2]);
}

static void test_new_preferences_replace_pending_preferences()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    ELRSRadioPreferences preferences;
    preferences.modelId = 7;
    strcpy(preferences.maxPower.label, "2000");
    TEST_ASSERT_TRUE(core.setRadioPreferences(preferences, 0));
    preferences = ELRSRadioPreferences{}; preferences.modelId = 7;
    TEST_ASSERT_TRUE(core.setRadioPreferences(preferences, 0));
    uint8_t power = 0;
    size_t handled = 0;
    for(uint32_t now = 0; now <= 5000; now += 20) {
        loopAt(core, host, now, now * 1000);
        while(handled < host.writes.size()) {
            auto frame = host.writes[handled++];
            if(frame[2] == 0x28) host.queueFrame(makeDeviceInfoFrame("ELRS multi-band", 4));
            else if(frame[2] == 0x2D && !frame[5]) host.queueFrame(makeExtendedFrame(0xEE, 0x2E, 0xEA, 0xEE, {0, 0, 10, 0, 0}));
            else if(frame[2] == 0x2D && frame[5] == 3) power = frame[6];
            else if(frame[2] == 0x2C) {
                if(frame[5] == 1) host.queueFrame(modelMatchEntry(7));
                else if(frame[5] == 2) host.queueFrame(makeTextSelectionEntryFrame(2, "Telem Ratio", "Std;Off", 0, 1));
                else if(frame[5] == 4) host.queueFrame(makeTextSelectionEntryFrame(4, "Dynamic", "Off;Dyn", 0, 1));
                else if(frame[5] == 3) {
                    auto data = makeTextSelectionEntryData("Max Power", "250;2000", power, 1);
                    data.pop_back(); data.insert(data.end(), {'m', 'W', 0});
                    host.queueFrame(makeParameterChunkFrame(3, 0, data));
                }
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT8(0, power);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
}

static void test_module_settings_retry_without_blocking_rc_output()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));

    loopAt(core, host, 1600, 1600000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));

    loopAt(core, host, 11600, 11600000);
    loopAt(core, host, 11620, 11620000);
    loopAt(core, host, 11640, 11640000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, countWrittenFrameType(host, 0x28), writtenFrameTypes(host).c_str());
    TEST_ASSERT_GREATER_THAN_INT(2, countWrittenFrameType(host, 0x16));
}

static void test_unanswered_module_probes_stop_until_reconnect_or_save()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    for(unsigned long now = 0; now <= 60000; now += 20) loopAt(core, host, now, now * 1000UL);
    TEST_ASSERT_EQUAL_INT(3, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_GREATER_THAN_INT(2900, countWrittenFrameType(host, 0x16));
    host.queueFrame(makeFrame(0x3A, std::vector<uint8_t>{0xEA, 0xEE}));
    loopAt(core, host, 61000, 61000000);
    loopAt(core, host, 61200, 61200000);
    loopAt(core, host, 61220, 61220000);
    TEST_ASSERT_EQUAL_INT(4, countWrittenFrameType(host, 0x28));
    host.queueFrame(makeDeviceInfoFrame("ELRS", 0));
    loopAt(core, host, 61240, 61240000);
    loopAt(core, host, 64000, 64000000); // Completed session must still notice link loss.
    host.queueFrame(makeFrame(0x3A, std::vector<uint8_t>{0xEA, 0xEE}));
    loopAt(core, host, 65000, 65000000);
    loopAt(core, host, 65200, 65200000);
    loopAt(core, host, 65220, 65220000);
    TEST_ASSERT_EQUAL_INT(5, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_TRUE(core.setRadioPreferences(ELRSRadioPreferences{}, 66000));
    loopAt(core, host, 67000, 67000000);
    loopAt(core, host, 67020, 67020000);
    TEST_ASSERT_EQUAL_INT(6, countWrittenFrameType(host, 0x28));
}

static void test_module_settings_request_remaining_chunks_before_advancing_field()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    std::vector<uint8_t> field1;
    std::vector<uint8_t> chunk0;
    std::vector<uint8_t> chunk1;
    const std::vector<uint8_t> *frame = NULL;

    config.transport.packetRateHz = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);

    host.queueFrame(makeDeviceInfoFrame("ExpressLRS TX", 2));
    loopAt(core, host, 1030, 1030000);

    loopAt(core, host, 1120, 1120000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x2C));
    frame = findWrittenFrameType(host, 0x2C, 0);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(0, (*frame)[6]);

    field1 = makeTextSelectionEntryData("Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4);
    chunk0.assign(field1.begin(), field1.begin() + (field1.size() / 2));
    chunk1.assign(field1.begin() + (field1.size() / 2), field1.end());
    host.queueFrame(makeParameterChunkFrame(1, 1, chunk0));
    loopAt(core, host, 1130, 1130000);

    loopAt(core, host, 1230, 1230000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, countWrittenFrameType(host, 0x2C), writtenFrameTypes(host).c_str());
    frame = findWrittenFrameType(host, 0x2C, 1);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[6]);

    host.queueFrame(makeParameterChunkFrame(1, 0, chunk1));
    loopAt(core, host, 1240, 1240000);

    loopAt(core, host, 1340, 1340000);
    TEST_ASSERT_EQUAL_INT(3, countWrittenFrameType(host, 0x2C));
    frame = findWrittenFrameType(host, 0x2C, 2);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(2, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(0, (*frame)[6]);
}

static void test_module_settings_retry_timed_out_chunk_before_scan_backoff()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    std::vector<uint8_t> field1;
    std::vector<uint8_t> chunk0;
    std::vector<uint8_t> chunk1;
    std::vector<uint8_t> chunk2;
    const std::vector<uint8_t> *frame = NULL;
    const size_t splitA = 18;
    const size_t splitB = 36;

    config.transport.packetRateHz = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);

    host.queueFrame(makeDeviceInfoFrame("ExpressLRS TX", 1));
    loopAt(core, host, 1030, 1030000);

    loopAt(core, host, 1120, 1120000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x2C));

    field1 = makeTextSelectionEntryData("Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4);
    chunk0.assign(field1.begin(), field1.begin() + splitA);
    chunk1.assign(field1.begin() + splitA, field1.begin() + splitB);
    chunk2.assign(field1.begin() + splitB, field1.end());

    host.queueFrame(makeParameterChunkFrame(1, 2, chunk0));
    loopAt(core, host, 1130, 1130000);

    loopAt(core, host, 1230, 1230000);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x2C));
    frame = findWrittenFrameType(host, 0x2C, 1);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[6]);

    loopAt(core, host, 1740, 1740000);
    loopAt(core, host, 1760, 1760000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, countWrittenFrameType(host, 0x2C), writtenFrameTypes(host).c_str());
    frame = findWrittenFrameType(host, 0x2C, 2);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[6]);

    host.queueFrame(makeParameterChunkFrame(1, 1, chunk1));
    loopAt(core, host, 1770, 1770000);

    loopAt(core, host, 1880, 1880000);
    TEST_ASSERT_EQUAL_INT(4, countWrittenFrameType(host, 0x2C));
    frame = findWrittenFrameType(host, 0x2C, 3);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_UINT8(1, (*frame)[5]);
    TEST_ASSERT_EQUAL_UINT8(2, (*frame)[6]);

    host.queueFrame(makeParameterChunkFrame(1, 0, chunk2));
    loopAt(core, host, 1890, 1890000);
    loopAt(core, host, 1990, 1990000);

    TEST_ASSERT_FALSE(logsContain(host, "parameter scan timed out"));
}

static void moduleTimerLoopAt(ELRSCrsfCore &core, FakeHost &host, uint32_t start, uint32_t elapsed)
{
    loopAt(core, host, (uint32_t)(start + elapsed), elapsed * 1000UL);
}

static void test_module_start_and_save_delay_survive_millis_rollover()
{
    for(uint32_t start : {(uint32_t)0xffffff00UL, (uint32_t)(0UL - 1000UL)}) {
        for(bool save : {false, true}) {
            FakeHost host;
            ELRSCrsfCore core;
            const ELRSCrsfCoreConfig config = defaultConfig();
            beginAt(core, host, config, save ? 0 : start, 0);
            if(save) TEST_ASSERT_TRUE(core.setRadioPreferences(config.radio, start));
            moduleTimerLoopAt(core, host, start, 20);
            moduleTimerLoopAt(core, host, start, 980);
            TEST_ASSERT_EQUAL_INT(0, countWrittenFrameType(host, 0x28));
            TEST_ASSERT_FALSE(logsContain(host, "probing module settings"));
            moduleTimerLoopAt(core, host, start, 1000);
            TEST_ASSERT_TRUE(logsContain(host, "probing module settings"));
            moduleTimerLoopAt(core, host, start, 1020);
            TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
        }
    }
}

static void test_module_probe_zero_deadline_still_retries_after_500ms()
{
    FakeHost host;
    ELRSCrsfCore core;
    const uint32_t start = 0UL - 1500UL;
    beginAt(core, host, defaultConfig(), start, 0);
    moduleTimerLoopAt(core, host, start, 1000); // Probe deadline is exactly zero.
    moduleTimerLoopAt(core, host, start, 1020);
    moduleTimerLoopAt(core, host, start, 1499);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    moduleTimerLoopAt(core, host, start, 1500);
    moduleTimerLoopAt(core, host, start, 2480);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    moduleTimerLoopAt(core, host, start, 2500);
    moduleTimerLoopAt(core, host, start, 2520);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_FALSE(logsContain(host, "module settings probe timed out"));
}

static void test_module_parameter_zero_deadline_still_retries_after_500ms()
{
    FakeHost host;
    ELRSCrsfCore core;
    const uint32_t start = 0UL - 1620UL;
    beginAt(core, host, defaultConfig(), start, 0);
    moduleTimerLoopAt(core, host, start, 1000);
    moduleTimerLoopAt(core, host, start, 1020);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 1));
    moduleTimerLoopAt(core, host, start, 1040);
    moduleTimerLoopAt(core, host, start, 1120); // Actual transmission + 500ms wraps to zero.
    moduleTimerLoopAt(core, host, start, 1619);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x2C));
    moduleTimerLoopAt(core, host, start, 1620);
    moduleTimerLoopAt(core, host, start, 1640);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x2C));
    const std::vector<uint8_t> *retry = findWrittenFrameType(host, 0x2C, 1);
    TEST_ASSERT_EQUAL_UINT8(1, (*retry)[5]);
    TEST_ASSERT_EQUAL_UINT8(0, (*retry)[6]);
    TEST_ASSERT_FALSE(logsContain(host, "parameter scan timed out"));
}

static void test_module_write_delay_survives_zero_deadline()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    strcpy(config.radio.telemetry, "1:4");
    const uint32_t start = 0UL - 1740UL;
    beginAt(core, host, config, start, 0);
    uint8_t values[3] = {0, 3, 0};
    driveModuleReplies(core, host, values, start);
    TEST_ASSERT_EQUAL_UINT8(2, values[0]);
    int writes = 0;
    for(const auto &frame : host.writes) if(frame[2] == 0x2D && frame[5]) writes++;
    TEST_ASSERT_EQUAL_INT(1, writes);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
}

static void test_module_settings_ignore_duplicate_chunk_after_retry()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.transport.packetRateHz = 50;
    strcpy(config.radio.telemetry, "1:4");
    beginAt(core, host, config, 0, 0);
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 4));
    loopAt(core, host, 1030, 1030000);
    loopAt(core, host, 1120, 1120000);
    loopAt(core, host, 1620, 1620000);
    loopAt(core, host, 1640, 1640000);
    loopAt(core, host, 1650, 1650000);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_EQUAL_UINT8(0, (*findWrittenFrameType(host, 0x2C, 1))[6]);

    const std::vector<uint8_t> data = makeTextSelectionEntryData("Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4);
    const std::vector<uint8_t> first(data.begin(), data.begin() + data.size() / 2);
    const std::vector<uint8_t> last(data.begin() + data.size() / 2, data.end());
    host.queueFrame(makeParameterChunkFrame(1, 1, first));
    loopAt(core, host, 1651, 1651000);
    host.queueFrame(makeParameterChunkFrame(1, 1, first));
    loopAt(core, host, 1652, 1652000);
    loopAt(core, host, 1720, 1720000);
    loopAt(core, host, 1740, 1740000);
    TEST_ASSERT_EQUAL_INT(3, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_EQUAL_UINT8(1, (*findWrittenFrameType(host, 0x2C, 2))[6]);
    host.queueFrame(makeParameterChunkFrame(1, 0, last));
    loopAt(core, host, 1741, 1741000);
    uint8_t values[3] = {0, 3, 0};
    driveModuleReplies(core, host, values, 0, 1760, 4000);
    TEST_ASSERT_EQUAL_UINT8(2, values[0]);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
}

static void test_module_settings_preserve_chunks_when_retry_read_is_still_queued()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.transport.packetRateHz = 50;
    strcpy(config.radio.telemetry, "1:4");
    beginAt(core, host, config, 0, 0);
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 4));
    loopAt(core, host, 1030, 1030000);
    loopAt(core, host, 1120, 1120000);
    loopAt(core, host, 1620, 1620000); // Timeout starts at the actual 1120ms transmission.
    const std::vector<uint8_t> data = makeTextSelectionEntryData("Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4);
    const std::vector<uint8_t> first(data.begin(), data.begin() + 18);
    const std::vector<uint8_t> middle(data.begin() + 18, data.begin() + 30);
    const std::vector<uint8_t> last(data.begin() + 30, data.end());
    host.queueFrame(makeParameterChunkFrame(1, 2, first));
    loopAt(core, host, 1621, 1621000); // This late response cancels the unsent retry.
    host.queueFrame(makeParameterChunkFrame(1, 2, first));
    loopAt(core, host, 1622, 1622000);
    loopAt(core, host, 1640, 1640000);
    host.queueFrame(makeParameterChunkFrame(1, 2, first));
    loopAt(core, host, 1641, 1641000);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_EQUAL_UINT8(1, (*findWrittenFrameType(host, 0x2C, 1))[6]);

    // Skipping a chunk, an increased remaining count, and another field cannot alter progress.
    host.queueFrame(makeParameterChunkFrame(1, 0, last));
    host.queueFrame(makeParameterChunkFrame(1, 3, first));
    host.queueFrame(makeParameterChunkFrame(2, 1, middle));
    loopAt(core, host, 1650, 1650000);
    TEST_ASSERT_EQUAL_INT(2, countWrittenFrameType(host, 0x2C));
    loopAt(core, host, 2150, 2150000);
    loopAt(core, host, 2170, 2170000);
    TEST_ASSERT_EQUAL_INT(3, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_EQUAL_UINT8(1, (*findWrittenFrameType(host, 0x2C, 2))[6]);
    host.queueFrame(makeParameterChunkFrame(1, 1, middle));
    loopAt(core, host, 2171, 2171000);
    host.queueFrame(makeParameterChunkFrame(1, 2, first));
    host.queueFrame(makeParameterChunkFrame(1, 1, middle));
    loopAt(core, host, 2172, 2172000);
    loopAt(core, host, 2270, 2270000);
    TEST_ASSERT_EQUAL_INT(4, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_EQUAL_UINT8(2, (*findWrittenFrameType(host, 0x2C, 3))[6]);
    host.queueFrame(makeParameterChunkFrame(1, 0, last));
    loopAt(core, host, 2271, 2271000);
    uint8_t values[3] = {0, 3, 0};
    driveModuleReplies(core, host, values, 0, 2280, 4500);
    TEST_ASSERT_EQUAL_UINT8(2, values[0]);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
    TEST_ASSERT_FALSE(logsContain(host, "parameter scan timed out"));
}

static void test_module_settings_retry_probe_before_long_backoff()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));

    loopAt(core, host, 1700, 1700000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));

    loopAt(core, host, 2800, 2800000);
    loopAt(core, host, 2820, 2820000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, countWrittenFrameType(host, 0x28), writtenFrameTypes(host).c_str());
    TEST_ASSERT_FALSE(logsContain(host, "module settings probe timed out"));
}

static void test_module_probe_does_not_lower_configured_500hz_runtime_rate()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 500;
    config.transport.replyTimeoutMs = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);
    TEST_ASSERT_EQUAL_UINT16(500, statusOf(core).packetRateHz);

    loopAt(core, host, 1700, 1700000);
    loopAt(core, host, 2800, 2800000);
    loopAt(core, host, 2820, 2820000);
    loopAt(core, host, 3900, 3900000);
    loopAt(core, host, 3920, 3920000);
    loopAt(core, host, 5000, 5000000);
    loopAt(core, host, 5020, 5020000);
    loopAt(core, host, 5600, 5600000);

    TEST_ASSERT_EQUAL_UINT16(500, statusOf(core).packetRateHz);
    TEST_ASSERT_FALSE(logsContain(host, "switching module probe packet rate"));
    TEST_ASSERT_TRUE(logsContain(host, "ELRS/CRSF: module settings probe timed out"));
}

static void test_bootstrap_probe_waits_long_enough_for_late_first_module_reply()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 500;
    config.transport.replyTimeoutMs = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));

    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1002, 1002000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));

    loopAt(core, host, 1055, 1055000);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, countWrittenFrameType(host, 0x16), writtenFrameTypes(host).c_str());

    host.queueFrame(makeFrame(0x3A, std::vector<uint8_t>{ 0xEA, 0xEE, 0x10, 0x00, 0x00, 0x9C, 0x40, 0xFF, 0xFF, 0xFC, 0x18 }));
    loopAt(core, host, 1060, 1060000);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_EQUAL_UINT32(0, statusOf(core).lastReplyTimeoutAt);
}

static void test_module_settings_apply_after_targets_are_found_without_full_scan()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 50;
    strcpy(config.radio.telemetry, "Std");
    strcpy(config.radio.maxPower.label, "100");
    strcpy(config.radio.dynamic, "Off");

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);

    host.queueFrame(makeDeviceInfoFrame("RM Ranger Micro", 33));
    loopAt(core, host, 1030, 1030000);

    loopAt(core, host, 1120, 1120000);
    host.queueFrame(makeTextSelectionEntryFrame(1, "Packet Rate", "50Hz;250Hz;500Hz", 0, 2));
    loopAt(core, host, 1130, 1130000);

    loopAt(core, host, 1230, 1230000);
    host.queueFrame(makeTextSelectionEntryFrame(2, "Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4));
    loopAt(core, host, 1240, 1240000);

    loopAt(core, host, 1340, 1340000);
    host.queueFrame(makeTextSelectionEntryFrame(3, "Switch Mode", "Wide;Hybrid", 0, 1));
    loopAt(core, host, 1350, 1350000);

    loopAt(core, host, 1450, 1450000);
    host.queueFrame(makeTextSelectionEntryFrame(4, "Link Mode", "Normal", 0, 0));
    loopAt(core, host, 1460, 1460000);

    loopAt(core, host, 1560, 1560000);
    host.queueFrame(modelMatchEntry(0, 5));
    loopAt(core, host, 1570, 1570000);

    loopAt(core, host, 1670, 1670000);
    host.queueFrame(makeParameterEntryFrame(6, "TX Power (100mW)", 0x0B));
    loopAt(core, host, 1680, 1680000);

    loopAt(core, host, 1780, 1780000);
    host.queueFrame(makeTextSelectionEntryFrame(7, "Max Power", "25;50;100;250;500;1000", 2, 5, "mW"));
    loopAt(core, host, 1790, 1790000);

    loopAt(core, host, 1890, 1890000);
    host.queueFrame(makeTextSelectionEntryFrame(8, "Dynamic", "Off;On", 0, 1));
    loopAt(core, host, 1900, 1900000);

    loopAt(core, host, 2100, 2100000);
    loopAt(core, host, 2110, 2110000);
    loopAt(core, host, 2120, 2120000);
    loopAt(core, host, 2130, 2130000);

    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
    TEST_ASSERT_FALSE(logsContain(host, "parameter scan timed out"));
}

static void test_module_settings_do_not_write_packet_rate_target_or_change_transport_rate()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    const std::vector<uint8_t> *frame = NULL;

    config.transport.packetRateHz = 500;
    strcpy(config.radio.telemetry, "Std");
    strcpy(config.radio.maxPower.label, "100");
    strcpy(config.radio.dynamic, "Off");

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    loopAt(core, host, 1020, 1020000);

    host.queueFrame(makeDeviceInfoFrame("RM Ranger Micro", 33));
    loopAt(core, host, 1030, 1030000);

    loopAt(core, host, 1130, 1130000);
    host.queueFrame(makeTextSelectionEntryFrame(1, "Packet Rate", "50Hz;250Hz;500Hz", 1, 2));
    loopAt(core, host, 1140, 1140000);

    loopAt(core, host, 1240, 1240000);
    host.queueFrame(makeTextSelectionEntryFrame(2, "Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4));
    loopAt(core, host, 1250, 1250000);

    loopAt(core, host, 1350, 1350000);
    host.queueFrame(makeTextSelectionEntryFrame(3, "Switch Mode", "Wide;Hybrid", 0, 1));
    loopAt(core, host, 1360, 1360000);

    loopAt(core, host, 1460, 1460000);
    host.queueFrame(makeTextSelectionEntryFrame(4, "Link Mode", "Normal", 0, 0));
    loopAt(core, host, 1470, 1470000);

    loopAt(core, host, 1570, 1570000);
    host.queueFrame(modelMatchEntry(0, 5));
    loopAt(core, host, 1580, 1580000);

    loopAt(core, host, 1680, 1680000);
    host.queueFrame(makeParameterEntryFrame(6, "TX Power (100mW)", 0x0B));
    loopAt(core, host, 1690, 1690000);

    loopAt(core, host, 1790, 1790000);
    host.queueFrame(makeTextSelectionEntryFrame(7, "Max Power", "25;50;100;250;500;1000", 2, 5, "mW"));
    loopAt(core, host, 1800, 1800000);

    loopAt(core, host, 1900, 1900000);
    host.queueFrame(makeTextSelectionEntryFrame(8, "Dynamic", "Off;On", 0, 1));
    loopAt(core, host, 1910, 1910000);

    loopAt(core, host, 2110, 2110000);
    frame = findWrittenFrameType(host, 0x2D, 0);
    TEST_ASSERT_NULL_MESSAGE(frame, "Packet Rate must not be written through the module config menu");
    TEST_ASSERT_FALSE(logsContain(host, "applying module setting 'Packet Rate'"));

    loopAt(core, host, 2120, 2120000);
    loopAt(core, host, 2130, 2130000);
    loopAt(core, host, 2140, 2140000);
    loopAt(core, host, 2150, 2150000);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
    TEST_ASSERT_EQUAL_UINT16(500, statusOf(core).packetRateHz);
}

static void test_module_ping_keeps_rc_running_while_waiting_for_settings()
{
    for(uint16_t rate : {50, 250, 500}) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.transport.packetRateHz = rate;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
        const unsigned long interval = 1000 / rate;
        loopAt(core, host, 1000, 1000000);
        loopAt(core, host, 1000 + interval, (1000 + interval) * 1000UL);
        TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
        int rcCount = countWrittenFrameType(host, 0x16);
        for(unsigned long now = 1000 + 2 * interval; now < 1250; now += interval) {
            host.axes[AXIS_THROTTLE] = 1500;
            loopAt(core, host, now, now * 1000UL);
            TEST_ASSERT_EQUAL_INT(++rcCount, countWrittenFrameType(host, 0x16));
            TEST_ASSERT_FALSE(host.driverEnabled);
        }
        TEST_ASSERT_NOT_EQUAL(992, core.channelAt(2));
    }
}


class TransportReplySink : public ELRSCrsfTransportSink {
    public:
        std::vector<std::vector<uint8_t>> payloads;
        bool onCrsfFrame(uint8_t, uint8_t type, const uint8_t *payload, size_t length, unsigned long) override {
            TEST_ASSERT_EQUAL_HEX8(0x2B, type);
            payloads.emplace_back(payload, payload + length);
            return false;
        }
};

class PreWriteRxHost : public FakeHost {
    public:
        std::vector<uint8_t> beforeWrite;
        void setDriverEnabled(bool enabled) override {
            FakeHost::setDriverEnabled(enabled);
            if(enabled && !beforeWrite.empty()) {
                queueFrame(beforeWrite);
                beforeWrite.clear();
            }
        }
};

static void check_split_receiver_reply_echo(int echoMode, bool echoInPayload = false)
{
    PreWriteRxHost host;
    ELRSCrsfTransport transport;
    TransportReplySink sink;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 250;
    transport.setSink(&sink);
    beginAt(transport, host, config, 0, 0);
    transportAt(transport, host, 0, 0);
    std::vector<uint8_t> payload(60, 'a');
    payload[0] = 0xEA; payload[1] = 0xEC; payload[2] = 1;
    payload[3] = 0; payload[4] = 0; payload[5] = 9;
    auto reply = makeFrame(0x2B, payload);
    reply[0] = 0xEA;
    if(echoInPayload) {
        std::copy(host.writes[0].begin(), host.writes[0].end(), reply.begin() + 34);
        reply.back() = ELRSCrsfTransport::crc8D5(reply.data() + 2, reply.size() - 3);
        payload.assign(reply.begin() + 3, reply.end() - 1);
    }
    host.queueFrame(std::vector<uint8_t>(reply.begin(), reply.begin() + 34));
    transportAt(transport, host, 1, 1000);
    TEST_ASSERT_TRUE(sink.payloads.empty());
    TEST_ASSERT_FALSE(transport.status().everReplied);
    if(echoMode == 4) {
        uint16_t channels[16] = {};
        channels[0] = 1200;
        transport.setChannels(channels);
    }
    if(echoMode == 5 || echoMode == 6) {
        const std::vector<uint8_t> requestPayload = echoMode == 6 ? std::vector<uint8_t>(58, 'a') : std::vector<uint8_t>{1, 0};
        auto request = makeExtendedFrame(0xC8, 0x2C, 0xEC, 0xEA, requestPayload);
        TEST_ASSERT_TRUE(transport.queueServiceFrame(request.data(), request.size()));
    }
    if(echoMode == 7) host.beforeWrite.assign(reply.begin() + 34, reply.begin() + 38);
    host.loopbackWriteToRx = echoMode == 1 || echoMode == 5 || echoMode == 6 || echoMode == 7;
    if(echoMode == 3)
        host.rxAppendAfterWrite.assign(host.writes[0].begin(), host.writes[0].begin() + 10);
    transportAt(transport, host, 4, 4000);
    host.loopbackWriteToRx = false;
    if(echoMode == 2) host.queueFrame(host.writes.back());
    if(echoMode == 4) host.queueFrame(host.writes.front());
    if(echoMode == 3) {
        transportAt(transport, host, 4, 4500);
        host.queueFrame(std::vector<uint8_t>(host.writes.back().begin() + 10, host.writes.back().end()));
        transportAt(transport, host, 4, 4700);
    }
    host.queueFrame(std::vector<uint8_t>(reply.begin() + (echoMode == 7 ? 38 : 34), reply.end()));
    transportAt(transport, host, 5, 5000);
    transportAt(transport, host, 5, 5500);
    TEST_ASSERT_EQUAL_UINT32(1, sink.payloads.size());
    TEST_ASSERT_EQUAL_UINT32(payload.size(), sink.payloads[0].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload.data(), sink.payloads[0].data(), payload.size());
    TEST_ASSERT_TRUE(transport.status().lastRawFrame.crcValid);
    TEST_ASSERT_TRUE(transport.status().everReplied);
    TEST_ASSERT_EQUAL_UINT32(2, host.writes.size());
    TEST_ASSERT_EQUAL_UINT32(0, host.txStarts[0]);
    TEST_ASSERT_EQUAL_UINT32(4000, host.txStarts[1]);
}

static void test_split_receiver_reply_survives_synchronous_rc_echo() { check_split_receiver_reply_echo(1); }
static void test_split_receiver_reply_survives_delayed_rc_echo() { check_split_receiver_reply_echo(2); }
static void test_split_receiver_reply_survives_fragmented_rc_echo() { check_split_receiver_reply_echo(3); }
static void test_split_receiver_reply_survives_previous_rc_echo() { check_split_receiver_reply_echo(4); }
static void test_split_receiver_reply_survives_service_echo() { check_split_receiver_reply_echo(5); }
static void test_split_receiver_reply_survives_maximum_service_echo() { check_split_receiver_reply_echo(6); }
static void test_split_receiver_reply_keeps_bytes_received_before_write() { check_split_receiver_reply_echo(7); }
static void test_split_receiver_reply_without_echo_is_unchanged() { check_split_receiver_reply_echo(0); }
static void test_valid_receiver_payload_at_tx_boundary_is_not_stripped() { check_split_receiver_reply_echo(0, true); }


static void check_receiver_reply_across_multiple_echo_slots(int chunkSize)
{
    FakeHost host;
    ELRSCrsfTransport transport;
    TransportReplySink sink;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 250;
    transport.setSink(&sink);
    beginAt(transport, host, config, 0, 0);
    transportAt(transport, host, 0, 0);
    std::vector<uint8_t> payload(60, 'a');
    payload[0] = 0xEA; payload[1] = 0xEC; payload[2] = 1;
    payload[3] = 0; payload[4] = 0; payload[5] = 9;
    auto reply = makeFrame(0x2B, payload);
    reply[0] = 0xEA;
    int slot = 0;
    for(size_t start = 0; start < reply.size(); start += chunkSize, slot++) {
        const size_t end = std::min(start + chunkSize, reply.size());
        host.queueFrame(std::vector<uint8_t>(reply.begin() + start, reply.begin() + end));
        transportAt(transport, host, 1 + slot * 4, 1000 + slot * 4000);
        if(end < reply.size()) {
            TEST_ASSERT_TRUE(sink.payloads.empty());
            TEST_ASSERT_FALSE(transport.status().everReplied);
            host.loopbackWriteToRx = true;
            transportAt(transport, host, 4 + slot * 4, 4000 + slot * 4000);
            host.loopbackWriteToRx = false;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1, sink.payloads.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(payload.data(), sink.payloads[0].data(), payload.size());
    TEST_ASSERT_TRUE(transport.status().lastRawFrame.crcValid);
    TEST_ASSERT_EQUAL_UINT32(slot, host.writes.size());
    for(int i = 0; i < slot; i++) TEST_ASSERT_EQUAL_UINT32(i * 4000, host.txStarts[i]);
}

static void test_receiver_reply_survives_two_interposed_rc_echoes() { check_receiver_reply_across_multiple_echo_slots(20); }
static void test_receiver_reply_survives_six_interposed_rc_echoes() { check_receiver_reply_across_multiple_echo_slots(10); }

static void test_echo_recovery_requires_valid_recovered_crc()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    TransportReplySink sink;
    transport.setSink(&sink);
    beginAt(transport, host, ELRSCrsfTransportConfig(), 0, 0);
    transportAt(transport, host, 0, 0);
    std::vector<uint8_t> payload(60, 'a');
    payload[0] = 0xEA; payload[1] = 0xEC; payload[2] = 1;
    payload[3] = 0; payload[4] = 0; payload[5] = 9;
    auto reply = makeFrame(0x2B, payload);
    reply[0] = 0xEA;
    host.queueFrame(std::vector<uint8_t>(reply.begin(), reply.begin() + 34));
    transportAt(transport, host, 1, 1000);
    host.loopbackWriteToRx = true;
    transportAt(transport, host, 4, 4000);
    host.loopbackWriteToRx = false;
    reply.back() ^= 1;
    host.queueFrame(std::vector<uint8_t>(reply.begin() + 34, reply.end()));
    transportAt(transport, host, 5, 5000);
    TEST_ASSERT_TRUE(sink.payloads.empty());
    TEST_ASSERT_FALSE(transport.status().everReplied);
    auto next = makeFrame(0x2B, {0xEA, 0xEC, 2, 0, 0, 12, 'O', 'K', 0});
    host.queueFrame(next);
    transportAt(transport, host, 6, 6000);
    TEST_ASSERT_EQUAL_UINT32(1, sink.payloads.size());
    TEST_ASSERT_EQUAL_UINT8(2, sink.payloads[0][2]);
}


static void test_echo_recovery_preserves_valid_resync_frame_in_damaged_input()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    TransportReplySink sink;
    transport.setSink(&sink);
    beginAt(transport, host, ELRSCrsfTransportConfig(), 0, 0);
    transportAt(transport, host, 0, 0);
    std::vector<uint8_t> payload(60, 'a');
    payload[0] = 0xEA; payload[1] = 0xEC; payload[2] = 1;
    payload[3] = 0; payload[4] = 0; payload[5] = 9;
    auto reply = makeFrame(0x2B, payload);
    const auto inner = makeFrame(0x2B, {0xEA, 0xEC, 2, 0, 0, 12, 'O', 'K', 0});
    std::copy(host.writes[0].begin(), host.writes[0].end(), reply.begin() + 20);
    std::copy(inner.begin(), inner.end(), reply.begin() + 46);
    reply.back() = ELRSCrsfTransport::crc8D5(reply.data() + 2, reply.size() - 3) ^ 1;
    host.queueFrame(std::vector<uint8_t>(reply.begin(), reply.begin() + 20));
    transportAt(transport, host, 1, 1000);
    transportAt(transport, host, 4, 4000); // No physical echo; matching bytes belong to damaged input.
    host.queueFrame(std::vector<uint8_t>(reply.begin() + 20, reply.end()));
    host.queueFrame(std::vector<uint8_t>(26, 'a'));
    transportAt(transport, host, 5, 5000);
    transportAt(transport, host, 5, 5500);
    TEST_ASSERT_EQUAL_UINT32(1, sink.payloads.size());
    TEST_ASSERT_EQUAL_UINT32(inner.size() - 4, sink.payloads[0].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(inner.data() + 3, sink.payloads[0].data(), inner.size() - 4);
}

static void test_service_probe_drains_synchronous_loopback_echo_from_uart_buffer()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 500;
    config.transport.replyTimeoutMs = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));

    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);

    host.loopbackWriteToRx = true;
    loopAt(core, host, 1020, 1020000);

    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, host.serialReadCount, "transport never attempted to read echoed probe bytes");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)host.rx.size(), "loopback echo should be drained immediately after service TX");
}

static void test_service_probe_drain_preserves_following_module_reply_bytes()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();

    config.transport.packetRateHz = 500;
    config.transport.replyTimeoutMs = 50;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));

    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);

    host.loopbackWriteToRx = true;
    host.rxAppendAfterWrite = makeDeviceInfoFrame("RM Ranger Micro", 33);
    loopAt(core, host, 1020, 1020000);

    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x28));
    TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, host.serialReadCount, "transport never attempted to read echoed probe bytes");
    TEST_ASSERT_FALSE(host.rx.empty());
    TEST_ASSERT_EQUAL_HEX8(0xEE, host.rx.front());
}

static void test_service_probe_drain_preserves_immediate_c8_link_stats_without_echo()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.transport.packetRateHz = 500;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    host.rxAppendAfterWrite = makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0});

    loopAt(core, host, 1020, 1020000);
    loopAt(core, host, 1022, 1022000);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_TRUE(statusOf(core).telemetryActive);
}

static void test_service_probe_drain_preserves_immediate_c8_device_info_without_echo()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.transport.packetRateHz = 500;

    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    loopAt(core, host, 0, 0);
    loopAt(core, host, 1000, 1000000);
    host.rxAppendAfterWrite = makeDeviceInfoFrame("ELRS", 3);
    host.rxAppendAfterWrite[0] = 0xC8;

    loopAt(core, host, 1020, 1020000);
    loopAt(core, host, 1022, 1022000);

    TEST_ASSERT_TRUE(statusOf(core).everReplied);
    TEST_ASSERT_EQUAL_STRING("ELRS", statusOf(core).moduleName);
}

static void test_service_probe_drain_preserves_partial_shared_prefix_frame()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 500;
    const std::vector<uint8_t> ping = makeExtendedFrame(0xC8, 0x28, 0x00, 0xEA, {});
    const std::vector<uint8_t> reply = makeExtendedFrame(0xC8, 0x28, 0x00, 0xEE, {});

    transport.begin(host, config, 0, 0);
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    host.rxAppendAfterWrite = reply;
    transportAt(transport, host, 0, 0);
    transportAt(transport, host, 2, 2000);
    transportAt(transport, host, 4, 4000);

    TEST_ASSERT_TRUE(transport.status().everReplied);
}

static void test_service_probe_drain_skips_when_rx_frame_is_already_partial()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 500;
    const std::vector<uint8_t> ping = makeExtendedFrame(0xC8, 0x28, 0x00, 0xEA, {});
    const std::vector<uint8_t> reply = makeFrame(0x14, {0, 0, 88, 0, 0, 0, 0, 0, 0, 0});

    transport.begin(host, config, 0, 0);
    TEST_ASSERT_TRUE(transport.queueServiceFrame(ping.data(), ping.size()));
    host.queueFrame(std::vector<uint8_t>(reply.begin(), reply.begin() + 3));
    host.rxAppendAfterWrite.assign(reply.begin() + 3, reply.end());
    transportAt(transport, host, 0, 0);
    transportAt(transport, host, 2, 2000);

    TEST_ASSERT_TRUE(transport.status().everReplied);
}

}

void setUp(void)
{
}

void tearDown(void)
{
}

static void calibrationPress(ELRSCrsfCore &core, FakeHost &host, unsigned long &now, bool longPress = false)
{
    host.calibrationButton = true;
    now += 100;
    loopAt(core, host, now, now * 1000UL);
    now += 60;
    loopAt(core, host, now, now * 1000UL);
    if(longPress) {
        now += 2000;
        loopAt(core, host, now, now * 1000UL);
    }
    host.calibrationButton = false;
    now += 100;
    loopAt(core, host, now, now * 1000UL);
    now += 60;
    loopAt(core, host, now, now * 1000UL);
}

static void test_pending_calibration_capture_is_fresh_and_advances_once()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0);
    unsigned long now = 0;
    calibrationPress(core, host, now, true);
    host.costedIo = true;
    host.axesPending = true;
    calibrationPress(core, host, now);
    const size_t before = host.writes.size();
    for(int i = 0; i < 10; i++) { now += 2; loopAt(core, host, now, now * 1000); }
    TEST_ASSERT_GREATER_THAN_UINT32(before + 2, host.writes.size());
    for(int i = 0; i < 4; i++) host.axes[i] = 1200;
    host.axesPending = false;
    now += 2; loopAt(core, host, now, now * 1000);
    now += 1200; loopAt(core, host, now, now * 1000);
    TEST_ASSERT_EQUAL_STRING("TLO", host.displayText.c_str());
    now += 200; loopAt(core, host, now, now * 1000);
    TEST_ASSERT_EQUAL_STRING("TLO", host.displayText.c_str());
    TEST_ASSERT_EQUAL_INT(0, host.savedCalibrationCount);
}

static void test_pending_calibration_capture_error_timeout_and_cancellation()
{
    for(int cancel = 0; cancel < 5; cancel++) {
        FakeHost host;
        ELRSCrsfCore core;
        beginAt(core, host, defaultConfig(), 0);
        unsigned long now = 0;
        calibrationPress(core, host, now, true);
        host.axesPending = true;
        calibrationPress(core, host, now);
        if(cancel == 0) host.fakePower = true;
        if(cancel == 1) core.startSelfTest(now);
        if(cancel == 2) { host.axesAvailable = false; host.axesPending = false; }
        if(cancel == 3) { now += 101; loopAt(core, host, now, now * 1000); }
        if(cancel == 4) calibrationPress(core, host, now, true); // Leave calibration.
        now += 2; loopAt(core, host, now, now * 1000);
        host.fakePower = false; core.stopSelfTest(); host.axesAvailable = true; host.axesPending = false;
        now += 2; loopAt(core, host, now, now * 1000);
        now += 1200; loopAt(core, host, now, now * 1000);
        TEST_ASSERT_EQUAL_INT(0, host.savedCalibrationCount);
        if(cancel == 4) TEST_ASSERT_FALSE(core.isCalibrating());
        else TEST_ASSERT_EQUAL_STRING("CEN", host.displayText.c_str());
    }
}

static void test_invalid_button_calibration_preserves_minimum_throttle()
{
    FakeHost host;
    ELRSCrsfCore core;
    host.axes[AXIS_THROTTLE] = 0;
    beginAt(core, host, defaultConfig(), 0, 0);
    unsigned long now = 0;
    calibrationPress(core, host, now, true);
    for(int i = 0; i < 9; i++) calibrationPress(core, host, now);
    TEST_ASSERT_FALSE(core.isCalibrating());
    TEST_ASSERT_EQUAL_INT(0, host.savedCalibrationCount);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
}

static void test_failed_button_capture_does_not_advance_calibration()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    unsigned long now = 0;
    calibrationPress(core, host, now, true);
    host.axesAvailable = false;
    calibrationPress(core, host, now);
    host.axesAvailable = true;
    now += 1200;
    loopAt(core, host, now, now * 1000UL);
    TEST_ASSERT_EQUAL_STRING("CEN", host.displayText.c_str());
    calibrationPress(core, host, now);
    TEST_ASSERT_EQUAL_STRING("TLO", host.displayText.c_str());
}

static void test_valid_descending_button_calibration_is_saved()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    unsigned long now = 0;
    calibrationPress(core, host, now, true);
    for(int point = 0; point < 9; point++) {
        for(int axis = 0; axis < 4; axis++) host.axes[axis] = !point ? 1024 : ((point & 1) ? 2047 : 0);
        calibrationPress(core, host, now);
    }
    TEST_ASSERT_EQUAL_INT(4, host.savedCalibrationCount);
    TEST_ASSERT_EQUAL_INT16(2047, host.calibration[AXIS_THROTTLE].minimum);
    TEST_ASSERT_EQUAL_INT16(0, host.calibration[AXIS_THROTTLE].maximum);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
}

static void test_failed_button_calibration_save_reports_error()
{
    FakeHost host;
    ELRSCrsfCore core;
    host.calibrationWriteOk = false;
    beginAt(core, host, defaultConfig(), 0, 0);
    unsigned long now = 0;
    calibrationPress(core, host, now, true);
    for(int point = 0; point < 9; point++) {
        for(int axis = 0; axis < 4; axis++) host.axes[axis] = !point ? 1024 : ((point & 1) ? 2047 : 0);
        calibrationPress(core, host, now);
    }
    TEST_ASSERT_EQUAL_INT(4, host.savedCalibrationCount);
    TEST_ASSERT_FALSE(core.isCalibrating());
    TEST_ASSERT_EQUAL_STRING("ERR", host.displayText.c_str());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
}

static void test_transport_sends_across_micros_rollover()
{
    const uint16_t rates[] = {50, 100, 150, 250, 500};
    for(uint16_t rate : rates) {
        FakeHost host;
        ELRSCrsfTransport transport;
        ELRSCrsfTransportConfig config;
        config.packetRateHz = rate;
        const unsigned long interval = (1000000UL + rate - 1) / rate;
        const unsigned long before = 0xFFFFFFFFUL - interval / 2;
        beginAt(transport, host, config, 0, before);
        transportAt(transport, host, 0, before);
        transportAt(transport, host, 1, (uint32_t)(before + interval));
        TEST_ASSERT_EQUAL_INT(2, host.writes.size());
        transportAt(transport, host, 2, (uint32_t)(before + 2 * interval));
        TEST_ASSERT_EQUAL_INT(3, host.writes.size());
    }
}

static void test_malformed_parameter_reply_keeps_retries_active()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    for(unsigned long now = 20; now <= 1020; now += 20) loopAt(core, host, now, now * 1000UL);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 1));
    loopAt(core, host, 1040, 1040000);
    loopAt(core, host, 1120, 1120000);
    TEST_ASSERT_EQUAL_INT(1, countWrittenFrameType(host, 0x2C));
    host.queueFrame(makeParameterChunkFrame(1, 0, std::vector<uint8_t>{0, 9, 'x'}));
    loopAt(core, host, 1130, 1130000);
    for(unsigned long now = 1160; now <= 4000; now += 20) {
        host.queueFrame(makeFrame(0x14, std::vector<uint8_t>{0, 0, 88, 0, 0, 0, 0, 0, 0, 0}));
        loopAt(core, host, now, now * 1000UL);
    }
    TEST_ASSERT_GREATER_THAN_INT(1, countWrittenFrameType(host, 0x2C));
    TEST_ASSERT_TRUE(logsContain(host, "parameter scan timed out"));
}

static void test_service_reply_window_and_echo_cross_millis_rollover()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 250;
    const unsigned long before = 0xFFFFFFFFUL - 249;
    const std::vector<uint8_t> ping = makeFrame(0x28, std::vector<uint8_t>{0, 0xEA});
    beginAt(transport, host, config, before, 1000);
    transport.queueServiceFrame(ping.data(), ping.size());
    transportAt(transport, host, before, 1000); // Bootstrap reply deadline wraps exactly to zero.
    host.queueFrame(ping); // Delayed local echo must not release the reply window.
    transportAt(transport, host, before + 10, 11000);
    TEST_ASSERT_FALSE(transport.status().everReplied);
    TEST_ASSERT_EQUAL_INT(2, host.writes.size());
    transportAt(transport, host, 0xFFFFFFFFUL, 250000);
    TEST_ASSERT_EQUAL_INT(3, host.writes.size());
    transportAt(transport, host, 0, 251000);
    TEST_ASSERT_EQUAL_INT(3, host.writes.size());
    TEST_ASSERT_EQUAL_UINT32(0, transport.status().lastReplyTimeoutAt);
    TEST_ASSERT_EQUAL_HEX8(0x16, host.writes.back()[2]);
}

static void test_delayed_outbound_frames_do_not_count_as_module_replies()
{
    FakeHost host;
    ELRSCrsfTransport transport;
    ELRSCrsfTransportConfig config;
    config.packetRateHz = 250;
    beginAt(transport, host, config, 0, 0);
    const std::vector<uint8_t> ping = makeFrame(0x28, std::vector<uint8_t>{0, 0xEA});
    transport.queueServiceFrame(ping.data(), ping.size());
    transportAt(transport, host, 0, 0);
    transportAt(transport, host, 4, 4000);
    const std::vector<uint8_t> oldRc = host.writes.back();
    uint16_t channels[16] = {};
    channels[0] = 1200;
    transport.setChannels(channels);
    transportAt(transport, host, 8, 8000);
    host.queueFrame(ping);
    host.queueFrame(oldRc);
    host.queueFrame(makeFrame(0x2C, std::vector<uint8_t>{0xEE, 0xEF, 1, 0}));
    transportAt(transport, host, 12, 12000);
    TEST_ASSERT_FALSE(transport.status().everReplied);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 0));
    transportAt(transport, host, 16, 16000);
    TEST_ASSERT_TRUE(transport.status().everReplied);
}

static void test_oversized_parameter_restarts_from_chunk_zero_and_recovers()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0, 0);
    for(unsigned long now = 20; now <= 1020; now += 20) loopAt(core, host, now, now * 1000UL);
    host.queueFrame(makeDeviceInfoFrame("ELRS", 1));
    loopAt(core, host, 1040, 1040000);
    loopAt(core, host, 1120, 1120000);
    for(int chunk = 0; chunk < 5; chunk++) {
        const unsigned long now = 1130 + chunk * 110;
        host.queueFrame(makeParameterChunkFrame(1, 5 - chunk, std::vector<uint8_t>(56, 0)));
        loopAt(core, host, now, now * 1000UL);
        loopAt(core, host, now + 100, (now + 100) * 1000UL);
    }
    loopAt(core, host, 1860, 1860000);
    loopAt(core, host, 1960, 1960000);
    const std::vector<uint8_t> *retry = findWrittenFrameType(host, 0x2C, 5);
    TEST_ASSERT_NOT_NULL(retry);
    TEST_ASSERT_EQUAL_UINT8(0, (*retry)[6]);
    host.queueFrame(makeParameterChunkFrame(1, 0, makeTextSelectionEntryData("Telem Ratio", "Std;1:2;1:4;1:8;Off", 0, 4)));
    for(unsigned long now = 1980; now <= 2800; now += 20) loopAt(core, host, now, now * 1000UL);
    TEST_ASSERT_TRUE(logsContain(host, "module settings apply complete"));
}

static void test_hysteresis_holds_jitter_and_tracks_slow_motion()
{
    FakeHost host;
    ELRSCrsfCore core;
    beginAt(core, host, defaultConfig(), 0);
    unsigned long now = 0;
    for(int offset = -4; offset <= 5; offset++) {
        for(int axis = 0; axis < 4; axis++) host.axes[axis] = 1024 + offset;
        now += 20;
        loopAtMs(core, host, now, 0);
        for(int channel = 0; channel < 4; channel++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
    }
    for(int axis = 0; axis < 4; axis++) host.axes[axis] = 1030;
    loopAtMs(core, host, now + 20, 0);
    for(int channel = 0; channel < 4; channel++) TEST_ASSERT_NOT_EQUAL(992, core.channelAt(channel));
}

static void test_hysteresis_reaches_endpoints_and_reseeds_after_error()
{
    FakeHost host;
    ELRSCrsfCore core;
    host.axes[0] = 2;
    beginAt(core, host, defaultConfig(), 0);
    host.axes[0] = 0;
    loopAtMs(core, host, 20, 0);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(0));
    host.axes[0] = 2045;
    loopAtMs(core, host, 40, 0);
    host.axes[0] = 2047;
    loopAtMs(core, host, 60, 0);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(0));
    host.axesAvailable = false;
    loopAtMs(core, host, 80, 0);
    host.axesAvailable = true;
    host.axes[0] = 2043;
    loopAtMs(core, host, 100, 0);
    TEST_ASSERT_EQUAL_UINT16(1808, core.channelAt(0));
}

static void test_hysteresis_returns_to_neutral_for_all_profile_directions()
{
    for(int descending = 0; descending < 2; descending++) {
        for(int reverse = 0; reverse < 2; reverse++) {
            for(int side : {-1, 1}) {
                FakeHost host;
                ELRSCrsfCore core;
                ELRSCrsfCoreConfig config = defaultConfig();
                config.inputRouting = {4, 3, 2, 1};
                config.throttleIdleDeadband = 0;
                for(int axis = 0; axis < 4; axis++) {
                    config.axisProfiles[axis] = elrsDefaultInputAxisProfile();
                    config.axisProfiles[axis].minimum = descending ? 1020 : 1000;
                    config.axisProfiles[axis].center = 1010;
                    config.axisProfiles[axis].maximum = descending ? 1000 : 1020;
                    config.axisProfiles[axis].reverse = reverse;
                    host.axes[axis] = 1010 + side * 4;
                }
                beginAt(core, host, config, 0);
                for(int channel = 0; channel < 4; channel++) TEST_ASSERT_NOT_EQUAL(992, core.channelAt(channel));
                for(int axis = 0; axis < 4; axis++) host.axes[axis] = 1010;
                loopAtMs(core, host, 20, 0);
                for(int channel = 0; channel < 4; channel++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
                // Once neutral, small ADC excursions must still be held.
                for(int axis = 0; axis < 4; axis++) host.axes[axis] = 1010 + side * 4;
                loopAtMs(core, host, 40, 0);
                for(int channel = 0; channel < 4; channel++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(channel));
            }
        }
    }
}

static void test_throttle_idle_band_handles_all_profile_directions()
{
    for(int descending = 0; descending <= 1; descending++) {
        for(int reverse = 0; reverse <= 1; reverse++) {
            ELRSCrsfCoreConfig config = defaultConfig();
            ELRSInputAxisProfile &profile = config.axisProfiles[AXIS_THROTTLE];
            profile = elrsDefaultInputAxisProfile();
            profile.minimum = descending ? 1500 : 300;
            profile.center = 900;
            profile.maximum = descending ? 300 : 1500;
            profile.reverse = reverse;
            int idle = reverse ? profile.maximum : profile.minimum;
            int full = reverse ? profile.minimum : profile.maximum;
            int direction = (full > idle) ? 1 : -1;
            for(int offset = 0; offset <= 5; offset++) {
                FakeHost host;
                ELRSCrsfCore core;
                host.axes[AXIS_THROTTLE] = profile.center;
                beginAt(core, host, config, 0);
                host.axes[AXIS_THROTTLE] = idle + direction * offset;
                loopAtMs(core, host, 20, 0);
                TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
            }
            FakeHost host;
            ELRSCrsfCore core;
            host.axes[AXIS_THROTTLE] = profile.center;
            beginAt(core, host, config, 0);
            TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
            host.axes[AXIS_THROTTLE] = full;
            loopAtMs(core, host, 20, 0);
            TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(2));
            host.axes[AXIS_THROTTLE] = idle + direction * 20;
            loopAtMs(core, host, 40, 0);
            TEST_ASSERT_TRUE(core.channelAt(2) > 172);
        }
    }
}

static void test_throttle_idle_entry_bypasses_hysteresis()
{
    for(int narrow = 0; narrow <= 1; narrow++) {
        for(int descending = 0; descending <= 1; descending++) {
            for(int reverse = 0; reverse <= 1; reverse++) {
                ELRSCrsfCoreConfig config = defaultConfig();
                config.throttleIdleDeadband = narrow ? 32 : 5;
                ELRSInputAxisProfile &profile = config.axisProfiles[AXIS_THROTTLE];
                profile.minimum = descending ? (narrow ? 1020 : 1500) : (narrow ? 1000 : 300);
                profile.center = narrow ? 1010 : 900;
                profile.maximum = descending ? (narrow ? 1000 : 300) : (narrow ? 1020 : 1500);
                profile.reverse = reverse;
                int idle = reverse ? profile.maximum : profile.minimum;
                int full = reverse ? profile.minimum : profile.maximum;
                int direction = (full > idle) ? 1 : -1;
                FakeHost host;
                ELRSCrsfCore core;
                host.axes[AXIS_THROTTLE] = profile.center;
                beginAt(core, host, config, 0);
                host.axes[AXIS_THROTTLE] = idle + direction * 10;
                loopAtMs(core, host, 20, 0);
                TEST_ASSERT_TRUE(core.channelAt(2) > 172);
                host.axes[AXIS_THROTTLE] = idle + direction * (narrow ? 9 : 5);
                for(unsigned long now = 40; now <= 80; now += 20) {
                    loopAtMs(core, host, now, 0);
                    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
                }
                if(!narrow) {
                    host.axes[AXIS_THROTTLE] = idle + direction * 10;
                    loopAtMs(core, host, 100, 0);
                    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
                    host.axes[AXIS_THROTTLE] = idle + direction * 11;
                    loopAtMs(core, host, 120, 0);
                    TEST_ASSERT_TRUE(core.channelAt(2) > 172);
                }
            }
        }
    }
}

static void test_input_tolerances_are_adjustable_and_can_be_disabled()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.adcHysteresis = 8;
    beginAt(core, host, config, 0);
    host.axes[0] = 1032;
    loopAtMs(core, host, 20, 0);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
    host.axes[0] = 1033;
    loopAtMs(core, host, 40, 0);
    TEST_ASSERT_EQUAL_UINT16(998, core.channelAt(0));
    config.adcHysteresis = 0;
    host.axes[0] = 1024;
    beginAt(core, host, config, 60);
    host.axes[0] = 1028;
    loopAtMs(core, host, 80, 0);
    TEST_ASSERT_EQUAL_UINT16(995, core.channelAt(0));
    config.throttleIdleDeadband = 0;
    config.axisProfiles[AXIS_THROTTLE] = elrsDefaultInputAxisProfile();
    config.axisProfiles[AXIS_THROTTLE].minimum = 300;
    config.axisProfiles[AXIS_THROTTLE].center = 900;
    config.axisProfiles[AXIS_THROTTLE].maximum = 1500;
    host.axes[AXIS_THROTTLE] = 900;
    beginAt(core, host, config, 100);
    host.axes[AXIS_THROTTLE] = 305;
    loopAtMs(core, host, 120, 0);
    TEST_ASSERT_EQUAL_UINT16(179, core.channelAt(2));
}

static void test_throttle_idle_band_preserves_center_deadband_endpoints()
{
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();
    profile.minimum = 1000;
    profile.center = 1010;
    profile.maximum = 1020;
    profile.deadband = 9;
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, 1000, 5));
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, 1005, 5));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelThrottleToUs(profile, 1010, 5));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, 1020, 5));
    profile.reverse = 1;
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, 1020, 5));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, 1000, 5));
}

static void test_throttle_idle_band_preserves_narrow_profiles()
{
    for(int descending = 0; descending <= 1; descending++) {
        for(int reverse = 0; reverse <= 1; reverse++) {
            ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();
            profile.minimum = descending ? 1002 : 1000;
            profile.center = 1001;
            profile.maximum = descending ? 1000 : 1002;
            profile.reverse = reverse;
            TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, reverse ? profile.maximum : profile.minimum, 32));
            TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelThrottleToUs(profile, 1001, 32));
            TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, reverse ? profile.minimum : profile.maximum, 32));
        }
    }
    ELRSInputAxisProfile profile = elrsDefaultInputAxisProfile();
    profile.minimum = 1000;
    profile.center = 1010;
    profile.maximum = 1020;
    TEST_ASSERT_EQUAL_INT16(1000, elrsInputModelThrottleToUs(profile, 1009, 32));
    TEST_ASSERT_EQUAL_INT16(1500, elrsInputModelThrottleToUs(profile, 1010, 32));
    TEST_ASSERT_EQUAL_INT16(2000, elrsInputModelThrottleToUs(profile, 1020, 32));
}

static void test_switch_mapping_routes_each_input_without_leaking_old_channels()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    for(int i = 0; i < ELRS_SWITCH_INPUT_COUNT; i++) config.switchRouting.channels[i] = 5 + (i + 3) % 12;
    beginAt(core, host, config, 0);
    for(int input = 0; input < ELRS_SWITCH_INPUT_COUNT; input++) {
        host.stop = input == 0;
        host.fakePower = input == 1;
        host.buttonA = input == 2;
        host.buttonB = input == 3;
        host.packStates = input >= 4 ? 1 << (input - 4) : 0;
        loopAtMs(core, host, 20 * (input + 1), 0);
        for(int i = 0; i < ELRS_SWITCH_INPUT_COUNT; i++) {
            TEST_ASSERT_EQUAL_UINT16(i == input ? 1811 : 172, core.channelAt(config.switchRouting.channels[i] - 1));
        }
        for(int i = 0; i < 4; i++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(i));
        TEST_ASSERT_EQUAL(host.stop, host.stopLed);
        TEST_ASSERT_EQUAL(host.fakePower, core.fakePowerOn());
    }
    host.axesAvailable = false;
    loopAtMs(core, host, 500, 0);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(config.switchRouting.channels[11] - 1));
}

static void test_switch_mapping_preserves_self_test_and_buttonpack_fallback()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    for(int i = 0; i < ELRS_SWITCH_INPUT_COUNT; i++) config.switchRouting.channels[i] = 16 - i;
    host.packAvailable = false;
    beginAt(core, host, config, 0);
    loopAtMs(core, host, 200, 0);
    for(int i = 4; i < 12; i++) TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(config.switchRouting.channels[i] - 1));
    host.packAvailable = true;
    host.packStates = 1;
    loopAtMs(core, host, 220, 0);
    host.packAvailable = false;
    loopAtMs(core, host, 500, 0);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(config.switchRouting.channels[4] - 1));
    core.startSelfTest(500);
    loopAtMs(core, host, 520, 0);
    for(int i = 0; i < 12; i++) TEST_ASSERT_EQUAL_UINT16(i == 0 ? 1811 : 172, core.channelAt(config.switchRouting.channels[i] - 1));
}

static void test_switch_mapping_rejects_duplicates_and_invalid_channels()
{
    ELRSSwitchRouting routing = elrsDefaultSwitchRouting();
    TEST_ASSERT_TRUE(elrsIsValidSwitchRouting(routing));
    for(int i = 0; i < 12; i++) TEST_ASSERT_EQUAL_UINT8(5 + i, routing.channels[i]);
    const uint8_t invalid[] = {17, 255, 6};
    for(uint8_t channel : invalid) {
        routing = elrsDefaultSwitchRouting();
        routing.channels[0] = channel;
        TEST_ASSERT_FALSE(elrsIsValidSwitchRouting(routing));
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.switchRouting = routing;
        host.stop = true;
        beginAt(core, host, config, 0);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(4));
        TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(5));
    }
}

static void test_all_inputs_can_use_every_channel_without_collisions()
{
    for(int rotation = 0; rotation < 16; rotation++) {
        FakeHost host;
        ELRSCrsfCore core;
        ELRSCrsfCoreConfig config = defaultConfig();
        config.inputRouting = {
            (uint8_t)(1 + rotation % 16), (uint8_t)(1 + (1 + rotation) % 16),
            (uint8_t)(1 + (2 + rotation) % 16), (uint8_t)(1 + (3 + rotation) % 16)
        };
        for(int i = 0; i < 12; i++) config.switchRouting.channels[i] = 1 + (4 + i + rotation) % 16;
        beginAt(core, host, config, 0);
        for(int input = 0; input < 12; input++) {
            host.stop = input == 0;
            host.fakePower = input == 1;
            host.buttonA = input == 2;
            host.buttonB = input == 3;
            host.packStates = input >= 4 ? 1 << (input - 4) : 0;
            loopAtMs(core, host, 20 * (input + 1), 0);
            for(int i = 0; i < 12; i++) {
                TEST_ASSERT_EQUAL_UINT16(i == input ? 1811 : 172, core.channelAt(config.switchRouting.channels[i] - 1));
            }
            for(int i = 0; i < 4; i++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt((i + rotation) % 16));
        }
        host.axesAvailable = false;
        loopAtMs(core, host, 500, 0);
        for(int i = 0; i < 4; i++) TEST_ASSERT_EQUAL_UINT16(992, core.channelAt((i + rotation) % 16));
        core.startSelfTest(500);
        loopAtMs(core, host, 520, 0);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(config.switchRouting.channels[0] - 1));
        for(int i = 1; i < 12; i++) TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(config.switchRouting.channels[i] - 1));
    }
}

static void test_local_actions_require_release_after_startup_and_suppression()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    for(uint8_t &enabled : config.localActions) enabled = 1;
    host.stop = host.fakePower = host.buttonA = host.buttonB = true;
    host.packStates = 255;
    beginAt(core, host, config, 1000);
    loopAtMs(core, host, 1100, 0);
    TEST_ASSERT_EQUAL_UINT16(0, host.localValidMask);
    host.stop = host.fakePower = host.buttonA = host.buttonB = false;
    host.packStates = 0;
    loopAtMs(core, host, 1110, 0);
    TEST_ASSERT_EQUAL_UINT16(0xfff, host.localValidMask);
    host.stop = host.fakePower = host.buttonA = host.buttonB = true;
    host.packStates = 255;
    loopAtMs(core, host, 1120, 0);
    TEST_ASSERT_EQUAL_UINT16(0xfff, host.localStates);
    TEST_ASSERT_EQUAL_UINT16(0xfff, host.localValidMask);
    for(int input = 0; input < ELRS_SWITCH_INPUT_COUNT; input++) {
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(config.switchRouting.channels[input] - 1));
    }
    host.stop = host.fakePower = host.buttonA = host.buttonB = false;
    host.packStates = 0;
    loopAtMs(core, host, 1200, 0);
    core.startSelfTest(1300, 100);
    host.buttonA = true;
    loopAtMs(core, host, 1390, 0); // A press near self-test expiry must remain blocked after expiry.
    loopAtMs(core, host, 1450, 0);
    TEST_ASSERT_EQUAL_UINT16(0xffb, host.localValidMask);
    host.buttonA = false;
    loopAtMs(core, host, 1460, 0);
    TEST_ASSERT_EQUAL_UINT16(0xfff, host.localValidMask);
}

static void test_local_actions_opt_in_and_ignore_failed_pack_reads()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.localActions[4] = 1;
    config.localActions[2] = 1;
    config.localActions[0] = 255;
    host.packAvailable = false;
    beginAt(core, host, config, 1000);
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask);
    host.packStates = 1;
    host.packAvailable = true;
    loopAtMs(core, host, 1100, 0);
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask); // Held on initial successful read.
    host.packStates = 0;
    loopAtMs(core, host, 1110, 0);
    TEST_ASSERT_EQUAL_UINT16(20, host.localValidMask);
    host.packStates = 1;
    loopAtMs(core, host, 1120, 0);
    TEST_ASSERT_EQUAL_UINT16(20, host.localValidMask);
    host.packAvailable = false;
    loopAtMs(core, host, 1120, 0); // Two loops can share millis(); this read still failed.
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask);
    loopAtMs(core, host, 1170, 0);
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask);
    host.packAvailable = true;
    loopAtMs(core, host, 1200, 0);
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask); // Recovery cannot continue a pending press.
    host.packStates = 0;
    loopAtMs(core, host, 1210, 0);
    TEST_ASSERT_EQUAL_UINT16(20, host.localValidMask);
    beginAt(core, host, defaultConfig(), 1300);
    TEST_ASSERT_EQUAL_UINT16(0, host.localValidMask); // None enabled by default.
}

static void test_local_actions_require_release_after_calibration()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.localActions[2] = 1;
    unsigned long now = 1000;
    beginAt(core, host, config, now);
    calibrationPress(core, host, now, true);
    TEST_ASSERT_TRUE(core.isCalibrating());
    host.buttonA = true;
    loopAtMs(core, host, ++now, 0);
    TEST_ASSERT_EQUAL_UINT16(0, host.localValidMask);
    calibrationPress(core, host, now, true); // Cancel, with O.O still held.
    TEST_ASSERT_FALSE(core.isCalibrating());
    loopAtMs(core, host, ++now, 0);
    TEST_ASSERT_EQUAL_UINT16(0, host.localValidMask);
    host.buttonA = false;
    loopAtMs(core, host, ++now, 0);
    TEST_ASSERT_EQUAL_UINT16(4, host.localValidMask);
}

static void test_prop_controls_keep_display_leds_and_calibration_while_transmitting()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.propControls = true;
    config.usePowerLed = config.useLevelMeter = true;
    for(uint8_t &enabled : config.localActions) enabled = 1;
    host.powerLed = host.levelMeter = host.stopLed = true;
    beginAt(core, host, config, 1000);
    TEST_ASSERT_TRUE(host.powerLed && host.levelMeter && host.stopLed);
    host.axes[AXIS_AILERON] = 2047;
    host.stop = true;
    loopAt(core, host, 1300, 1300000);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(config.switchRouting.channels[0] - 1));
    TEST_ASSERT_TRUE(!host.writes.empty());
    TEST_ASSERT_EQUAL_INT(0, host.displayShows);
    unsigned long now = 1300;
    calibrationPress(core, host, now, true);
    loopAtMs(core, host, now + 1000, 1); // Battery alerts also belong to the prop loop.
    TEST_ASSERT_FALSE(core.isCalibrating());
    TEST_ASSERT_EQUAL_INT(0, host.displayShows);
    TEST_ASSERT_EQUAL_INT(0, host.localScanCount);
    TEST_ASSERT_TRUE(host.powerLed && host.levelMeter && host.stopLed);
    host.axesAvailable = false;
    loopAtMs(core, host, now + 1200, 0);
    TEST_ASSERT_TRUE(core.getStatus().faultFlags & ELRS_FAULT_ADC_STALE);
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.aileronChannel - 1));
}

static void test_none_routing_preserves_multiple_disabled_inputs()
{
    ELRSGimbalRouting gimbals = {0, 2, 0, 4};
    ELRSSwitchRouting switches = elrsDefaultSwitchRouting();
    switches.channels[0] = switches.channels[1] = 0;
    TEST_ASSERT_TRUE(elrsIsValidInputRouting(gimbals, switches));
    elrsSanitizeInputRouting(gimbals, switches);
    TEST_ASSERT_EQUAL_UINT8(0, gimbals.aileronChannel);
    TEST_ASSERT_EQUAL_UINT8(0, gimbals.throttleChannel);
    TEST_ASSERT_EQUAL_UINT8(2, gimbals.elevatorChannel);
    TEST_ASSERT_EQUAL_UINT8(4, gimbals.rudderChannel);
    TEST_ASSERT_EQUAL_UINT8(0, switches.channels[0]);
    TEST_ASSERT_EQUAL_UINT8(0, switches.channels[1]);
    // Assigned duplicates remain invalid, including across input types.
    switches.channels[1] = 2;
    TEST_ASSERT_FALSE(elrsIsValidInputRouting(gimbals, switches));
    switches.channels[1] = 7;
    TEST_ASSERT_FALSE(elrsIsValidInputRouting(gimbals, switches));
    for(int channel = 17; channel <= 255; channel++) {
        gimbals = {0, 2, 0, (uint8_t)channel};
        switches = elrsDefaultSwitchRouting();
        TEST_ASSERT_FALSE(elrsIsValidGimbalRouting(gimbals));
        switches.channels[0] = channel;
        TEST_ASSERT_FALSE(elrsIsValidSwitchRouting(switches));
    }
}

static void test_none_switch_keeps_local_actions_and_other_channels_independent()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.switchRouting.channels[2] = 0;
    config.switchRouting.channels[4] = 0;
    config.localActions[2] = config.localActions[4] = 1;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 1000));
    host.buttonA = true;
    host.packStates = 1;
    host.buttonB = true;
    loopAtMs(core, host, 1020, 0);
    TEST_ASSERT_EQUAL_UINT16(20, host.localValidMask);
    TEST_ASSERT_EQUAL_UINT16(28, host.localStates);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(6));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(7));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(0));
}

static void test_none_gimbals_leave_free_channels_and_preserve_assigned_axes()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.inputRouting = {0, 2, 0, 4};
    host.axes[AXIS_AILERON] = host.axes[AXIS_ELEVATOR] = 2047;
    host.axes[AXIS_RUDDER] = host.axes[AXIS_THROTTLE] = 0;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 1000));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(3));
    core.startSelfTest(1000, 100);
    loopAtMs(core, host, 1020, 0);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(1));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
    loopAtMs(core, host, 1200, 0);
    unsigned long now = 1200;
    calibrationPress(core, host, now, true);
    TEST_ASSERT_TRUE(core.isCalibrating());
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
}

static void test_none_frees_channels_for_other_input_types()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.inputRouting.aileronChannel = 0;
    config.inputRouting.throttleChannel = 5;
    config.switchRouting.channels[0] = 1;
    host.stop = true;
    host.axes[AXIS_THROTTLE] = 1024;
    TEST_ASSERT_TRUE(elrsIsValidInputRouting(config.inputRouting, config.switchRouting));
    TEST_ASSERT_TRUE(beginAt(core, host, config, 1000));
    host.axes[AXIS_THROTTLE] = 2047;
    loopAtMs(core, host, 1020, 0);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(0));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(2));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(4));
}

static void test_all_none_configuration_survives_sanitizing_and_core_modes()
{
    FakeHost host;
    ELRSCrsfCore core;
    ELRSCrsfCoreConfig config = defaultConfig();
    config.inputRouting = {0, 0, 0, 0};
    for(uint8_t &channel : config.switchRouting.channels) channel = 0;
    TEST_ASSERT_TRUE(elrsIsValidInputRouting(config.inputRouting, config.switchRouting));
    elrsSanitizeInputRouting(config.inputRouting, config.switchRouting);
    TEST_ASSERT_EQUAL_UINT8(0, elrsSanitizeGimbalRouting(config.inputRouting).throttleChannel);
    for(uint8_t channel : elrsSanitizeSwitchRouting(config.switchRouting).channels) TEST_ASSERT_EQUAL_UINT8(0, channel);
    host.stop = host.fakePower = host.buttonA = host.buttonB = true;
    host.packStates = 255;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 1000));
    for(int channel = 0; channel < 16; channel++) TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(channel));
    core.startSelfTest(1000, 100);
    loopAtMs(core, host, 1020, 0);
    for(int channel = 0; channel < 16; channel++) TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(channel));
    host.fakePower = false;
    loopAtMs(core, host, 1200, 0);
    unsigned long now = 1200;
    calibrationPress(core, host, now, true);
    TEST_ASSERT_TRUE(core.isCalibrating());
    for(int channel = 0; channel < 16; channel++) TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(channel));
}

// Catch missing fields, wrong wire units/signs, and stale-family leakage.
static void test_telemetry_samples_decode_supported_numeric_sources()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x02, {0,0,0,0,0,0,0,0,0,126,0x30,0x39,0x03,0xB6,8}));
    host.queueFrame(makeFrame(0x0A, {0,77}));
    host.queueFrame(makeFrame(0x08, {0,126,0,34,0,9,196,77}));
    host.queueFrame(makeFrame(0x14, {105,0,85,253,0,0,0,0,0,0}));
    loopAtMs(core, host, 100, 0);
    const float expected[] = {12.6f,7.7f,12.6f,3.4f,77,2500,-50,123.45f,8,85,-105,-3};
    for(uint8_t source = 1; source <= 12; source++) {
        const ELRSTelemetrySample sample = core.telemetrySample(source, 100);
        TEST_ASSERT_TRUE(sample.received);
        TEST_ASSERT_TRUE(sample.available);
        TEST_ASSERT_EQUAL_UINT32(0, sample.ageMs);
        TEST_ASSERT_FLOAT_WITHIN(0.001f, expected[source - 1], sample.value);
    }
    TEST_ASSERT_EQUAL_UINT8(1, core.telemetrySample(0, 100).source);
    TEST_ASSERT_EQUAL_STRING("V", elrsTelemetrySourceUnit(3, 0));
    TEST_ASSERT_EQUAL_STRING("mph", elrsTelemetrySourceUnit(1, 1));
    TEST_ASSERT_FALSE(core.telemetrySample(13, 100).available);
    TEST_ASSERT_FALSE(core.telemetrySample(14, 100).available);
}

static void test_telemetry_samples_track_presence_freshness_and_invalid_fields()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    TEST_ASSERT_FALSE(core.telemetrySample(3, 0).received);
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, core.telemetrySample(3, 0).ageMs);
    host.queueFrame(makeFrame(0x02, std::vector<uint8_t>(15, 0)));
    host.queueFrame(makeFrame(0x08, {0,126,0,0,0,0,0,77}));
    loopAtMs(core, host, 0, 0);
    TEST_ASSERT_TRUE(core.telemetrySample(1, 0).available);
    TEST_ASSERT_EQUAL_FLOAT(0, core.telemetrySample(1, 0).value);
    TEST_ASSERT_TRUE(core.telemetrySample(9, 0).available); // Zero satellites is received, not proof of a fix.
    TEST_ASSERT_TRUE(core.telemetrySample(3, 1999).available);
    host.queueFrame(makeFrame(0x14, {0,0,80,0,0,0,0,0,0,0}));
    loopAtMs(core, host, 2000, 0);
    TEST_ASSERT_FALSE(core.telemetrySample(1, 2000).available);
    TEST_ASSERT_TRUE(core.telemetrySample(1, 2000).received);
    TEST_ASSERT_FALSE(core.telemetrySample(3, 2000).available);
    TEST_ASSERT_EQUAL_FLOAT(0, core.telemetrySample(3, 2000).value);
    TEST_ASSERT_EQUAL_UINT8(10, core.telemetrySample(0, 2000).source);
    auto badBattery = makeFrame(0x08, {0,100,0,0,0,0,0,50});
    badBattery.back() ^= 255;
    host.queueFrame(badBattery);
    host.queueFrame(makeFrame(0x08, {0,100}));
    host.queueFrame(makeFrame(0x22, {1,2,3}));
    loopAtMs(core, host, 2100, 0);
    TEST_ASSERT_EQUAL_UINT32(2100, core.telemetrySample(3, 2100).ageMs);
    host.queueFrame(makeFrame(0x08, {0,126,0,34,0,9,196,255}));
    host.queueFrame(makeFrame(0x02, {0,0,0,0,0,0,0,0,0,126,255,255,0,0,0}));
    host.queueFrame(makeFrame(0x14, {105,0,255,253,0,0,0,0,0,0}));
    loopAtMs(core, host, 2200, 0);
    TEST_ASSERT_FALSE(core.telemetrySample(5, 2200).available);
    TEST_ASSERT_TRUE(core.telemetrySample(3, 2200).available);
    TEST_ASSERT_FALSE(core.telemetrySample(8, 2200).available);
    TEST_ASSERT_TRUE(core.telemetrySample(1, 2200).available);
    TEST_ASSERT_FALSE(core.telemetrySample(10, 2200).available);
    TEST_ASSERT_TRUE(core.telemetrySample(12, 2200).available);
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0xfffffff0UL));
    TEST_ASSERT_FALSE(core.telemetrySample(3, 0xfffffff0UL).received);
    host.queueFrame(makeFrame(0x08, {0,126,0,0,0,0,0,77}));
    loopAtMs(core, host, 0xfffffff0UL, 0);
    TEST_ASSERT_TRUE(core.telemetrySample(3, 1983).available);
    TEST_ASSERT_FALSE(core.telemetrySample(3, 1984).available);
}

static void test_display_assignment_scaling_and_formatting()
{
    struct Case { float value, multiplier, offset; uint8_t decimals; const char *text; };
    const Case cases[] = {
        {123,0.5f,0,1,"61.5"}, {12.6f,1,0,1,"12.6"}, {85,1,0,0,"85"},
        {2500,0.001f,0,2,"2.50"}, {-105,1,20,0,"-85"}, {1000,1,0,0,"HI"},
        {999,1,0,0,"999"}, {99.9f,1,0,1,"99.9"}, {9.99f,1,0,2,"9.99"},
        {-99,1,0,0,"-99"}, {-9.9f,1,0,1,"-9.9"}, {-0.99f,1,0,2,"-.99"},
        {-100,1,0,0,"LO"}, {-10,1,0,1,"LO"}, {-1,1,0,2,"LO"},
        {99.95f,1,0,1,"HI"}, {1.25f,1,0,1,"1.3"}, {-1.25f,1,0,1,"-1.3"},
        {-0.001f,1,0,2,"0.00"}, {7,0,2,0,"2"}, {7,-1,0,0,"-7"}
    };
    for(const Case &item : cases) {
        ELRSDisplayConfig config = {1,item.decimals,item.multiplier,item.offset};
        ELRSTelemetrySample sample = {1,item.value,true,true,0};
        char text[8];
        elrsFormatTelemetry(config, sample, 0, text);
        TEST_ASSERT_EQUAL_STRING(item.text, text);
    }
    char text[8];
    ELRSDisplayConfig config = elrsDefaultDisplayConfig();
    TEST_ASSERT_EQUAL_UINT8(14, config.source);
    config.source = 1; config.multiplier = 0.5f; config.decimalPlaces = 1;
    ELRSTelemetrySample sample = {1,100,true,true,0};
    elrsFormatTelemetry(config, sample, 1, text);
    TEST_ASSERT_EQUAL_STRING("31.1", text);
    sample.available = false;
    elrsFormatTelemetry(config, sample, 0, text);
    TEST_ASSERT_EQUAL_STRING("---", text);
    config.source = 13;
    elrsFormatTelemetry(config, sample, 0, text);
    TEST_ASSERT_EQUAL_STRING("", text);
    config.source = 14;
    TEST_ASSERT_EQUAL_UINT8(0, elrsEffectiveDisplayConfig(config, false).source);
    TEST_ASSERT_EQUAL_UINT8(14, elrsEffectiveDisplayConfig(config, true).source);
    config.source = 99;
    TEST_ASSERT_FALSE(elrsIsValidDisplayConfig(config));
    config.source = 1; config.decimalPlaces = 3;
    TEST_ASSERT_FALSE(elrsIsValidDisplayConfig(config));
    config.decimalPlaces = 1; config.multiplier = 1001;
    TEST_ASSERT_FALSE(elrsIsValidDisplayConfig(config));
    config.multiplier = NAN;
    TEST_ASSERT_FALSE(elrsIsValidDisplayConfig(config));
    config = {0,2,100,500}; sample.available = true; sample.value = 12.6f;
    elrsFormatTelemetry(config, sample, 0, text);
    TEST_ASSERT_EQUAL_STRING("12.6", text); // Auto uses neutral scale and source precision.
    sample.value = INFINITY;
    elrsFormatTelemetry(config, sample, 0, text);
    TEST_ASSERT_EQUAL_STRING("---", text);
}

static void test_display_assignment_outage_recovery_units_and_overlays()
{
    FakeHost host;
    ELRSCrsfCore core;
    auto config = defaultConfig();
    config.displayConfig = {1,1,0.5f,0};
    config.propControls = true;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    TEST_ASSERT_TRUE(core.telemetryDisplayAssigned());
    host.queueFrame(makeFrame(0x02, {0,0,0,0,0,0,0,0,0x03,0xE8,0,0,0,0,0}));
    loopAtMs(core, host, 1200, 0);
    TEST_ASSERT_EQUAL_INT(0, host.displayShows);
    core.renderAssignedDisplay(host, 1200, 0);
    TEST_ASSERT_EQUAL_STRING("50.0", host.displayText.c_str());
    host.queueFrame(makeFrame(0x14, {0,0,88,0,0,0,0,0,0,0}));
    loopAtMs(core, host, 3200, 0);
    core.renderAssignedDisplay(host, 3200, 0);
    TEST_ASSERT_EQUAL_STRING("---", host.displayText.c_str());
    host.queueFrame(makeFrame(0x02, {0,0,0,0,0,0,0,0,0x03,0xE8,0,0,0,0,0}));
    loopAtMs(core, host, 3400, 0);
    core.renderAssignedDisplay(host, 3400, 0);
    TEST_ASSERT_EQUAL_STRING("50.0", host.displayText.c_str());
    config.displayConfig.source = 14;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 3500));
    TEST_ASSERT_FALSE(core.telemetryDisplayAssigned());
    const int shown = host.displayShows;
    core.renderAssignedDisplay(host, 4000, 0);
    TEST_ASSERT_EQUAL_INT(shown, host.displayShows);
    config.propControls = false; config.displayConfig.source = ELRS_DISPLAY_OFF;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_EQUAL_STRING("", host.displayText.c_str());
    loopAtMs(core, host, 30001, 1);
    TEST_ASSERT_EQUAL_STRING("BAT", host.displayText.c_str());
}

static void test_firma_rpm_uses_existing_display_for_actual_and_scaled_mph()
{
    for(uint8_t source : {15, 16}) {
        FakeHost host;
        ELRSCrsfCore core;
        auto config = defaultConfig();
        config.displayConfig = {source, 255, 1, 0};
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        // 10,000 eRPM / 2 pole pairs / 6.55 reduction, with 64 mm tires.
        host.queueFrame(makeFrame(0x0C, {0, 0, 0x27, 0x10}));
        loopAtMs(core, host, 1500, 0); // Startup ELR banner retains priority for one second.
        const auto sample = core.telemetrySample(source, 1500);
        TEST_ASSERT_TRUE(sample.available);
        TEST_ASSERT_FLOAT_WITHIN(0.001f, source == 15 ? 5.722172f : 57.22172f, sample.value);
        TEST_ASSERT_EQUAL_STRING(source == 15 ? "5.7" : "57.2", host.displayText.c_str());
    }
}

static void test_rpm_accepts_elrs_serial_sources_and_hott_update_interval()
{
    // SRXL2/Scorpion use 0; HoTT EAM/GAM/ESC use 1/2/3. CRSF permits any source ID.
    for(uint8_t id : {0, 1, 2, 3, 128, 255}) {
        FakeHost host;
        ELRSCrsfCore core;
        auto config = defaultConfig(); config.displayConfig = {15, 255, 1, 0};
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
        host.queueFrame(makeFrame(0x0C, {id, 0, 0x27, 0x10, 0x7F, 0xFF, 0xFF}));
        loopAtMs(core, host, 1500, 0);
        TEST_ASSERT_EQUAL_STRING("5.7", host.displayText.c_str()); // Use the first RPM, not RPM max/other sensors.
        loopAtMs(core, host, 6699, 0); // HoTT can leave unchanged RPM unsent for five seconds.
        TEST_ASSERT_TRUE(core.telemetrySample(15, 6699).available);
        host.queueFrame(makeFrame(0x0C, {id, 0, 0x27, 0x10, 0})); // Ignore trailing extension bytes.
        loopAtMs(core, host, 6700, 0);
        TEST_ASSERT_EQUAL_UINT32(0, core.telemetrySample(15, 6700).ageMs);
        loopAtMs(core, host, 12700, 0);
        TEST_ASSERT_FALSE(core.telemetrySample(15, 12700).available);
        loopAtMs(core, host, 6700, 0);
        TEST_ASSERT_FALSE(core.telemetrySample(15, 6700).available);
    }
}

static void test_rpm_accepts_elrs_mavlink_passthrough()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    // ELRS MAVLink RPM -> ArduPilot 0x500A: signed little-endian RPM/10 pairs.
    host.queueFrame(makeFrame(0x80, {0xF0, 0x0A, 0x50, 0xE8, 0x03, 0xD0, 0x07}));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 5.722172f, core.telemetrySample(15, 1500).value);
    host.queueFrame(makeFrame(0x80, {0xF2, 2, 0x01, 0x50, 0, 0, 0, 0, 0x0A, 0x50, 0x18, 0xFC, 0, 0}));
    loopAtMs(core, host, 1600, 0);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 5.722172f, core.telemetrySample(15, 1600).value); // -10,000 RPM.
    const std::vector<std::vector<uint8_t>> invalid = {
        {}, {0xF0}, {0xF0, 0x0A, 0x50, 0, 0, 0}, // Truncated single item.
        {0xF0, 0x01, 0x50, 0, 0, 0, 0}, // Another ArduPilot sensor.
        {0xF2, 0}, {0xF2, 2, 0x0A, 0x50, 0, 0, 0, 0}, // Invalid count/length.
        {0xF1, 0x0A, 0x50, 0, 0, 0, 0} // Status text, not RPM.
    };
    for(const auto &payload : invalid) host.queueFrame(makeFrame(0x80, payload));
    auto bad = makeFrame(0x80, {0xF0, 0x0A, 0x50, 0, 0, 0, 0}); bad.back() ^= 0xFF; host.queueFrame(bad);
    loopAtMs(core, host, 1700, 0);
    TEST_ASSERT_EQUAL_UINT32(100, core.telemetrySample(15, 1700).ageMs);
    host.queueFrame(makeFrame(0x80, {0xF0, 0x0A, 0x50, 0, 0, 0, 0}));
    loopAtMs(core, host, 1800, 0);
    TEST_ASSERT_EQUAL_FLOAT(0, core.telemetrySample(15, 1800).value);
}

static void test_rpm_presence_zero_reverse_and_independent_expiry()
{
    FakeHost host;
    ELRSCrsfCore core;
    TEST_ASSERT_TRUE(beginAt(core, host, defaultConfig(), 0));
    host.queueFrame(makeFrame(0x0C, {0, 0, 0, 0}));
    loopAtMs(core, host, 0, 0);
    TEST_ASSERT_TRUE(core.telemetrySample(15, 0).available);
    TEST_ASSERT_EQUAL_FLOAT(0, core.telemetrySample(15, 0).value);
    host.queueFrame(makeFrame(0x0C, {0, 0xFF, 0xD8, 0xF0})); // -10,000 RPM.
    loopAtMs(core, host, 200, 0);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 5.722172f, core.telemetrySample(15, 200).value);
    host.queueFrame(makeFrame(0x0C, {0, 0, 0}));
    host.queueFrame(makeFrame(0x0C, {0, 0}));
    auto bad = makeFrame(0x0C, {0, 0, 0, 0}); bad.back() ^= 0xFF;
    host.queueFrame(bad);
    host.queueFrame(makeFrame(0x08, {0,123,0,30,0,0,0,0}));
    loopAtMs(core, host, 6100, 0);
    TEST_ASSERT_EQUAL_UINT32(5900, core.telemetrySample(15, 6100).ageMs);
    loopAtMs(core, host, 6200, 0);
    TEST_ASSERT_FALSE(core.telemetrySample(15, 6200).available);
    TEST_ASSERT_TRUE(core.telemetrySample(3, 6200).available);
    loopAtMs(core, host, 200, 0); // The same counter value after a full wrap cannot revive expired RPM.
    TEST_ASSERT_FALSE(core.telemetrySample(15, 200).available);
}

static void test_rpm_vehicle_parameters_preview_and_existing_formatting()
{
    FakeHost host;
    ELRSCrsfCore core;
    auto config = defaultConfig();
    config.vehicleConfig = {4, 10.0f, 101.6f, 15.0f};
    config.displayConfig = {ELRS_DISPLAY_RPM_SCALED_MPH, 255, 1, 0};
    config.speedDisplayUnits = ELRS_SPEED_UNITS_MPH;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0));
    host.queueFrame(makeFrame(0x0C, {0, 0, 0x27, 0x10}));
    loopAtMs(core, host, 1500, 0);
    TEST_ASSERT_EQUAL_STRING("89.2", host.displayText.c_str());
    auto preview = config.vehicleConfig;
    preview.rpmType = ELRS_RPM_SHAFT;
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 11.899973f, core.telemetrySample(15, 1500, &preview).value);
    preview = config.vehicleConfig;
    preview.motorPoles = 8;
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.974993f, core.telemetrySample(15, 1500, &preview).value);
    preview = config.vehicleConfig; preview.tireDiameterMm = 203.2f;
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 11.899973f, core.telemetrySample(15, 1500, &preview).value);
    preview = config.vehicleConfig; preview.gearRatio = 20;
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 2.974993f, core.telemetrySample(15, 1500, &preview).value);
    for(int bad = 0; bad < 6; bad++) {
        preview = config.vehicleConfig;
        if(bad == 0) preview.motorPoles = 3;
        if(bad == 1) preview.gearRatio = 0;
        if(bad == 2) preview.tireDiameterMm = NAN;
        if(bad == 3) preview.scaleFactor = INFINITY;
        if(bad == 4) preview.tireDiameterMm = 0;
        if(bad == 5) preview.rpmType = 2;
        TEST_ASSERT_FALSE(core.telemetrySample(15, 1500, &preview).available);
    }
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 5.949986f, core.telemetrySample(15, 1500).value);
    host.queueFrame(makeFrame(0x0C, {0, 0x80, 0, 0})); // Minimum signed 24-bit RPM.
    loopAtMs(core, host, 1700, 0);
    TEST_ASSERT_EQUAL_STRING("HI", host.displayText.c_str());
}


static void test_sixteen_logic_slots_and_stable_source_ids()
{
    TEST_ASSERT_EQUAL_UINT8(16, ELRS_LOGIC_COUNT);
    TEST_ASSERT_EQUAL_UINT8(16, ELRS_MIX_COUNT);
    ELRSLogicConfig c = {};
    ELRSLogicInputs in = {{1500,1500,1500,1500},0,0xfff,true};
    c.rules[0] = {3,133,134,0,0};
    for(uint8_t i = 1; i < 16; i++) c.rules[i] = {3,(uint8_t)(16 + i + (i > 8)),133,0,0};
    TEST_ASSERT_TRUE(elrsIsValidLogicConfig(c));
    auto logical = elrsEvaluateLogic(c,in);
    TEST_ASSERT_EQUAL_UINT16(0xffff, logical.states);
    TEST_ASSERT_EQUAL_UINT16(0xffff, logical.valid);
    int16_t base[16]; for(auto &us : base) us = 1500;
    ELRSMixConfig mixes = {};
    mixes.lines[15] = {16,33,0,100,0,2};
    TEST_ASSERT_TRUE(elrsIsValidMixConfig(mixes));
    TEST_ASSERT_EQUAL_INT16(2000, elrsEvaluateMixes(mixes,in,logical,base,0).valuesUs[15]);
    mixes.lines[15].source = 161;
    TEST_ASSERT_EQUAL_INT16(1000, elrsEvaluateMixes(mixes,in,logical,base,0).valuesUs[15]);
    mixes.lines[15].source = 25;
    TEST_ASSERT_EQUAL_INT16(2000, elrsEvaluateMixes(mixes,in,logical,base,0).valuesUs[15]);
    mixes.lines[15].switchSource = 25;
    TEST_ASSERT_FALSE(elrsIsValidMixConfig(mixes));
    mixes.lines[15].switchSource = 0; mixes.lines[15].source = 34;
    TEST_ASSERT_FALSE(elrsIsValidMixConfig(mixes));
    for(uint8_t source : {25,26,27}) {
        auto bad = c; bad.rules[8].sourceA = source;
        TEST_ASSERT_FALSE(elrsIsValidLogicConfig(bad));
    }
    auto bad = c; bad.rules[15].sourceA = 33;
    TEST_ASSERT_FALSE(elrsIsValidLogicConfig(bad));
    c.rules[14] = {}; c.rules[15].sourceA = 160;
    logical = elrsEvaluateLogic(c,in);
    TEST_ASSERT_EQUAL_UINT16(0x3fff, logical.valid);
    TEST_ASSERT_EQUAL_UINT16(0x3fff, logical.states);
}

static void test_sixteen_multiply_lines_keep_wide_intermediates()
{
    TEST_ASSERT_EQUAL_UINT8(16, ELRS_MIX_COUNT);
    ELRSLogicInputs in = {{1500,1500,1500,1500},0,0xfff,true};
    ELRSLogicResult logical = {};
    ELRSMixConfig c = {};
    for(auto &line : c.lines) line = {1,25,0,100,100,1};
    int16_t base[16]; for(auto &us : base) us = 1500;
    base[0] = 2000;
    TEST_ASSERT_EQUAL_INT16(2000, elrsEvaluateMixes(c,in,logical,base,1).valuesUs[0]);
    base[0] = 1000;
    TEST_ASSERT_EQUAL_INT16(1000, elrsEvaluateMixes(c,in,logical,base,1).valuesUs[0]);
    c.lines[15] = {1,25,0,50,0,2};
    TEST_ASSERT_EQUAL_INT16(1750, elrsEvaluateMixes(c,in,logical,base,1).valuesUs[0]);
}

static void test_logic_thresholds_and_layout()
{
    static_assert(sizeof(ELRSLogicRule) == 5, "Compact logical rule");
    static_assert(sizeof(ELRSLogicConfig) == 5 * ELRS_LOGIC_COUNT, "Compact logical array");
    ELRSLogicConfig c = elrsDefaultLogicConfig();
    ELRSLogicInputs in = {{1500,1500,1500,1050},0,0xfff,true};
    TEST_ASSERT_EQUAL_UINT8(0, elrsEvaluateLogic(c,in).valid);
    c.rules[0] = {1,4,0,-90,0};
    TEST_ASSERT_TRUE(elrsIsValidLogicConfig(c));
    TEST_ASSERT_EQUAL_UINT8(1, elrsEvaluateLogic(c,in).valid);
    TEST_ASSERT_EQUAL_UINT8(0, elrsEvaluateLogic(c,in).states);
    in.axesUs[3]=1051;
    TEST_ASSERT_EQUAL_UINT8(1, elrsEvaluateLogic(c,in).states);
    c.rules[0].function=2; in.axesUs[3]=1050;
    TEST_ASSERT_EQUAL_UINT8(0, elrsEvaluateLogic(c,in).states);
    in.axesUs[3]=1049;
    TEST_ASSERT_EQUAL_UINT8(1, elrsEvaluateLogic(c,in).states);
    in.axesValid=false;
    TEST_ASSERT_EQUAL_UINT8(0, elrsEvaluateLogic(c,in).valid);
    for(int x : {-100,100}) {
        c.rules[0].threshold=x; TEST_ASSERT_TRUE(elrsIsValidLogicConfig(c));
    }
}

static void test_logic_truth_tables_gates_and_invalidity()
{
    const uint8_t truth[3][4]={{0,0,0,1},{0,1,1,1},{0,1,1,0}};
    ELRSLogicInputs in={{1700,1500,1500,1000},0,0xfff,true};
    for(int op=3;op<=5;op++) for(int mask=0;mask<4;mask++) {
        ELRSLogicConfig c={}; c.rules[0]={(uint8_t)op,5,6,0,0};
        in.switchStates=mask;
        TEST_ASSERT_EQUAL_UINT8(truth[op-3][mask],elrsEvaluateLogic(c,in).states);
        c.rules[0].sourceA=133;
        TEST_ASSERT_EQUAL_UINT8(truth[op-3][mask^1],elrsEvaluateLogic(c,in).states);
    }
    ELRSLogicConfig c={}; c.rules[0]={1,1,0,0,6};
    in.switchStates=0;
    TEST_ASSERT_EQUAL_UINT8(0,elrsEvaluateLogic(c,in).states);
    TEST_ASSERT_EQUAL_UINT8(1,elrsEvaluateLogic(c,in).valid);
    in.switchStates=2;
    TEST_ASSERT_EQUAL_UINT8(1,elrsEvaluateLogic(c,in).states);
    in.validSwitches &= ~2;
    TEST_ASSERT_EQUAL_UINT8(0,elrsEvaluateLogic(c,in).valid);
    c.rules[0].andSwitch=134;
    TEST_ASSERT_EQUAL_UINT8(0,elrsEvaluateLogic(c,in).valid);
    c.rules[0].andSwitch=0; c.rules[1]={3,9,17,0,0};
    in.switchStates=16; in.validSwitches=0xfff;
    TEST_ASSERT_EQUAL_UINT8(3,elrsEvaluateLogic(c,in).states);
    in.validSwitches &= ~16; c.rules[1].sourceA=137;
    TEST_ASSERT_EQUAL_UINT8(1,elrsEvaluateLogic(c,in).valid);
    c.rules[2]={4,146,5,0,0}; in.switchStates=1;
    TEST_ASSERT_EQUAL_UINT8(1,elrsEvaluateLogic(c,in).valid);
    c.rules[0]={};
    TEST_ASSERT_EQUAL_UINT8(0,elrsEvaluateLogic(c,in).valid);
}

static void test_logic_rejects_bad_sources_and_cycles()
{
    const ELRSLogicRule bad[]={{6,0,0,0,0},{1,129,0,0,0},{1,25,0,0,0},
        {3,1,5,0,0},{3,5,17,0,0},{3,5,18,0,0},{3,5,6,0,17},
        {1,1,0,101,0},{1,1,5,0,0},{3,5,6,1,0},{0,5,0,0,0}};
    for(const auto &rule:bad) {
        ELRSLogicConfig c={}; c.rules[0]=rule;
        TEST_ASSERT_FALSE(elrsIsValidLogicConfig(c));
    }
    ELRSLogicConfig c={}; c.rules[0]={1,1,0,0,0}; c.rules[1]={3,5,145,0,133};
    TEST_ASSERT_TRUE(elrsIsValidLogicConfig(c));
}


static void test_mix_weight_offset_order_and_limits()
{
    static_assert(sizeof(ELRSMixLine)==6,"Compact mixer line");
    static_assert(sizeof(ELRSMixConfig)==6 * ELRS_MIX_COUNT,"Compact mix array");
    ELRSMixConfig c=elrsDefaultMixConfig();
    ELRSLogicInputs in={{1700,1500,1500,1000},0,0xfff,true};
    ELRSLogicResult logic={1,1}; int16_t base[16];
    for(auto &v:base) v=1000; base[0]=1600;
    TEST_ASSERT_EQUAL_INT16(1600,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    c.lines[0]={1,25,0,50,-20,0};
    TEST_ASSERT_EQUAL_INT16(1750,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    c.lines[0]={1,25,0,50,0,1};
    TEST_ASSERT_EQUAL_INT16(1550,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    c.lines[0]={1,25,0,-100,0,2};
    TEST_ASSERT_EQUAL_INT16(1000,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    base[0]=2000; c.lines[0]={1,25,0,50,0,0}; c.lines[1]={1,25,0,-100,0,0};
    TEST_ASSERT_EQUAL_INT16(1750,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    c.lines[1].multiplex=2;
    TEST_ASSERT_EQUAL_INT16(1000,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    std::swap(c.lines[0],c.lines[1]);
    TEST_ASSERT_EQUAL_INT16(1250,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
    for(auto &line:c.lines) line={1,25,0,100,100,1};
    TEST_ASSERT_EQUAL_INT16(2000,elrsEvaluateMixes(c,in,logic,base,1).valuesUs[0]);
}

static void test_mix_sources_gates_and_unavailability()
{
    ELRSMixConfig c={}; c.lines[0]={9,17,0,100,0,2};
    ELRSLogicInputs in={{1700,1500,1500,1000},0,0xfff,true};
    ELRSLogicResult logic={1,1}; int16_t base[16]; for(auto &v:base)v=1000;
    TEST_ASSERT_EQUAL_INT16(2000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    logic.states=0;
    TEST_ASSERT_EQUAL_INT16(1000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    c.lines[0].source=145;
    TEST_ASSERT_EQUAL_INT16(2000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    logic.valid=0;
    TEST_ASSERT_EQUAL_UINT16(256,elrsEvaluateMixes(c,in,logic,base,0).invalidChannels);
    c.lines[1]={9,25,0,100,0,2};
    TEST_ASSERT_EQUAL_UINT16(256,elrsEvaluateMixes(c,in,logic,base,0).invalidChannels);
    c.lines[1]={}; c.lines[0].switchSource=5;
    TEST_ASSERT_EQUAL_UINT16(0,elrsEvaluateMixes(c,in,logic,base,0).invalidChannels);
    TEST_ASSERT_EQUAL_INT16(1500,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    TEST_ASSERT_EQUAL_INT16(1000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[7]);
    c.lines[0].switchSource=133; in.validSwitches=0xffe;
    TEST_ASSERT_EQUAL_UINT16(256,elrsEvaluateMixes(c,in,logic,base,0).invalidChannels);
    in.validSwitches=0xfff; c.lines[0]={9,1,0,100,0,2};
    TEST_ASSERT_EQUAL_INT16(1700,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    in.axesUs[0]=1501; c.lines[0].weight=-50;
    TEST_ASSERT_EQUAL_INT16(1500,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    in.axesUs[0]=-32768;
    TEST_ASSERT_EQUAL_UINT16(256,elrsEvaluateMixes(c,in,logic,base,0).invalidChannels);
    for(int source=5;source<=16;source++) {
        c.lines[0]={9,(uint8_t)source,0,100,0,2}; in.switchStates=(1<<(source-5));
        TEST_ASSERT_EQUAL_INT16(2000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
        c.lines[0].source |= 128;
        TEST_ASSERT_EQUAL_INT16(1000,elrsEvaluateMixes(c,in,logic,base,0).valuesUs[8]);
    }
}

static void test_mix_rejects_malformed_lines()
{
    const ELRSMixLine bad[]={{17,25,0,100,0,0},{1,0,0,100,0,0},{1,34,0,100,0,0},
        {1,153,0,100,0,0},{1,129,0,100,0,0},{1,25,1,100,0,0},
        {1,25,0,101,0,0},{1,25,0,100,-101,0},{1,25,0,100,0,3},{0,25,0,0,0,0}};
    for(const auto &line:bad){ELRSMixConfig c={};c.lines[0]=line;TEST_ASSERT_FALSE(elrsIsValidMixConfig(c));}
    ELRSMixConfig c={}; c.lines[0]={1,24,152,100,0,2}; c.lines[1]=c.lines[0];
    TEST_ASSERT_TRUE(elrsIsValidMixConfig(c));
}


static void test_logic_mix_core_chain_and_post_mix_limits()
{
    FakeHost host; ELRSCrsfCore core; auto c=defaultConfig();
    host.axes[AXIS_AILERON]=2047; host.axes[AXIS_THROTTLE]=1024; host.packStates=1;
    c.logic.rules[0]={2,4,0,-90,0}; c.logic.rules[1]={3,9,17,0,0};
    c.mixes.lines[0]={9,18,0,100,0,2}; c.mixes.lines[1]={10,18,0,100,0,2};
    c.mixes.lines[2]={1,1,17,50,0,2};
    c.outputLimits[AXIS_AILERON]={1200,1700};
    TEST_ASSERT_TRUE(core.begin(host,c,0)); host.axes[AXIS_THROTTLE]=0; loopAt(core,host,20,20000);
    TEST_ASSERT_EQUAL_UINT16(1811,core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811,core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(1155,core.channelAt(0)); // Half input, then destination limits once.
    host.axes[AXIS_THROTTLE]=2047; loopAt(core,host,40,40000);
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(9));
    TEST_ASSERT_EQUAL_UINT16(1319,core.channelAt(0)); // Inactive gate restores full base travel.
}

static void test_mix_core_stale_inputs_selftest_and_corrupt_config()
{
    FakeHost host; ELRSCrsfCore core; auto c=defaultConfig(); host.packStates=1;
    c.logic.rules[0]={3,9,9,0,0}; c.mixes.lines[0]={9,145,0,100,0,2};
    c.mixes.lines[1]={1,25,0,100,0,2};
    TEST_ASSERT_TRUE(core.begin(host,c,0)); loopAt(core,host,20,20000);
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811,core.channelAt(0));
    host.packAvailable=false; loopAt(core,host,40,40000);
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(8)); // Invalid !L01 cannot activate.
    host.axesAvailable=false; loopAt(core,host,500,500000);
    TEST_ASSERT_EQUAL_UINT16(992,core.channelAt(0)); // MAX cannot defeat ADC neutral.
    core.startSelfTest(510); loopAt(core,host,520,520000);
    TEST_ASSERT_EQUAL_UINT16(1811,core.channelAt(4));
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(992,core.channelAt(0));
    c.logic.rules[0].function=6; host.packAvailable=true; host.axesAvailable=true;
    ELRSCrsfCore fallback; TEST_ASSERT_TRUE(fallback.begin(host,c,0)); loopAt(fallback,host,20,20000);
    TEST_ASSERT_EQUAL_UINT16(1811,fallback.channelAt(8)); // Original physical map survives invalid new block.
}

static void test_mix_core_none_sources_calibration_and_prop_mode()
{
    for(bool prop:{false,true}) {
        FakeHost host; ELRSCrsfCore core; auto c=defaultConfig(); c.propControls=prop;
        c.inputRouting.aileronChannel=0; host.axes[AXIS_AILERON]=2047;
        c.mixes.lines[0]={9,1,0,50,0,2};
        TEST_ASSERT_TRUE(core.begin(host,c,0)); loopAt(core,host,20,20000);
        TEST_ASSERT_EQUAL_UINT16(1401,core.channelAt(8));
        TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(0));
        if(!prop) {
            unsigned long now=30; calibrationPress(core,host,now,true);
            TEST_ASSERT_TRUE(core.isCalibrating());
            TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(8));
        }
    }
}

static void test_throttle_stays_neutral_until_calibrated_center()
{
    FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
    host.axes[AXIS_THROTTLE] = 0;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    TEST_ASSERT_FALSE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.throttleChannel - 1));

    host.axes[AXIS_THROTTLE] = 1024;
    loopAt(core, host, 20, 20000);
    TEST_ASSERT_TRUE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.throttleChannel - 1));

    host.axes[AXIS_THROTTLE] = 1400;
    loopAt(core, host, 40, 40000);
    TEST_ASSERT_TRUE(core.channelAt(config.inputRouting.throttleChannel - 1) > 992);
}

static void test_throttle_unlock_requires_raw_and_filtered_center()
{
    FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
    host.axes[AXIS_THROTTLE] = 1022; // Filtered lag appears inside the default center band.
    host.useRawThrottleOverride = true;
    host.rawThrottleOverride = 1280; // Completed physical ADC sample remains far from center.
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    TEST_ASSERT_FALSE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.throttleChannel - 1));

    host.axes[AXIS_THROTTLE] = 1024;
    host.rawThrottleOverride = 1024;
    loopAt(core, host, 20, 20000);
    TEST_ASSERT_TRUE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.throttleChannel - 1));
}

static void test_throttle_lock_uses_profile_center_and_protects_mix_outputs()
{
    for(bool reverse : {false, true}) {
        FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
        config.axisProfiles[AXIS_THROTTLE] = {100, 1100, 2000, (uint16_t)reverse, 12, 0};
        config.inputRouting.throttleChannel = 5;
        for(uint8_t &channel : config.switchRouting.channels) channel = 0;
        config.mixes.lines[0] = {5, 25, 0, 100, 30, 2};
        config.mixes.lines[1] = {7, 4, 0, 100, 20, 2};
        host.axes[AXIS_THROTTLE] = reverse ? 2000 : 100;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
        TEST_ASSERT_FALSE(core.throttleReady());
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(4));
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(6));

        host.axes[AXIS_THROTTLE] = 1100;
        loopAt(core, host, 20, 20000);
        TEST_ASSERT_TRUE(core.throttleReady());
        host.axes[AXIS_THROTTLE] = reverse ? 1400 : 800;
        loopAt(core, host, 40, 40000);
        TEST_ASSERT_TRUE(core.channelAt(4) > 992);
        TEST_ASSERT_TRUE(core.channelAt(6) != 992);
    }
}

static void test_jitter_tolerance_cannot_unlock_throttle_at_an_endpoint()
{
    for(bool reverse : {false, true}) for(int sample : {1000, 1001, 1009, 1011, 1019, 1020}) {
        FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
        config.axisProfiles[AXIS_THROTTLE] = {1000, 1010, 1020, (uint16_t)reverse, 0, 0};
        config.adcHysteresis = 32;
        config.throttleIdleDeadband = 32;
        if(sample == (reverse ? 1009 : 1011)) continue; // Only one side has an idle band.
        host.axes[AXIS_THROTTLE] = sample;
        TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
        TEST_ASSERT_FALSE(core.throttleReady());
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
        host.axes[AXIS_THROTTLE] = 1010;
        loopAt(core, host, 20, 20000);
        TEST_ASSERT_TRUE(core.throttleReady());
        TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(2));
    }
}

static void test_locked_throttle_cannot_activate_logical_switches()
{
    FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
    config.logic.rules[0] = {1, 4, 0, 50, 0};
    config.mixes.lines[0] = {9, 145, 0, 100, 0, 2}; // !L01
    config.mixes.lines[1] = {10, 25, 145, 100, 0, 2};
    host.axes[AXIS_THROTTLE] = 2047;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    TEST_ASSERT_FALSE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(9));
    host.axes[AXIS_THROTTLE] = 1024;
    loopAt(core, host, 20, 20000);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(8));
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(9));
}

static void test_throttle_relocks_after_service_gap_until_center_recovered()
{
    FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
    host.axes[AXIS_THROTTLE] = 1024;
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    TEST_ASSERT_TRUE(core.throttleReady());

    host.axesPending = true;
    loopAt(core, host, 120, 120000);
    TEST_ASSERT_FALSE(core.throttleReady());
    host.axesPending = false;
    host.axes[AXIS_THROTTLE] = 0;
    loopAt(core, host, 140, 140000);
    TEST_ASSERT_FALSE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(config.inputRouting.throttleChannel - 1));

    host.axes[AXIS_THROTTLE] = 1024;
    loopAt(core, host, 160, 160000);
    TEST_ASSERT_TRUE(core.throttleReady());

    FakeHost gapHost; ELRSCrsfCore gapCore;
    gapHost.axes[AXIS_THROTTLE] = 1024;
    TEST_ASSERT_TRUE(beginAt(gapCore, gapHost, config, 0, 0));
    TEST_ASSERT_TRUE(gapCore.throttleReady());
    gapHost.setTime(120, 120000);
    TEST_ASSERT_FALSE(gapCore.throttleReady());
    gapHost.axes[AXIS_THROTTLE] = 1500;
    loopAt(gapCore, gapHost, 120, 120000);
    TEST_ASSERT_FALSE(gapCore.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, gapCore.channelAt(config.inputRouting.throttleChannel - 1));

    FakeHost errorHost; ELRSCrsfCore errorCore;
    errorHost.axes[AXIS_THROTTLE] = 1024;
    TEST_ASSERT_TRUE(beginAt(errorCore, errorHost, config, 0, 0));
    TEST_ASSERT_TRUE(errorCore.throttleReady());
    errorHost.axesAvailable = false;
    loopAt(errorCore, errorHost, 20, 20000);
    TEST_ASSERT_FALSE(errorCore.throttleReady());
    errorHost.axesAvailable = true;
    errorHost.axes[AXIS_THROTTLE] = 0;
    loopAt(errorCore, errorHost, 40, 40000);
    TEST_ASSERT_FALSE(errorCore.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, errorCore.channelAt(config.inputRouting.throttleChannel - 1));
    errorHost.axes[AXIS_THROTTLE] = 1024;
    loopAt(errorCore, errorHost, 60, 60000);
    TEST_ASSERT_TRUE(errorCore.throttleReady());
}

static void test_throttle_self_test_keeps_direct_mixes_neutral_while_locked()
{
    FakeHost host; ELRSCrsfCore core; auto config = defaultConfig();
    host.axes[AXIS_THROTTLE] = 0;
    config.mixes.lines[0] = {5, 4, 0, 100, 0, 2};
    config.mixes.lines[1] = {7, 4, 0, 100, 0, 2};
    TEST_ASSERT_TRUE(beginAt(core, host, config, 0, 0));
    TEST_ASSERT_FALSE(core.throttleReady());

    core.startSelfTest(10);
    loopAt(core, host, 20, 20000);
    TEST_ASSERT_FALSE(core.throttleReady());
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(4));
    TEST_ASSERT_EQUAL_UINT16(992, core.channelAt(6));
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(5)); // Unrelated switch output keeps self-test behavior.
}


static void timeTravelSpeed(ELRSCrsfCore &core, FakeHost &host, unsigned now, uint16_t kmh10)
{
    host.queueFrame(makeFrame(0x02, {0,0,0,0,0,0,0,0,(uint8_t)(kmh10 >> 8),(uint8_t)kmh10,0,0,3,232,0}));
    loopAt(core, host, now, now * 1000);
    loopAt(core, host, now + 1, (now + 1) * 1000);
}

static void test_time_travel_lights_follow_sound_and_rearm_below_88()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.timeTravel = {1,16}; config.displayConfig.source = ELRS_DISPLAY_GPS_SPEED;
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    timeTravelSpeed(core, host, 100, 879);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15));
    TEST_ASSERT_EQUAL_INT(0, host.soundRequests);
    timeTravelSpeed(core, host, 200, 880);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15)); // Wait for actual playback.
    host.soundPending = false; host.soundPlaying = true;
    loopAt(core, host, 210, 210000);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
    timeTravelSpeed(core, host, 220, 600); // Slowing down must not truncate playback.
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
    timeTravelSpeed(core, host, 230, 900);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
    host.soundPlaying = false;
    loopAt(core, host, 240, 240000);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15));
    timeTravelSpeed(core, host, 250, 900);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
    timeTravelSpeed(core, host, 260, 870);
    timeTravelSpeed(core, host, 270, 900);
    TEST_ASSERT_EQUAL_INT(2, host.soundRequests);
    host.soundPending = false; // Missing file / failed start.
    loopAt(core, host, 280, 280000);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15));
}

static void test_time_travel_preserves_each_manual_switch_before_and_after_sound()
{
    for(int input = 0; input < ELRS_SWITCH_INPUT_COUNT; ++input) {
        ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
        config.timeTravel = {1,16}; config.displayConfig.source = ELRS_DISPLAY_GPS_SPEED;
        config.switchRouting = {};
        config.switchRouting.channels[input] = 16;
        TEST_ASSERT_TRUE(core.begin(host, config, 0));
        host.stop = input == 0; host.fakePower = input == 1;
        host.buttonA = input == 2; host.buttonB = input == 3;
        host.packStates = input >= 4 ? 1 << (input - 4) : 0;
        timeTravelSpeed(core, host, 100, 870);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
        TEST_ASSERT_EQUAL_INT(0, host.soundRequests);
        timeTravelSpeed(core, host, 200, 880);
        TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
        host.soundPending = false; host.soundPlaying = true;
        loopAt(core, host, 220, 220000);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
        host.soundPlaying = false;
        loopAt(core, host, 240, 240000);
        TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
        TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
        host.stop = host.fakePower = host.buttonA = host.buttonB = false;
        host.packStates = 0;
        loopAt(core, host, 260, 260000);
        TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15));
    }
}

static void test_time_travel_disabled_and_unsafe_channels_leave_outputs_alone()
{
    for(int scenario = 0; scenario < 4; ++scenario) {
        ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
        config.timeTravel = {(uint8_t)(scenario != 0),(uint8_t)(scenario == 1 ? 3 : 16)};
        if(scenario == 2) config.mixes.lines[0] = {16,4,0,100,0,2};
        if(scenario == 3) config.timeTravel.channel = 17;
        TEST_ASSERT_TRUE(core.begin(host, config, 0));
        timeTravelSpeed(core, host, 100, 800); timeTravelSpeed(core, host, 200, 900);
        TEST_ASSERT_EQUAL_INT(0, host.soundRequests);
    }
}

static void test_time_travel_units_stale_and_non_speed_telemetry()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.timeTravel = {1,16}; config.speedDisplayUnits = ELRS_SPEED_UNITS_MPH;
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    timeTravelSpeed(core, host, 100, 1400);
    TEST_ASSERT_EQUAL_INT(0, host.soundRequests);
    timeTravelSpeed(core, host, 200, 1420);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
    host.soundPending = false;
    loopAt(core, host, 2300, 2300000);
    timeTravelSpeed(core, host, 2400, 1420);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests); // Stale data does not rearm.
    FakeHost link; ELRSCrsfCore linkCore;
    TEST_ASSERT_TRUE(linkCore.begin(link, config, 0));
    link.queueFrame(makeFrame(0x14, {0,0,99,0,0,0,0,0,0,0}));
    loopAt(linkCore, link, 100, 100000); loopAt(linkCore, link, 200, 200000);
    TEST_ASSERT_EQUAL_INT(0, link.soundRequests);
}

static void test_time_travel_prop_speed_and_self_test_cancel()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.propControls = true; config.timeTravel = {1,16};
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    host.simulatedSpeed = 87; loopAt(core, host, 100, 100000);
    host.simulatedSpeed = 88; loopAt(core, host, 200, 200000);
    TEST_ASSERT_EQUAL_INT(1, host.soundRequests);
    host.soundPending = false; host.soundPlaying = true;
    loopAt(core, host, 210, 210000);
    TEST_ASSERT_EQUAL_UINT16(1811, core.channelAt(15));
    core.startSelfTest(220); loopAt(core, host, 220, 220000);
    TEST_ASSERT_FALSE(host.soundPlaying);
    TEST_ASSERT_EQUAL_UINT16(172, core.channelAt(15));
}


static void test_time_travel_rpm_scaled_speed_and_reserved_stop_channel()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.timeTravel = {1,5}; config.displayConfig = {ELRS_DISPLAY_RPM_SCALED_MPH,255,1,0};
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    host.queueFrame(makeFrame(0x0C, {0,0,0x27,0x10})); // 57.2 scaled mph.
    loopAt(core,host,100,100000); loopAt(core,host,101,101000);
    host.queueFrame(makeFrame(0x0C, {0,0,0x3E,0x80})); // 91.6 scaled mph: skip straight past 88.
    loopAt(core,host,200,200000); loopAt(core,host,201,201000);
    TEST_ASSERT_EQUAL_INT(1,host.soundRequests);
    host.soundPending=false; host.soundPlaying=true;
    loopAt(core,host,210,210000); TEST_ASSERT_EQUAL_UINT16(1811,core.channelAt(4));
    core.startSelfTest(220); loopAt(core,host,220,220000);
    TEST_ASSERT_FALSE(host.soundPlaying);
    TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(4));
}

static void test_time_travel_startup_above_88_and_maintenance_do_not_trigger()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.timeTravel = {1,16}; config.displayConfig = {ELRS_DISPLAY_GPS_SPEED,1,2,0};
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    timeTravelSpeed(core,host,100,450); TEST_ASSERT_EQUAL_INT(0,host.soundRequests);
    timeTravelSpeed(core,host,200,430); timeTravelSpeed(core,host,300,440);
    TEST_ASSERT_EQUAL_INT(1,host.soundRequests);
    host.soundPending=false; host.soundPlaying=true;
    core.setDeviceConfigAccess(true,false); loopAt(core,host,310,310000);
    TEST_ASSERT_FALSE(host.soundPlaying); TEST_ASSERT_EQUAL_UINT16(172,core.channelAt(15));
    timeTravelSpeed(core,host,320,430); timeTravelSpeed(core,host,330,450);
    TEST_ASSERT_EQUAL_INT(1,host.soundRequests);
}

static void test_time_travel_uses_rounded_segment_display_value()
{
    ELRSCrsfCore core; FakeHost host; auto config = defaultConfig();
    config.timeTravel = {1,16}; config.displayConfig = {ELRS_DISPLAY_GPS_SPEED,1,1,0.06f};
    TEST_ASSERT_TRUE(core.begin(host, config, 0));
    timeTravelSpeed(core,host,100,878); // 87.86 displays 87.9.
    TEST_ASSERT_EQUAL_INT(0,host.soundRequests);
    timeTravelSpeed(core,host,200,879); // 87.96 displays 88.0.
    TEST_ASSERT_EQUAL_INT(1,host.soundRequests);
}

int main(int argc, char **argv)
{
    (void)argc;
    // The production changes these catch are lost hysteresis, stale held state, and missing idle mapping.
    (void)argv;

    UNITY_BEGIN();
    RUN_TEST(test_time_travel_preserves_each_manual_switch_before_and_after_sound);
    RUN_TEST(test_time_travel_uses_rounded_segment_display_value);
    RUN_TEST(test_time_travel_rpm_scaled_speed_and_reserved_stop_channel);
    RUN_TEST(test_time_travel_startup_above_88_and_maintenance_do_not_trigger);
    RUN_TEST(test_time_travel_lights_follow_sound_and_rearm_below_88);
    RUN_TEST(test_time_travel_disabled_and_unsafe_channels_leave_outputs_alone);
    RUN_TEST(test_time_travel_units_stale_and_non_speed_telemetry);
    RUN_TEST(test_time_travel_prop_speed_and_self_test_cancel);
    RUN_TEST(test_logic_mix_core_chain_and_post_mix_limits);
    RUN_TEST(test_mix_core_stale_inputs_selftest_and_corrupt_config);
    RUN_TEST(test_mix_core_none_sources_calibration_and_prop_mode);
    RUN_TEST(test_throttle_stays_neutral_until_calibrated_center);
    RUN_TEST(test_throttle_unlock_requires_raw_and_filtered_center);
    RUN_TEST(test_throttle_lock_uses_profile_center_and_protects_mix_outputs);
    RUN_TEST(test_locked_throttle_cannot_activate_logical_switches);
    RUN_TEST(test_jitter_tolerance_cannot_unlock_throttle_at_an_endpoint);
    RUN_TEST(test_throttle_relocks_after_service_gap_until_center_recovered);
    RUN_TEST(test_throttle_self_test_keeps_direct_mixes_neutral_while_locked);
    RUN_TEST(test_mix_weight_offset_order_and_limits);
    RUN_TEST(test_mix_sources_gates_and_unavailability);
    RUN_TEST(test_mix_rejects_malformed_lines);
    RUN_TEST(test_sixteen_logic_slots_and_stable_source_ids);
    RUN_TEST(test_sixteen_multiply_lines_keep_wide_intermediates);
    RUN_TEST(test_logic_thresholds_and_layout);
    RUN_TEST(test_logic_truth_tables_gates_and_invalidity);
    RUN_TEST(test_logic_rejects_bad_sources_and_cycles);
    RUN_TEST(test_firma_rpm_uses_existing_display_for_actual_and_scaled_mph);
    RUN_TEST(test_rpm_accepts_elrs_serial_sources_and_hott_update_interval);
    RUN_TEST(test_rpm_accepts_elrs_mavlink_passthrough);
    RUN_TEST(test_rpm_presence_zero_reverse_and_independent_expiry);
    RUN_TEST(test_rpm_vehicle_parameters_preview_and_existing_formatting);
    RUN_TEST(test_display_assignment_scaling_and_formatting);
    RUN_TEST(test_display_assignment_outage_recovery_units_and_overlays);
    RUN_TEST(test_telemetry_samples_decode_supported_numeric_sources);
    RUN_TEST(test_telemetry_samples_track_presence_freshness_and_invalid_fields);
    RUN_TEST(test_none_routing_preserves_multiple_disabled_inputs);
    RUN_TEST(test_none_switch_keeps_local_actions_and_other_channels_independent);
    RUN_TEST(test_none_gimbals_leave_free_channels_and_preserve_assigned_axes);
    RUN_TEST(test_none_frees_channels_for_other_input_types);
    RUN_TEST(test_all_none_configuration_survives_sanitizing_and_core_modes);
    RUN_TEST(test_local_actions_require_release_after_startup_and_suppression);
    RUN_TEST(test_local_actions_opt_in_and_ignore_failed_pack_reads);
    RUN_TEST(test_local_actions_require_release_after_calibration);
    RUN_TEST(test_prop_controls_keep_display_leds_and_calibration_while_transmitting);
    RUN_TEST(test_adc_fault_and_self_test_keep_remapped_throttle_neutral);
    RUN_TEST(test_hysteresis_returns_to_neutral_for_all_profile_directions);
    RUN_TEST(test_gimbal_curve_values_and_bounds);
    RUN_TEST(test_gimbal_curve_matches_original_integer_rounding);
    RUN_TEST(test_throttle_curves_preserve_idle_center_and_endpoints);
    RUN_TEST(test_gimbal_curves_keep_direct_safe_outputs_and_reseed_on_recovery);
    RUN_TEST(test_gimbal_curves_preserve_neutral_direction_and_deadbands);
    RUN_TEST(test_gimbal_curve_sanitization_preserves_profiles);
    RUN_TEST(test_gimbal_curves_are_independent_and_follow_channel_routing);
    RUN_TEST(test_switch_mapping_routes_each_input_without_leaking_old_channels);
    RUN_TEST(test_switch_mapping_preserves_self_test_and_buttonpack_fallback);
    RUN_TEST(test_switch_mapping_rejects_duplicates_and_invalid_channels);
    RUN_TEST(test_all_inputs_can_use_every_channel_without_collisions);
    RUN_TEST(test_throttle_idle_entry_bypasses_hysteresis);
    RUN_TEST(test_throttle_idle_band_preserves_center_deadband_endpoints);
    RUN_TEST(test_input_tolerances_are_adjustable_and_can_be_disabled);
    RUN_TEST(test_throttle_idle_band_preserves_narrow_profiles);
    RUN_TEST(test_hysteresis_holds_jitter_and_tracks_slow_motion);
    RUN_TEST(test_hysteresis_reaches_endpoints_and_reseeds_after_error);
    RUN_TEST(test_throttle_idle_band_handles_all_profile_directions);
    RUN_TEST(test_pending_calibration_capture_is_fresh_and_advances_once);
    RUN_TEST(test_pending_calibration_capture_error_timeout_and_cancellation);
    RUN_TEST(test_invalid_button_calibration_preserves_minimum_throttle);
    RUN_TEST(test_failed_button_capture_does_not_advance_calibration);
    RUN_TEST(test_valid_descending_button_calibration_is_saved);
    RUN_TEST(test_failed_button_calibration_save_reports_error);
    RUN_TEST(test_transport_sends_across_micros_rollover);
    RUN_TEST(test_malformed_parameter_reply_keeps_retries_active);
    RUN_TEST(test_service_reply_window_and_echo_cross_millis_rollover);
    RUN_TEST(test_delayed_outbound_frames_do_not_count_as_module_replies);
    RUN_TEST(test_oversized_parameter_restarts_from_chunk_zero_and_recovers);
    RUN_TEST(test_tx_deadline_advances_past_real_io_completion);
    RUN_TEST(test_late_tx_preserves_receive_opportunity);
    RUN_TEST(test_bounded_polling_jitter_keeps_healthy_tx_cadence);
    RUN_TEST(test_full_logic_mixes_keep_costed_500hz_io_cadence);
    RUN_TEST(test_tx_pacing_retains_fractional_periods_and_rollover);
    RUN_TEST(test_costed_service_slots_keep_rc_and_real_reply_deadlines);
    RUN_TEST(test_pending_axes_keep_filter_and_rc_slots);
    RUN_TEST(test_new_identical_samples_and_separate_input_rollover);
    RUN_TEST(test_rc_frame_packing_and_driver_enable);
    RUN_TEST(test_transport_inversion_setting_is_passed_to_hal);
    RUN_TEST(test_transport_debug_suppresses_raw_frame_dumps_by_default);
    RUN_TEST(test_transport_raw_frame_dump_requires_explicit_opt_in);
    RUN_TEST(test_transport_raw_frame_dump_logs_non_rc_replies_only);
    RUN_TEST(test_ads1015_single_ended_config_uses_4v096_range);
    RUN_TEST(test_adc_debug_log_only_emits_on_axis_change);
    RUN_TEST(test_light_iir_filter_moves_quarter_step_toward_sample);
    RUN_TEST(test_light_iir_filter_converges_on_small_stable_changes);
    RUN_TEST(test_one_euro_filter_suppresses_jitter_and_tracks_steps);
    RUN_TEST(test_output_limits_scale_each_side_of_neutral);
    RUN_TEST(test_output_limits_validate_and_clamp);
    RUN_TEST(test_output_limits_follow_axes_through_reverse_and_routing);
    RUN_TEST(test_output_limits_preserve_safe_neutral_and_idle);
    RUN_TEST(test_output_limits_runtime_invalid_pairs_use_defaults);
    RUN_TEST(test_input_model_center_maps_to_1500_us);
    RUN_TEST(test_input_model_min_max_map_to_1000_and_2000_us);
    RUN_TEST(test_input_model_reverse_flips_output);
    RUN_TEST(test_input_model_1500_us_maps_to_crsf_mid_ticks);
    RUN_TEST(test_input_model_deadband_holds_output_at_1500_us_near_center);
    RUN_TEST(test_input_model_deadband_only_affects_center_band);
    RUN_TEST(test_input_model_default_profile_matches_raw_adc_defaults);
    RUN_TEST(test_input_model_raw_three_point_profile_maps_exact_endpoints_and_center);
    RUN_TEST(test_input_model_descending_raw_profile_maps_exact_endpoints_and_center);
    RUN_TEST(test_input_model_descending_raw_profile_can_be_reversed);
    RUN_TEST(test_input_model_default_gimbal_routing_matches_current_banner_order);
    RUN_TEST(test_input_model_invalid_profile_normalizes_to_default);
    RUN_TEST(test_input_model_invalid_routing_normalizes_to_default);
    RUN_TEST(test_input_model_duplicate_routing_normalizes_to_default);
    RUN_TEST(test_echoed_tx_frame_is_ignored_as_reply);
    RUN_TEST(test_delayed_echoed_tx_frame_is_ignored_as_reply);
    RUN_TEST(test_rc_frames_do_not_arm_reply_timeouts);
    RUN_TEST(test_service_frame_reply_timeout_is_reported);
    RUN_TEST(test_service_reply_without_telemetry_does_not_report_replies_lost);
    RUN_TEST(test_unknown_frame_updates_raw_frame_status);
    RUN_TEST(test_packet_rate_scheduler_50_100_150_250hz);
    RUN_TEST(test_elrs_crsf_baud_matches_expresslrs_external_module_rate_requirements);
    RUN_TEST(test_invalid_packet_rate_uses_default_baud);
    RUN_TEST(test_500hz_shared_bus_uses_longer_reply_window);
    RUN_TEST(test_shared_bus_driver_turnaround_guards_are_nonzero);
    RUN_TEST(test_self_test_emits_known_frame);
    RUN_TEST(test_channel_packing_matches_wire_bytes_and_respects_buffer_size);
    RUN_TEST(test_adc_missing_at_boot_sets_fault_and_safe_channels);
    RUN_TEST(test_adc_stale_after_valid_samples_uses_safe_fallback);
    RUN_TEST(test_button_pack_stale_holds_last_valid_states);
    RUN_TEST(test_button_pack_missing_at_boot_defaults_low);
    RUN_TEST(test_status_fault_transitions_clear_on_recovery);
    RUN_TEST(test_control_mapping_and_reversed_axis_calibration);
    RUN_TEST(test_axis_order_aileron_elevator_throttle_rudder_matches_runtime_banner);
    RUN_TEST(test_nondefault_axis_profile_changes_runtime_output_scaling);
    RUN_TEST(test_out_of_range_axis_profile_is_sanitized_before_runtime_mapping);
    RUN_TEST(test_gimbal_routing_collision_uses_defaults);
    RUN_TEST(test_telemetry_parsing_and_bad_crc_rejection);
    RUN_TEST(test_non_c8_sync_frame_is_accepted);
    RUN_TEST(test_parser_recovers_after_garbage_before_valid_frame);
    RUN_TEST(test_parser_recovers_after_bad_crc_followed_by_valid_frame);
    RUN_TEST(test_parser_resyncs_link_stats_inside_bad_crc_candidate);
    RUN_TEST(test_parser_resyncs_device_info_inside_bad_crc_candidate);
    RUN_TEST(test_parser_rejects_unsupported_sync_in_recovered_suffix);
    RUN_TEST(test_parser_keeps_multiple_valid_embedded_frames);
    RUN_TEST(test_parser_keeps_delayed_uart_remainder_of_valid_frame);
    RUN_TEST(test_parser_bounds_rx_bytes_per_loop);
    RUN_TEST(test_comm_codes_show_no_sync_until_valid_frame);
    RUN_TEST(test_lost_telemetry_sets_los_until_valid_frame);
    RUN_TEST(test_crc_burst_sets_crc_comm_code);
    RUN_TEST(test_frame_burst_sets_frm_comm_code);
    RUN_TEST(test_display_policy_prefers_gps_then_airspeed_then_link_quality);
    RUN_TEST(test_speed_units_default_to_kmh);
    RUN_TEST(test_speed_display_can_convert_kmh_to_mph);
    RUN_TEST(test_battery_overlay_beats_comm_overlay);
    RUN_TEST(test_calibration_prompt_beats_comm_overlay);
    RUN_TEST(test_adc_overlay_beats_comm_overlay);
    RUN_TEST(test_button_pack_overlay_beats_comm_overlay);
    RUN_TEST(test_battery_overlay_and_calibration_prompt_still_override_normal_display);
    RUN_TEST(test_expired_overlays_do_not_return_after_millis_rollover);
    RUN_TEST(test_adc_overlay_expires_across_millis_rollover);
    RUN_TEST(test_comm_overlay_expires_across_millis_rollover);
    RUN_TEST(test_telemetry_received_at_millis_zero_is_fresh);
    RUN_TEST(test_self_test_expires_across_millis_rollover);
    RUN_TEST(test_device_scan_routes_tx_and_rx);
    RUN_TEST(test_chunk_retry_does_not_duplicate);
    RUN_TEST(test_field_options_keep_empty_indices);
    RUN_TEST(test_parameter_read_has_total_deadline_even_when_chunks_arrive);
    RUN_TEST(test_descriptor_limits_and_hidden_types);
    RUN_TEST(test_field_decoder_handles_signed_integer_and_family_options);
    RUN_TEST(test_transport_service_queue_cannot_overwrite_and_reports_actual_send);
    RUN_TEST(test_crsf_reply_is_not_rf_connection);
    RUN_TEST(test_off_race_stale_status_blocks_mutation);
    RUN_TEST(test_final_ch5_blocks_stop_named_safe);
    RUN_TEST(test_unsafe_transition_cancels_unsent_write);
    RUN_TEST(test_core_rechecks_fresh_radio_status_before_mutation_tx);
    RUN_TEST(test_readback_rejection_is_not_success);
    RUN_TEST(test_write_requires_same_descriptor_on_readback);
    RUN_TEST(test_profile_selection_rejects_repurposed_field);
    RUN_TEST(test_failed_profile_refresh_invalidates_previous_id);
    RUN_TEST(test_id_63_allowed_64_rejected);
    RUN_TEST(test_module_swap_invalidates_pending_write);
    RUN_TEST(test_module_swap_invalidates_cached_model_id);
    RUN_TEST(test_band_change_refreshes_rate_antenna_and_power);
    RUN_TEST(test_crossband_forced_gemini_is_not_overridden);
    RUN_TEST(test_busy_write_cannot_change_inflight_value);
    RUN_TEST(test_changed_descriptor_blocks_old_option_index);
    RUN_TEST(test_non_elrs_device_cannot_supply_elrs_safety_status);
    RUN_TEST(test_scalar_power_never_matches_a_composite_power_option);
    RUN_TEST(test_command_confirmation_query_and_cancel_are_distinct);
    RUN_TEST(test_command_cannot_change_between_confirmation_and_send);
    RUN_TEST(test_duplicate_descriptor_cannot_complete_unsent_command);
    RUN_TEST(test_duplicate_descriptor_cannot_reject_unsent_write);
    RUN_TEST(test_command_lost_ack_does_not_repeat_start);
    RUN_TEST(test_command_status_chunks_use_queries_without_resetting_command);
    RUN_TEST(test_missing_backpack_command_never_guesses_a_field);
    RUN_TEST(test_serial_mode_refreshes_sibling_outputs);
    RUN_TEST(test_assign_rx_id_does_not_write_info_field);
    RUN_TEST(test_receiver_assignment_rejects_repurposed_field);
    RUN_TEST(test_receiver_assignment_rejects_hidden_or_wrong_type);
    RUN_TEST(test_receiver_assignment_requires_matching_numeric_id);
    RUN_TEST(test_parameter_parents_detect_cycles_and_reset_on_replacement);
    RUN_TEST(test_rx_wifi_requires_connected_receiver);
    RUN_TEST(test_receiver_model_field_must_be_rediscovered);
    RUN_TEST(test_pwm_capture_sweeps_each_pin_and_restores_cursor);
    RUN_TEST(test_module_settings_are_discovered_and_written);
    RUN_TEST(test_startup_never_guesses_a_paired_band_power);
    RUN_TEST(test_new_preferences_replace_pending_preferences);
    RUN_TEST(test_verified_manual_preferences_do_not_restart_configuration);
    RUN_TEST(test_manual_maintenance_suspends_automatic_configuration);
    RUN_TEST(test_module_settings_retry_without_blocking_rc_output);
    RUN_TEST(test_unanswered_module_probes_stop_until_reconnect_or_save);
    RUN_TEST(test_module_settings_request_remaining_chunks_before_advancing_field);
    RUN_TEST(test_module_settings_retry_timed_out_chunk_before_scan_backoff);
    RUN_TEST(test_module_settings_ignore_duplicate_chunk_after_retry);
    RUN_TEST(test_module_start_and_save_delay_survive_millis_rollover);
    RUN_TEST(test_module_probe_zero_deadline_still_retries_after_500ms);
    RUN_TEST(test_module_parameter_zero_deadline_still_retries_after_500ms);
    RUN_TEST(test_module_write_delay_survives_zero_deadline);
    RUN_TEST(test_module_settings_preserve_chunks_when_retry_read_is_still_queued);
    RUN_TEST(test_module_settings_retry_probe_before_long_backoff);
    RUN_TEST(test_module_probe_does_not_lower_configured_500hz_runtime_rate);
    RUN_TEST(test_bootstrap_probe_waits_long_enough_for_late_first_module_reply);
    RUN_TEST(test_module_settings_apply_after_targets_are_found_without_full_scan);
    RUN_TEST(test_module_settings_do_not_write_packet_rate_target_or_change_transport_rate);
    RUN_TEST(test_module_ping_keeps_rc_running_while_waiting_for_settings);
    RUN_TEST(test_split_receiver_reply_survives_synchronous_rc_echo);
    RUN_TEST(test_split_receiver_reply_survives_delayed_rc_echo);
    RUN_TEST(test_split_receiver_reply_survives_fragmented_rc_echo);
    RUN_TEST(test_split_receiver_reply_survives_previous_rc_echo);
    RUN_TEST(test_split_receiver_reply_survives_service_echo);
    RUN_TEST(test_split_receiver_reply_survives_maximum_service_echo);
    RUN_TEST(test_split_receiver_reply_keeps_bytes_received_before_write);
    RUN_TEST(test_split_receiver_reply_without_echo_is_unchanged);
    RUN_TEST(test_valid_receiver_payload_at_tx_boundary_is_not_stripped);
    RUN_TEST(test_receiver_reply_survives_two_interposed_rc_echoes);
    RUN_TEST(test_receiver_reply_survives_six_interposed_rc_echoes);
    RUN_TEST(test_echo_recovery_requires_valid_recovered_crc);
    RUN_TEST(test_echo_recovery_preserves_valid_resync_frame_in_damaged_input);
    RUN_TEST(test_service_probe_drains_synchronous_loopback_echo_from_uart_buffer);
    RUN_TEST(test_service_probe_drain_preserves_following_module_reply_bytes);
    RUN_TEST(test_service_probe_drain_preserves_immediate_c8_link_stats_without_echo);
    RUN_TEST(test_service_probe_drain_preserves_immediate_c8_device_info_without_echo);
    RUN_TEST(test_service_probe_drain_preserves_partial_shared_prefix_frame);
    RUN_TEST(test_service_probe_drain_skips_when_rx_frame_is_already_partial);
    return UNITY_END();
}
