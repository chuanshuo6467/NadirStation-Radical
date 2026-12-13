// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Types that cross the plugin boundary.
//
// Everything here must stay usable from a DLL built by the same compiler and Qt version as the
// host (see docs/PLUGINS.md). Only Qt and the C++ standard library types are used, so a plugin
// does not have to link against the application itself: this header is the whole contract.

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <complex>
#include <cstddef>
#include <memory>
#include <vector>

namespace nadir::sdk {

// Bumped whenever a virtual interface in this directory changes in a way that breaks an existing
// binary. The host refuses a plugin that reports a different number instead of calling through a
// shifted vtable, which would crash somewhere unrelated several seconds later.
inline constexpr int kAbiVersion = 1;

// One block of baseband: interleaved I/Q as complex<float>, the unit the driver, the ingress
// queue and the decoder all work on. Shared because the capture thread and the decoder hold the
// same block at the same time; the last holder frees it.
using SampleBlock = std::vector<std::complex<float>>;
using SampleBlockPtr = std::shared_ptr<SampleBlock>;

// Everything a receiver needs to open a device. A receiver reads only the fields its capabilities
// advertise; the rest are ignored, so adding a field here cannot break an existing driver.
struct ReceiverRequest {
    double frequencyHz = 1687500000.0;
    double sampleRate = 6000000.0;
    double bandwidthHz = 0.0;          // 0: let the driver choose
    double gainDb = 35.0;
    int deviceIndex = 0;
    bool autoBiasTee = true;           // RTL-SDR
    bool antennaPower = false;         // HackRF
    bool usb = false;                  // Pluto over USB instead of the network
    bool dcBlocking = false;
    double frequencyShiftHz = 0.0;     // tune away, then mix back (issue #4)
    QString address;                   // Pluto IP, SatDump host
    quint16 port = 5656;               // SatDump
    QString filePath;                  // WAV / raw capture
    double playbackFactor = 1.0;
    double fraction = 1.0;             // file input: how much of the recording to play (1.0 = all)
    double rawFallbackRate = 0.0;
    std::size_t fftSize = 2048;
    int spectrumWindow = 0;            // nadirstation::dsp::SpectrumWindow
    // HackRF splits one gain figure over three stages; the panel sets them individually.
    bool gainStagesSet = false;
    bool rfAmplifier = false;
    int lnaGainDb = 0;
    int vgaGainDb = 0;
    // Everything the receiver's own panel collects, under the keys the plugin declared in
    // IReceiverPlugin::fields(). A plugin reads only its own keys, so a driver that needs a setting
    // no other driver has never makes the host know what it means. The named fields above stay as
    // the fallback for callers that do not render a panel (tools, command line).
    QVariantMap extras;
};

// What a driver can do, so the receive panel can enable exactly the controls that apply and the
// start path can refuse an impossible request before it reaches the driver.
struct ReceiverCaps {
    bool live = true;                  // false: file playback
    bool network = false, usb = false, file = false;
    bool gain = true, biasTee = false, antennaPower = false;
    bool dcBlocking = true, frequencyShift = true;
    bool adjustableSampleRate = true;
    // The RF bandwidth box: false for a driver that has no filter to set (a recording, a server
    // that follows its own device).
    bool adjustableBandwidth = true;
    bool reportsSpectrum = false;
    // The rate window this device accepts. 0 means "no limit this build knows about". The host
    // checks the request against them and names the device in the message, so the numbers live in
    // one place instead of in a chain of ifs in the window.
    double minSampleRate = 0.0;
    double maxSampleRate = 0.0;
    // The device is reached at an address the operator types (a network server): the host refuses
    // to start with the field empty rather than opening it and failing asynchronously.
    bool requiresAddress = false;
    // USB capture must never wait for the decoder: a queue that grows turns live reception into
    // delayed playback. True for a device whose blocks arrive in bursts (USRP B210).
    bool unboundedIngress = false;
    QString note;
};

// One setting a receiver wants in its panel. The plugin declares the field; the host draws it,
// persists it and hands the value back in ReceiverRequest::extras. Declared rather than drawn by
// the plugin so a driver stays a driver: no widget, no stylesheet, no layout decision of its own.
enum class DeviceFieldType {
    Integer,    // spin box, minimum..maximum step
    Decimal,    // spin box with `decimals`
    Boolean,    // check box
    Text,       // line edit, `secret` masks it
    Choice,     // combo box: options[i] is stored, optionLabels[i] is shown
    FilePath,   // line edit with a browse button
};

struct DeviceField {
    QString key;                     // the extras key; unique within one receiver
    QString label;                   // shown left of the control
    DeviceFieldType type = DeviceFieldType::Text;
    QVariant defaultValue;
    double minimum = 0.0;
    double maximum = 100.0;
    double step = 1.0;
    int decimals = 0;
    QString suffix;
    QStringList options;             // Choice: values as text, in display order
    QStringList optionLabels;        // Choice: shown text; empty means use `options`
    QString note;                    // tool tip
    bool secret = false;             // Text: mask what is typed
};

struct ReceiverInfo {
    QString id, name, note;
    ReceiverCaps caps;
    // Where the entry sits in the Input list. The receivers that shipped before the plugin split
    // keep the positions the list had (0 Pluto, 1 RTL-SDR, 2 file, 3 HackRF, 4 Pluto USB, 5
    // SatDump), and a new driver gets 100 unless it asks otherwise -- so a plugin added later
    // appears after them instead of reordering the panel under the operator.
    int order = 100;
};

}  // namespace nadir::sdk
