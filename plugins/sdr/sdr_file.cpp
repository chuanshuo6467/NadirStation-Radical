// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The recording input, as a plugin.
//
// A file plays back what an SDR captured, so it has no device behind it and no gain to set. Its
// three rows -- the path, how fast to play and how much of the file -- were built by the window
// before; the tool tip that explains the format detection moved with them.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>
#include <nadir/sdk/Log.h>

#include <QFileInfo>
#include <QObject>
#include <utility>

namespace {

nadir::sdk::ReceiverCaps fileCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = false; c.file = true;
    c.gain = false; c.dcBlocking = true; c.frequencyShift = false;
    c.adjustableSampleRate = false;   // the file states its own; the box is only a raw-file fallback
    c.adjustableBandwidth = false;
    c.reportsSpectrum = true;
    return c;
}

class FileAdapter final : public nadir::sdr::ReceiverAdapter<WavReceiver> {
public:
    FileAdapter() : nadir::sdr::ReceiverAdapter<WavReceiver>(nadir::sdk::ReceiverRequest{}) {}
    QString sourceLabel() const override {
        const QString path = nadir::sdr::extraText(request(), "path", QString());
        return path.isEmpty() ? QStringLiteral("File input") : QFileInfo(path).fileName();
    }
};

class FileReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("file");
        info.name = QStringLiteral("File input (WAV / cs16 / cs8)");
        info.caps = fileCaps();
        info.order = 2;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("file")) return {};
        using nadir::sdr::choice;
        using nadir::sdr::path;

        auto recording = path("path", QStringLiteral("File"), QString(), QStringLiteral(
            "WAV: 2-channel 16-bit PCM; the sample rate is read from the header.\n"
            "Raw I/Q: .cs16 (int16), .cs8 (int8), .cu8 (uint8, rtl_sdr), I/Q interleaved. The sample "
            "rate is taken from, in order:\n"
            "the rate field of a .txt with the same name -> a number with a unit in the file name "
            "(e.g. 2500000SPS, 2.5MSPS) -> the Sample rate below."));

        auto speed = choice("speed", QStringLiteral("Playback"),
                            {QStringLiteral("realtime"), QStringLiteral("4x"), QStringLiteral("max")},
                            {QStringLiteral("Real-time"), QStringLiteral("4×"),
                             QStringLiteral("Offline contiguous (Max)")},
                            QStringLiteral("max"));

        auto range = choice("fraction", QStringLiteral("Range"),
                            {QStringLiteral("1"), QStringLiteral("0.5"), QStringLiteral("0.25")},
                            {QStringLiteral("Full file"), QStringLiteral("First 50%"),
                             QStringLiteral("First 25%")},
                            QStringLiteral("1"));
        return {recording, speed, range};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("file")) return nullptr;
        auto* adapter = new FileAdapter;
        adapter->describe(QStringLiteral("file"),
                          QStringLiteral("File input (WAV / cs16 / cs8)"), fileCaps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }

    void setLogSink(std::function<void(const QString&)> sink) override {
        nadir::sdk::setLogSink(std::move(sink));
    }
};

}  // namespace

#include "sdr_file.moc"
