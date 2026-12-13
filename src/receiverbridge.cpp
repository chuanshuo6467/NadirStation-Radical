// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include "receiverbridge.h"

#include <QVariantMap>

namespace nadirstation {

ReceiverBridge::ReceiverBridge(QString receiverId, QObject* parent)
    : QObject(parent), receiverId_(std::move(receiverId)) {}

ReceiverBridge::~ReceiverBridge() {
    if (handle_) {
        handle_.receiver->stop();
        PluginRegistry::instance().destroy(handle_);
    }
}

bool ReceiverBridge::available() const {
    return PluginRegistry::instance().contains(receiverId_);
}

QString ReceiverBridge::errorText() const {
    const auto errors = PluginRegistry::instance().errors();
    for (const auto& error : errors)
        if (error.contains(receiverId_)) return error;
    return {};
}

bool ReceiverBridge::ensureReceiver() {
    if (handle_) return true;
    handle_ = PluginRegistry::instance().create(receiverId_);
    if (!handle_) {
        emit statusMessage(QStringLiteral("No input plugin provides \"%1\".").arg(receiverId_));
        return false;
    }

    // The callbacks run on the driver's own thread; each one becomes a signal, and Qt decides how
    // to deliver it from there. Nothing in this file assumes a thread.
    sdk::IReceiver::Callbacks callbacks;
    callbacks.samples = [this](const sdk::SampleBlockPtr& block) { emit samplesReady(block); };
    callbacks.metrics = [this](float snr, float peak, float average, double rate) {
        emit metricsReady(snr, peak, average, rate);
    };
    callbacks.spectrum = [this](const std::vector<float>& db, double rate) {
        emit spectrumReady(db, rate);
    };
    callbacks.status = [this](const QString& text) { emit statusMessage(text); };
    callbacks.connected = [this](bool connected) { emit deviceConnected(connected); };
    callbacks.sampleRateChanged = [this](double rate) { emit sampleRateChanged(rate); };
    callbacks.finished = [this] { emit finished(); };
    handle_.receiver->setCallbacks(callbacks);
    handle_.receiver->setSpectrumSettings(request_.fftSize, request_.spectrumWindow);
    return true;
}

void ReceiverBridge::setParameters(double frequencyHz, double sampleRate, double bandwidthHz,
                                   double gainDb) {
    request_.frequencyHz = frequencyHz;
    request_.sampleRate = sampleRate;
    request_.bandwidthHz = bandwidthHz;
    request_.gainDb = gainDb;
}

void ReceiverBridge::setSpectrumSettings(std::size_t points, nadirstation::dsp::SpectrumWindow window) {
    request_.fftSize = points;
    request_.spectrumWindow = static_cast<int>(window);
    if (handle_) handle_.receiver->setSpectrumSettings(points, static_cast<int>(window));
}

void ReceiverBridge::setGainLive(double gainDb) {
    request_.gainDb = gainDb;
    if (handle_) handle_.receiver->setGainLive(gainDb);
}

bool ReceiverBridge::prepare() {
    if (!ensureReceiver()) return false;
    if (!handle_.receiver->open(request_)) return false;
    return handle_.receiver->prepare();
}

bool ReceiverBridge::start() {
    if (!prepare()) return false;
    return handle_.receiver->start();
}

void ReceiverBridge::stop() {
    if (!handle_) return;
    handle_.receiver->stop();
}

bool ReceiverBridge::isRunning() const {
    return handle_ && handle_.receiver->isRunning();
}

double ReceiverBridge::sampleRate() const {
    return handle_ ? handle_.receiver->sampleRate() : 0.0;
}

double ReceiverBridge::frequencyHz() const {
    return handle_ ? handle_.receiver->frequencyHz() : 0.0;
}

quint64 ReceiverBridge::droppedSamples() const {
    return handle_ ? handle_.receiver->droppedSamples() : 0;
}

QString ReceiverBridge::fileFormatName() const {
    return handle_ ? handle_.receiver->fileFormatName() : QString();
}

QString ReceiverBridge::rateSource() const {
    return handle_ ? handle_.receiver->rateSource() : QString();
}

QString ReceiverBridge::sourceLabel() const {
    return handle_ ? handle_.receiver->sourceLabel() : QString();
}

}  // namespace nadirstation
