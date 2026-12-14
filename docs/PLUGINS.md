# Writing a plugin

This is the contract between the host and anything that can be replaced: an SDR driver, a DSP stage,
a downlink, an output. It is written for someone adding a device or a chain, not for someone using
the program.

Read `docs/ARCHITECTURE.md` first for why the split is where it is. This document is the part you
need open while writing code.

- [Ground rules](#ground-rules)
- [Adding an SDR](#adding-an-sdr) — the worked example, and the only one that needs no host change
- [Adding a DSP stage](#adding-a-dsp-stage)
- [Adding a downlink](#adding-a-downlink) — JSON first, DLL when JSON is not enough
- [Adding an output](#adding-an-output)
- [Translating plugin text](#translating-plugin-text)
- [Testing a plugin](#testing-a-plugin)

## Ground rules

**The boundary is `sdk/include/nadir/sdk/`.** A plugin includes that directory and, when it needs the
registry or the text lookup, `core/include/nadir/core/`. It never includes anything from `app/`: a
plugin that reaches into the application is not a plugin, and it will not survive the next move of a
file.

**Everything crosses as Qt or standard-library types.** `QString`, `QList`, `QJsonObject`,
`std::vector`, `std::complex<float>`. No application classes, no widgets, no `QObject` derived from
something in `app`.

**Objects are created and destroyed by the plugin.** The host calls `createReceiver` /
`createStage` / `createPipeline` / `createBackend` and hands the pointer back through the matching
`destroy…`. It never calls `delete` on an object it did not allocate. This is what lets a plugin be built with a static
runtime and still free its own memory on Windows.

**The ABI number is checked, not assumed.** `abiVersion()` returns `nadir::sdk::kAbiVersion` as
compiled into the plugin. The registry refuses a plugin that reports a different number, with the
reason in `PluginRegistry::loadErrors()` and on the About box, instead of calling through a shifted
vtable and crashing somewhere unrelated. When you change a virtual in `sdk/`, bump
`kAbiVersion` in `sdk/include/nadir/sdk/Types.h` and rebuild every plugin.

**A plugin is a program, and it is loaded as one.** Nothing is sandboxed: the library runs in the
application's process with the operator's rights, so it can read the recordings, write anywhere, open
the key file and use the network. Two consequences follow, and both are enforced:

- **Only files inside the plugin directory load.** The registry canonicalises the path first, so a
  symlink that points elsewhere is refused, and a copy of a good plugin in a temp folder is refused
  with the directory named. Nothing is ever fetched and loaded automatically.
- **Each library carries a sidecar** (`<name>.json`, written by `nadir_add_plugin` from
  `plugins/plugin.json.in`) holding `abi`, `qt`, `compiler` and `capabilities`. The ABI and the Qt
  major.minor are checked **before** `QPluginLoader` touches the file, so an incompatible library is
  refused without its code running. `capabilities` (`devices`, `network`, `files:read`, `files:write`)
  is disclosure, not a permission system -- it is shown when a plugin is added, and it stops nothing.

The hash of every loaded library is computed and logged with its name and ABI, which is what a
published `plugins/index.json` is compared against and what a support bundle quotes.

**Callbacks arrive on the driver's thread.** The host marshals them; a plugin does not need to know
which thread it is on. The reverse is not true: a plugin must not touch a widget, and `start()` must
return promptly — do the work on the thread that already exists inside the driver.

**Text that the operator reads goes through the translation lookup.** `NADIR_TEXT("…")` marks a
plugin display name or a field label so `tools/extract_strings.py` finds it. See
[Translating plugin text](#translating-plugin-text).

## Adding an SDR

This is the case the SDK was shaped for: **a new DLL, and nothing else.** No file under `app/`, no
new branch in the window, no new settings key to invent. The list entry, the configuration rows, the
persistence, the start path and the enable/disable rules all follow from what the plugin declares.

There are three things to write: the driver (talk to the hardware), `applySettings`/`startReceiver`
overloads for it (map the request onto the driver), and the plugin class (say what it is). In-tree,
the first two live in `plugins/sdr/drivers/` and `plugins/sdr/ReceiverAdapter.h`; a third-party
plugin can put everything in one file and implement `IReceiver` directly.

### 1. The description

```cpp
// plugins/sdr/sdr_airspy.cpp
#include "DeviceFields.h"        // number(), flag(), text(), choice(), path()
#include "ReceiverAdapter.h"     // wraps a driver in IReceiver

#include <nadir/sdk/IReceiver.h>
#include <QObject>

namespace {

nadir::sdk::ReceiverCaps airspyCaps() {
    nadir::sdk::ReceiverCaps c;
    c.live = true; c.usb = true;
    c.gain = true;                       // the host shows the common Gain control
    c.dcBlocking = true; c.frequencyShift = true; c.reportsSpectrum = true;
    c.maxSampleRate = 10e6;              // the host refuses a rate above this, by name
    c.nativeFormat = QStringLiteral("cs16");   // what Auto recording keeps
    return c;
}

class AirspyPlugin final : public QObject, public nadir::sdk::IReceiverPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.receiver/1.0")
    Q_INTERFACES(nadir::sdk::IReceiverPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::ReceiverInfo> receivers() const override {
        nadir::sdk::ReceiverInfo info;
        info.id = QStringLiteral("airspy");
        info.name = NADIR_TEXT("Airspy R2");
        info.note = NADIR_TEXT("Airspy R2 / Mini, 10 MS/s");
        info.caps = airspyCaps();
        info.order = 100;          // after the receivers that shipped first; see below
        return {info};
    }

    // What appears under "DC blocking", in this order. Values go back in ReceiverRequest::extras
    // under exactly these keys.
    QList<nadir::sdk::DeviceField> fields(const QString& id) const override {
        if (id != QLatin1String("airspy")) return {};
        using namespace nadir::sdr;
        return {
            text("serial", NADIR_TEXT("Serial"), QString(),
                 NADIR_TEXT("Leave empty for the first board the driver finds.")),
            number("deviceIndex", NADIR_TEXT("Device index"), 0, 0, 7, 1),
            flag("biasTee", NADIR_TEXT("Bias-T power"), false),
        };
    }

    nadir::sdk::IReceiver* createReceiver(const QString& id) override {
        if (id != QLatin1String("airspy")) return nullptr;
        auto* adapter = new nadir::sdr::ReceiverAdapter<AirspyReceiver>(nadir::sdk::ReceiverRequest{});
        adapter->describe(QStringLiteral("airspy"), QStringLiteral("Airspy R2"), airspyCaps());
        return adapter;
    }

    void destroyReceiver(nadir::sdk::IReceiver* receiver) override { delete receiver; }
};

}  // namespace

#include "sdr_airspy.moc"
```

`createReceiver` is called when the operator selects the entry, not when it is listed. `fields()` is
called once per entry at scan time, so it must not open hardware.

### 2. Reading the settings

The values the operator typed arrive in `ReceiverRequest::extras`, keyed by the `key` you declared.
The named request fields (frequency, sample rate, gain, bandwidth, shift) are common to every
receiver and are filled by the host.

```cpp
inline void applySettings(AirspyReceiver& r, const nadir::sdk::ReceiverRequest& request) {
    r.setDcBlocking(request.dcBlocking);
    r.setFrequencyShift(request.frequencyShiftHz);
    r.setParameters(request.frequencyHz, request.sampleRate, request.bandwidthHz, request.gainDb);
    r.setSerial(nadir::sdr::extraText(request, "serial", QString()));
    r.setDeviceIndex(nadir::sdr::extraInt(request, "deviceIndex", request.deviceIndex));
    r.setBiasTee(nadir::sdr::extraBool(request, "biasTee", false));
}
```

`extraText` / `extraInt` / `extraBool` fall back to the named field when the key is absent, which is
what keeps a command-line replay (`--wav`, tools, the recording tests) working: those callers set the
named fields and never render a panel.

`caps.maxSampleRate` is enforced by the host before `start()`, with your entry's name in the message.
A device whose limit is not a single number (a driver that rounds, or one that tops out differently
per mode) leaves it at 0 and says so when `start()` fails — `open()`/`start()` returning false is
reported to the operator as the driver's own status line.

### 3. What the host does with it

For an entry `airspy` with those three fields:

| The host does | Where it comes from |
|---|---|
| adds "Airspy R2" to the Input list, after the built-in entries | `receivers()`, sorted by `order` |
| draws Serial, Device index, Bias-T power under DC blocking | `fields()`, in the order returned |
| stores each value under `receiver/airspy/<key>` | the panel, automatically |
| passes them in `request.extras` on every start | the panel, automatically |
| shows the Gain control, the frequency shift, the bandwidth box | `caps.gain`, `caps.frequencyShift`, `caps.adjustableSampleRate` |
| refuses a rate above 10 MS/s with the entry's name | `caps.maxSampleRate` |
| records Auto as cs16 | `caps.nativeFormat` |
| disables the panel while the link runs | the host's own rule |

`order` is how a plugin added later avoids reordering the list under the operator. The receivers
that shipped first keep 0 (Pluto IP), 1 (RTL-SDR), 2 (file), 3 (HackRF One), 4 (Pluto USB) and 5
(SatDump); the default for a new entry is 100, so it appears last.

An entry may share a driver with another entry — the PlutoSDR plugin publishes `pluto` and
`pluto-usb` and forces the USB backend in the second one, because which backend to use is a choice
of entry, not a control.

### The one that needs a vendor runtime

The USRP B210 (`sdr_uhd`) is the case where the device's own library is not something the build can
depend on: UHD ships as an MSVC runtime and this is a MinGW build. The driver therefore resolves
UHD's **C API at run time** (`QLibrary`: `uhd.dll` beside the executable, `%ProgramFiles%/UHD/bin`,
or `NADIRSTATION_UHD_DLL`), the way the Vulkan backend resolves its loader. Consequences:

- The plugin builds on every machine and is listed even where no board exists. Asking it to open one
  is what fails, with a sentence naming the missing library -- not a build error and not a silently
  empty panel.
- No UHD headers, so no version coupling: the C entry points are the same across UHD 3.15 to 4.x.
- Only the C ABI crosses the module boundary, so no C++ object is allocated in one module and freed
  in another.

Two things upstream's version of this plugin had and this branch does not: a `minSampleRate` cap (the
host here refuses only above a maximum) and `unboundedIngress` (backpressure is a host-wide setting,
off for live inputs). Neither changes what the driver does; both are losses in what the panel can
warn about, and are listed here rather than quietly dropped.

### 4. Build it

```cmake
nadir_add_plugin(sdr_airspy SOURCES sdr_airspy.cpp drivers/airspyreceiver.cpp)
target_include_directories(sdr_airspy PRIVATE ${NADIR_APP_INCLUDE_DIRS})
target_link_libraries(sdr_airspy PRIVATE nadir_core)
```

`nadir_add_plugin` handles the `Q_PLUGIN_METADATA`, the moc, the output directory and the sidecar.
The last argument group is worth using: `CAPABILITIES devices network` states, in the file the host
reads before loading anything, what the plugin touches. Copy the DLL **and its `.json`** into
`<app>/plugins/`, restart: the entry is in the list. If it is not, `NADIR_Station --list-plugins`
prints every library found with its ABI, hash and the reason it was refused -- a sidecar that
disagrees, a file outside the plugin directory, or a library that is not a plugin at all.

## Adding a DSP stage

A stage is one step of signal processing. It declares what it accepts and produces, so the chain
validator can refuse a mis-wired graph before a sample flows.

```cpp
class MyStage final : public nadir::sdk::IDspStage {
public:
    QString id() const override { return QStringLiteral("fir.mine"); }
    bool configure(const QJsonObject& p) override { taps_ = ...; return true; }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;    // never assume the input
        out.kind = Buffer::Kind::Iq;
        ...
    }
    void reset() override { ... }         // a new reception: forget history
    void finish(Buffer& out) override { ... }   // flush what is held (optional)
    QJsonObject metrics() const override { return {{QStringLiteral("taps"), int(taps_.size())}}; }
private:
    std::vector<float> taps_;
};
```

Register it in `stages()` with the role: `StageRole::Processing` for a filter or a loop,
`StageRole::Output` for something that writes (a sink consumes the buffer and produces nothing).
`finish()` is where an output flushes a header it could not write earlier — the WAV writer is the
example.

Rules that are easy to get wrong:

- **A partial block is not a block.** `bits.pack` carries a partial byte into the next call; padding
  would insert a byte at every buffer boundary and shift every frame after it.
- **Filter before you decimate.** `fir.decimate` exists because throwing samples away first folds
  what is above the new Nyquist back into the band.
- **Reset means reset.** Every stateful member must return to its initial value, or the next
  reception starts with the previous one's phase.
- **Say what you produce.** `StageInfo::accepts`/`produces` is what the JSON validator and
  `stage_chain` check; a wrong declaration is worse than none.

`tests/stages.cpp` and `tests/framing.cpp` show the shape: build a signal whose right answer is known
(a tone, a known codeword, a frame with a marker in front), run the stage, assert the property the
stage exists for. Prefer that to a golden file.

## Adding a downlink

**First try JSON.** If the downlink is a sequence of existing stages, it is a file in `pipelines/`,
not code: see `Adding a JSON chain` in `ARCHITECTURE.md`. The host loads it by id, validates the
kinds, and runs it like any plugin.

Write a pipeline plugin when the chain needs bookkeeping a stage cannot hold: frame sync behind a
scrambler, calibration carried across files, a rescue decoder, products assembled per observation.
The two rules that keep it maintainable:

1. **Put the link between demodulator and products in one unit, not in the plugin class.** `gk2a::LritLink`
   and `svissr::Receiver` are the models: `feed()` takes symbols or bits, returns what happened
   (products, a preview, a request to reset the demodulator). The plugin is a modem and a session
   around it, and the same unit is used by the built-in fallback path.
2. **Return requests, do not reach for the application.** When the link needs the demodulator reset
   or re-seeded, it returns that in its update; the caller (application or plugin) decides what else
   to reset. That is what keeps `IHost` small and the unit testable.

A pipeline declares `matches(SessionConfig)` — which satellite name and symbol rate it claims — and
the host asks every plugin in turn before falling back to the chain compiled into the decoder. A
pipeline that returns true for everything makes every other one unreachable.

## Adding an output

An output stage is a stage with `StageRole::Output`: it consumes the buffer and writes it somewhere.
`plugins/outputs/` has one file per destination family (files, IQ containers, xRIT frames) and the
sink base that gives a stage its directory, naming and metrics.

Two things an output must do:

- **Never grow without bound.** A file that is still being written must be closed and reopened, or
  the buffer trimmed, when a reception runs for hours.
- **Report what it wrote.** `metrics()` is what the diagnostics page shows: files, bytes, dropped.

## Adding a compute backend

A backend owns device memory and runs a kernel. It is the one plugin type that can be absent without
anything else changing: with no backend installed every chain runs on the CPU, and the About box says
so instead of the program refusing to start. `plugins/backends/vulkan` is the worked example.

```cpp
class MyBackend final : public nadir::sdk::IDspBackend {
    QString name() const override;                  // "vulkan"
    nadir::sdk::BackendKind kind() const override;
    bool available() const override;                 // false when there is no device: never fatal
    QString report() const override;                 // one line for the log: device, driver, or why not
    bool upload(const std::complex<float>*, std::size_t count, nadir::sdk::DeviceBlock*) override;
    bool download(const nadir::sdk::DeviceBlock&, std::complex<float>*) override;
    void release(nadir::sdk::DeviceBlock*) override;
    bool firComplex(nadir::sdk::DeviceBlock*, const float* taps, std::size_t tapCount) override;
};
```

The four rules that were learned building the Vulkan one, in the order they cost time:

1. **Create the device in `createBackend()`, not on first use.** A backend that turns out to be
   unusable half a block in is worse than one that was never offered, and `available()` has to be
   answerable before a chain starts.
2. **Map the staging buffer once.** Mapping and unmapping per copy measured at 4 ms for 512 KB on an
   RTX 3060; the same copy through a pointer held across calls took 0.16 ms.
3. **Ask for `HOST_CACHED` staging memory.** A host-visible but uncached buffer measured at 120 MB/s
   on the way back -- the GPU writes across PCIe and the CPU reads uncached memory. Cached:
   2.5-4 GB/s. This single property is the difference between "the GPU is slower" and "10x".
4. **A block that is already resident is filled again, not reallocated.** `upload()` takes the same
   `DeviceBlock` back and reuses its buffers when the size matches.

And one about the kernel: a FIR writes its own past, so a shader that stores its result over its input
is right on the first block and wrong on the second. Two buffers and a swap is the fix, and the test
that catches the mistake is on block two, not block one.

`nadir_add_plugin(backend_vulkan SOURCES VulkanBackend.cpp CAPABILITIES devices)` is the whole build;
keep `vulkan-1.dll` out of the link line and resolve it at run time, or the plugin cannot even be
inspected on a machine that has no driver.

## Translating plugin text

`NADIR_TEXT("…")` marks a string as interface text. The extractor scans `plugins/`, puts the string
in `lang/en.json`, and a translator adds it to `lang/<code>.json`; the host calls `nadir::tr()` on
it when it draws it. A plugin never loads a language file itself and never keeps its own table.

Field labels and notes are translated where they are drawn, so a language change applies to them
without rebuilding. Log lines are not: they go to the runtime log in English, which is what a bug
report needs.

## Testing a plugin

```sh
cmake --build build
ctest --test-dir build --output-on-failure
build/bin/plugin_smoke            # every registry entry: create, start stopped, destroy
```

`plugin_smoke` is the first thing to run after adding an entry: it walks `receivers()`,
`pipelines()` and `stages()`, creates each one and checks it reports the id it was asked for. It does
not open hardware.

For a receiver, the useful test is a recording: capture IQ with the program's own recorder and replay
it through `--wav <file>`; the decode either produces the same products as before the change or it
does not, and that is a stronger statement than any unit test. For a stage, add the property to
`tests/stages.cpp` — a stage that cannot be checked on a synthetic signal is usually a stage that
does too much.
