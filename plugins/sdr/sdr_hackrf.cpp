// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The HackRF One input, as a plugin (issue #2).
//
// Five rows: the device index, the antenna port power, the RF amplifier, and the two gain stages the
// board splits its figure over. They were built by the window before; the driver reads them from
// the request now, and the keys are the same ones its settings group always used.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>
#include <nadir/sdk/Log.h>

#include <QObject>
#include <utility>

namespace {

nadir::sdk::ReceiverCaps hackrfCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.usb = true;
    c.gain = true; c.antennaPower = true; c.dcBlocking = true; c.frequencyShift = true;
    c.reportsSpectrum = true;
    c.minSampleRate = 2e6;
    c.maxSampleRate = 20e6;
    return c;
}

class HackRfAdapter final : public nadir::sdr::ReceiverAdapter<HackRfReceiver> {
public:
    HackRfAdapter() : nadir::sdr::ReceiverAdapter<HackRfReceiver>(nadir::sdk::ReceiverRequest{}) {}
    QString sourceLabel() const override {
        return QStringLiteral("HackRF One USB device %1")
            .arg(nadir::sdr::extraInt(request(), "deviceIndex", 0));
    }
};

class HackRfReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("hackrf");
        info.name = QStringLiteral("HackRF One");
        info.note = QStringLiteral("HackRF One over USB, 2 to 20 MS/s");
        info.caps = hackrfCaps();
        info.order = 3;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("hackrf")) return {};
        using nadir::sdr::choice;
        using nadir::sdr::flag;
        using nadir::sdr::number;
        using nadir::sdr::numberedSteps;

        auto device = number("deviceIndex", QStringLiteral("Device index"), 0, 0, 15, 1);
        device.note = QStringLiteral("HackRF index in libhackrf's device list, counting from 0.");

        auto antenna = flag("antennaPower", QStringLiteral("Antenna port power (3.3 V)"), false,
                            QStringLiteral("Powers an LNA through the antenna port. Leave off "
                                           "unless the LNA needs it."));

        auto amplifier = flag("amplifier", QStringLiteral("RF amplifier"), false,
                              QStringLiteral("Enables the HackRF front-end amplifier for reception."));

        // The board splits one gain figure over these two stages; the values and their step are the
        // ones the driver accepts.
        auto lna = choice("lna", QStringLiteral("LNA gain"), numberedSteps(0, 40, 8),
                          numberedSteps(0, 40, 8, QStringLiteral("dB")), QStringLiteral("16"));
        auto vga = choice("vga", QStringLiteral("VGA gain"), numberedSteps(0, 62, 2),
                          numberedSteps(0, 62, 2, QStringLiteral("dB")), QStringLiteral("18"));
        return {device, antenna, amplifier, lna, vga};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("hackrf")) return nullptr;
        auto* adapter = new HackRfAdapter;
        adapter->describe(QStringLiteral("hackrf"), QStringLiteral("HackRF One"), hackrfCaps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }

    void setLogSink(std::function<void(const QString&)> sink) override {
        nadir::sdk::setLogSink(std::move(sink));
    }
};

}  // namespace

#include "sdr_hackrf.moc"
