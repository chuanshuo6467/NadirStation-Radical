// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The USRP B210, as a driver (release 2.2.1, moved beside the other five when inputs became plugins).
//
// UHD is loaded through its C API at run time (see the .cpp): no UHD headers, no link-time
// dependency, and a machine without the runtime still starts -- the plugin reports what is missing
// when it is asked to open a board instead of failing to build. This is the same shape the Vulkan
// backend uses, and for the same reason: whether a machine has a device is a property of the
// machine, not of the build.

#include <QObject>
#include <QString>
#include <atomic>
#include <complex>
#include <cstddef>
#include <memory>
#include <thread>
#include <vector>

#include <nadir/dsp/SpectrumTap.h>
#include <nadir/sdk/IqMetaTypes.h>

class UhdReceiver : public QObject {
    Q_OBJECT
public:
    struct Parameters {
        double frequencyHz, sampleRate, bandwidthHz, gainDb, frequencyShiftHz;
        QString serial;
        bool secondChannel, sharedAntenna, eightBitWire, dcBlocking;
    };

    explicit UhdReceiver(QObject* parent = nullptr);
    ~UhdReceiver() override;
    void start(const Parameters& parameters);
    void stop();
    bool isRunning() const { return running_.load(); }
    double sampleRate() const { return sampleRate_.load(); }
    double frequencyHz() const { return frequencyHz_.load(); }
    void setGainLive(double gain) { gainDb_.store(gain); }
    void setSpectrumSettings(std::size_t fftSize, nadirstation::dsp::SpectrumWindow window);

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void sampleRateChanged(double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void finished();

private:
    void run(const Parameters& parameters);

    std::atomic<bool> running_{false};
    std::atomic<double> sampleRate_{0.0}, frequencyHz_{0.0}, gainDb_{0.0};
    std::atomic<std::size_t> fftSize_{2048};
    std::atomic<nadirstation::dsp::SpectrumWindow> window_{nadirstation::dsp::SpectrumWindow::Hann};
    std::thread worker_;
};
