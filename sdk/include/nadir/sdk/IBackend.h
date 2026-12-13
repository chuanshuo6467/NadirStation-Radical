// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A compute backend: the thing that turns "run this kernel on this block" into a GPU.
//
// Why an interface and not a #ifdef: whether a machine has a usable GPU is a property of the
// machine, not of the build. The same binary has to run at 6 MS/s on a laptop without one and hand
// the front end of a 300 MS/s DPT chain to a discrete card, and the difference has to be a setting
// rather than a different download.
//
// The contract is deliberately narrow. A backend owns memory and dispatches a small set of named
// kernels; it knows nothing about stages, chains or block indices. That is what keeps a backend
// replaceable (Vulkan today, OpenCL or a vendor library later) and keeps the DSP in one place --
// the shader is the stage's, the backend only runs it.
//
// A block that lives on the device is a handle. The host does not inspect it, copy it, or assume it
// is addressable; it only passes it back to the backend that made it. That is the whole change that
// makes "no copy per stage" possible: data stays resident from the node that produced it to the node
// that consumes it, and crosses to the host once, at the end of a segment.

#include "Types.h"

#include <QString>

#include <complex>
#include <cstddef>

namespace nadir::sdk {

enum class BackendKind : int {
    Cpu = 0,
    Vulkan = 1,
    OpenCL = 2,
};

struct DeviceBlock {
    BackendKind kind = BackendKind::Cpu;
    void* handle = nullptr;     // owned by the backend that created it
    std::size_t count = 0;      // complex samples
};

class IDspBackend {
public:
    virtual ~IDspBackend() = default;

    virtual QString name() const = 0;                // "vulkan", "cpu"
    virtual BackendKind kind() const = 0;
    // False when there is no usable device, no driver, or no shader -- the caller falls back and says
    // why. Never a reason to refuse to start.
    virtual bool available() const = 0;
    // One line for the About box and the manifest: device name, driver, memory.
    virtual QString report() const = 0;

    virtual bool upload(const std::complex<float>* samples, std::size_t count, DeviceBlock* out) = 0;
    virtual bool download(const DeviceBlock& block, std::complex<float>* samples) = 0;
    virtual void release(DeviceBlock* block) = 0;

    // Complex FIR over the resident block, in place from the host's point of view.
    //
    // No history is carried: the caller passes the overlap it needs as part of the block, because
    // where a block boundary falls is the chain's business and a backend that guessed would make the
    // result depend on the block size -- the one property the whole stage contract forbids.
    virtual bool firComplex(DeviceBlock* data, const float* taps, std::size_t tapCount) = 0;
};

// What a backend plugin exports. Same shape as the other plugin interfaces: the host creates through
// the DLL so the object is freed by the module that allocated it.
class IBackendPlugin {
public:
    virtual ~IBackendPlugin() = default;
    virtual int abiVersion() const = 0;
    virtual IDspBackend* createBackend() = 0;
    virtual void destroyBackend(IDspBackend* backend) = 0;
};

}  // namespace nadir::sdk

Q_DECLARE_INTERFACE(nadir::sdk::IBackendPlugin, "org.agcovstudio.nadirstation.backend/1.0")
