// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The application's view of one input.
//
// It presents the signals and the setters the five drivers had, so the page above it did not have
// to learn a new vocabulary when the drivers moved into plugins. Underneath it asks the registry
// for a receiver by id and forwards; when the plugin is missing the bridge reports why and simply
// stays stopped, which is what an operator sees when a driver's DLL is not installed.
//
// The signals are emitted on the driver's own thread, exactly as the drivers emitted them, so the
// connections above keep the thread they chose (samples direct, the rest queued).

#include "pluginregistry.h"
#include "dsp.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>
#include <QString>
#include <complex>
#include <cstddef>
#include <memory>
#include <vector>

namespace nadirstation {

namespace sdk = nadir::sdk;

class ReceiverBridge : public QObject {
    Q_OBJECT
public:
    explicit ReceiverBridge(QString receiverId, QObject* parent = nullptr);
    ~ReceiverBridge() override;

    QString receiverId() const { return receiverId_; }
    bool available() const;
    QString errorText() const;

    // Settings, kept until start(): the panel changes several of them in a row and the device is
    // opened once, at the end.
    void setParameters(double frequencyHz, double sampleRate, double bandwidthHz, double gainDb);
    void setIp(const QString& ip) { request_.address = ip; }
    void setUsb(bool usb) { request_.usb = usb; }
    void setDcBlocking(bool enabled) { request_.dcBlocking = enabled; }
    // What the device panel collected, under the keys the selected plugin declared. The bridge does
    // not interpret them; it only carries them to a driver that asked for them.
    void setExtras(const QVariantMap& extras) { request_.extras = extras; }
    void setFrequencyShift(double hz) { request_.frequencyShiftHz = hz; }
    void setRawFallbackRate(double hz) { request_.rawFallbackRate = hz; }
    void setSpectrumSettings(std::size_t points, nadirstation::dsp::SpectrumWindow window);
    void setGainLive(double gainDb);

    // Reads the header of a recording, so sampleRate() is known before start().
    bool prepare();
    bool start();
    void stop();

    bool isRunning() const;
    double sampleRate() const;
    double frequencyHz() const;
    quint64 droppedSamples() const;

    QString fileFormatName() const;
    QString rateSource() const;
    QString sourceLabel() const;

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void metricsReady(float snr, float peak, float average, double sampleRate);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void sampleRateChanged(double sampleRate);
    void finished();

private:
    bool ensureReceiver();

    QString receiverId_;
    sdk::ReceiverRequest request_;
    PluginRegistry::ReceiverHandle handle_;
};

}  // namespace nadirstation
