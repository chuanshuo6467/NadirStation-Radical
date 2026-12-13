// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The USRP B210 input, as a plugin (release 2.2.1).
//
// It arrived the old way: a driver, a parameter struct, and nine edits in the main window -- the
// list entry, an options widget, four controls, a settings group, a validation branch, a start
// branch, the enable rules and a stop branch. Here it is a plugin and four declared rows, and the
// window does not know it exists. That is the point of the change this branch is about.
//
// The serial is optional: empty means UHD picks the only board it finds. A malformed one is refused
// here rather than left for the driver to fail on asynchronously, which is what the window used to
// check before it called start.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>
#include <nadir/sdk/Log.h>

#include <QObject>
#include <QRegularExpression>
#include <utility>

namespace {

nadir::sdk::ReceiverCaps b210Caps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.usb = true;
    c.gain = true; c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
    c.minSampleRate = 0.2e6;
    c.maxSampleRate = 61.44e6;
    // USB capture must keep moving when the decoder falls behind: a queue that grows turns live
    // reception into delayed playback, and with this board that shows up within seconds.
    c.unboundedIngress = true;
    return c;
}

class B210Adapter final : public nadir::sdr::ReceiverAdapter<UhdReceiver> {
public:
    B210Adapter() : nadir::sdr::ReceiverAdapter<UhdReceiver>(nadir::sdk::ReceiverRequest{}) {}

    bool open(const nadir::sdk::ReceiverRequest& request) override {
        const QString serial = nadir::sdr::extraText(request, "serial", QString()).trimmed();
        if (!serial.isEmpty() &&
            !QRegularExpression(QStringLiteral("^[A-Za-z0-9_-]+$")).match(serial).hasMatch()) {
            report(QStringLiteral("Enter a valid USRP serial number, or leave it empty for "
                                  "automatic selection."));
            return false;
        }
        return nadir::sdr::ReceiverAdapter<UhdReceiver>::open(request);
    }

    // The window used to spell this out from the channel index it had just read.
    QString sourceLabel() const override {
        return nadir::sdr::extraInt(request(), "channel", 0) == 1 ? QStringLiteral("USRP B210 RX B")
                                                                  : QStringLiteral("USRP B210 RX A");
    }
};

class B210ReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("b210");
        info.name = QStringLiteral("USRP B210 (UHD)");
        info.note = QStringLiteral("USRP B210 over USB 3, 0.2 to 61.44 MS/s");
        info.caps = b210Caps();
        // A hundred: after the entries the list had before this board was supported.
        info.order = 100;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("b210")) return {};
        using nadir::sdr::choice;
        using nadir::sdr::text;

        auto serial = text("serial", QStringLiteral("Device serial"), QString(),
                           QStringLiteral("Optional UHD device serial. Enter one when multiple "
                                          "USRPs are connected."));
        auto channel = choice("channel", QStringLiteral("RX channel"),
                              {QStringLiteral("0"), QStringLiteral("1")},
                              {QStringLiteral("A (RX 1)"), QStringLiteral("B (RX 2)")},
                              QStringLiteral("0"));
        auto antenna = choice("antenna", QStringLiteral("Antenna port"),
                              {QStringLiteral("0"), QStringLiteral("1")},
                              {QStringLiteral("RX2"), QStringLiteral("TX/RX")},
                              QStringLiteral("0"));
        auto wire = choice("wire", QStringLiteral("USB sample format"),
                           {QStringLiteral("0"), QStringLiteral("1")},
                           {QStringLiteral("16-bit (sc16)"), QStringLiteral("8-bit (sc8)")},
                           QStringLiteral("0"),
                           QStringLiteral("USB transport format. Recording format is selected "
                                          "separately."));
        return {serial, channel, antenna, wire};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("b210")) return nullptr;
        auto* adapter = new B210Adapter;
        adapter->describe(QStringLiteral("b210"), QStringLiteral("USRP B210 (UHD)"), b210Caps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }

    void setLogSink(std::function<void(const QString&)> sink) override {
        nadir::sdk::setLogSink(std::move(sink));
    }
};

}  // namespace

#include "sdr_uhd.moc"
