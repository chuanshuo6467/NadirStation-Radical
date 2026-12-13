// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The SatDump SDR Server input, as a plugin (issue #8).
//
// A TCP stream of IQ from a SatDump instance elsewhere on the network. Three rows: where the server
// is, which port, and which of its devices to ask for. The server filters the stream itself, so the
// bandwidth box has nothing to set here.
#include "DeviceFields.h"
#include "ReceiverAdapter.h"

#include <nadir/sdk/IReceiver.h>
#include <nadir/sdk/Log.h>

#include <QObject>
#include <utility>

namespace {

nadir::sdk::ReceiverCaps satDumpCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.network = true;
    c.gain = true; c.dcBlocking = true; c.frequencyShift = true;
    c.adjustableBandwidth = false;   // the server decides its own filter
    c.requiresAddress = true;
    c.reportsSpectrum = true;
    return c;
}

class SatDumpAdapter final : public nadir::sdr::ReceiverAdapter<SatDumpReceiver> {
public:
    SatDumpAdapter() : nadir::sdr::ReceiverAdapter<SatDumpReceiver>(nadir::sdk::ReceiverRequest{}) {}
    QString sourceLabel() const override { return QStringLiteral("SatDump SDR Server"); }
};

class SatDumpReceiverPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("satdump");
        info.name = QStringLiteral("SatDump SDR Server");
        info.note = QStringLiteral("IQ over TCP from a SatDump server");
        info.caps = satDumpCaps();
        info.order = 5;
        return {info};
    }

    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QStringLiteral("satdump")) return {};
        using nadir::sdr::number;
        using nadir::sdr::text;

        auto device = number("device", QStringLiteral("SDR index"), 0, 0, 255, 1);
        device.note = QStringLiteral("Index in the SDR list returned by the SatDump server, "
                                     "counting from 0.");
        return {text("host", QStringLiteral("Server host"), QStringLiteral("127.0.0.1")),
                number("port", QStringLiteral("Server port"), 5656, 1, 65535, 1),
                device};
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QStringLiteral("satdump")) return nullptr;
        auto* adapter = new SatDumpAdapter;
        adapter->describe(QStringLiteral("satdump"), QStringLiteral("SatDump SDR Server"), satDumpCaps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }

    void setLogSink(std::function<void(const QString&)> sink) override {
        nadir::sdk::setLogSink(std::move(sink));
    }
};

}  // namespace

#include "sdr_satdump.moc"
