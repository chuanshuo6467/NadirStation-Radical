// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The RTL-SDR input, as a plugin.
//
// The two rows it has always had -- device index and Bias-T -- are declared here and drawn by the
// host. Before this, the same two rows were built by the window, which is why a third device could
// not be added without editing it.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>
#include <nadir/sdk/Log.h>

#include <QObject>
#include <utility>

namespace {

nadir::sdk::ReceiverCaps rtlsdrCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.usb = true;
    c.gain = true; c.biasTee = true; c.dcBlocking = true; c.frequencyShift = true;
    c.reportsSpectrum = true;
    // The most an RTL-SDR delivers. GK-2A HRIT at 3.2 MS/s is the one experiment that goes beyond
    // it, and it is refused with a message naming the experiment rather than silently clamped.
    c.maxSampleRate = 3.2e6;
    return c;
}

class RtlAdapter final : public nadir::sdr::ReceiverAdapter<RtlSdrReceiver> {
public:
    RtlAdapter() : nadir::sdr::ReceiverAdapter<RtlSdrReceiver>(nadir::sdk::ReceiverRequest{}) {}
    QString sourceLabel() const override {
        return QStringLiteral("RTL-SDR USB device %1")
            .arg(nadir::sdr::extraInt(request(), "deviceIndex", 0));
    }
};

class RtlSdrReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("rtlsdr");
        info.name = QStringLiteral("RTL-SDR");
        info.note = QStringLiteral("RTL2832U stick over USB");
        info.caps = rtlsdrCaps();
        info.order = 1;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("rtlsdr")) return {};
        using nadir::sdr::flag;
        using nadir::sdr::number;
        auto device = number("deviceIndex", QStringLiteral("Device index"), 0, 0, 31, 1);
        device.note = QStringLiteral("RTL-SDR index in the driver's device list, counting from 0.");
        return {device, flag("biasTee", QStringLiteral("Bias-T power"), false)};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("rtlsdr")) return nullptr;
        auto* adapter = new RtlAdapter;
        adapter->describe(QStringLiteral("rtlsdr"), QStringLiteral("RTL-SDR"), rtlsdrCaps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }

    void setLogSink(std::function<void(const QString&)> sink) override {
        nadir::sdk::setLogSink(std::move(sink));
    }
};

}  // namespace

#include "sdr_rtlsdr.moc"
