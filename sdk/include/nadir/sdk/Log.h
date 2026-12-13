// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A way for a plugin to report into the host's log without linking the host.
//
// The drivers used to call nadirstation::log::write directly, which works as long as they are
// compiled into the executable. In a DLL the symbol is unresolved, and Windows refuses to link
// rather than resolving it against the host the way ELF does. The host installs a sink once
// (IReceiverPlugin::setLogSink) and this forwards; with no sink installed the message is dropped
// instead of reaching a logger that was never initialised in this module.

#include <QString>
#include <functional>
#include <utility>

namespace nadir::sdk {

namespace detail {
// One per module on purpose: the host's copy is the one that has a sink, and a plugin's copy is
// set by the plugin. An `inline` variable in a module library is not shared with the host.
inline std::function<void(const QString&)>& logSink() {
    static std::function<void(const QString&)> sink;
    return sink;
}
}  // namespace detail

inline void setLogSink(std::function<void(const QString&)> sink) {
    detail::logSink() = std::move(sink);
}

inline void log(const QString& message) {
    if (const auto& sink = detail::logSink()) sink(message);
}

}  // namespace nadir::sdk
