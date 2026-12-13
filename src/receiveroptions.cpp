// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// See receiveroptions.h.

#include "receiveroptions.h"

#include "pluginregistry.h"
#include "uikit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>

#include <algorithm>

namespace nadirstation {

namespace {

QSettings storedSettings() { return QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation")); }

// Where these settings lived before the panel was built from plugin declarations. Read once, so an
// upgrade keeps the gain stages and the server address the operator had set; the new key is written
// from then on.
QString legacyKey(const QString& receiverId, const QString& key) {
    if (receiverId == QLatin1String("hackrf") &&
        (key == QLatin1String("amplifier") || key == QLatin1String("lna") ||
         key == QLatin1String("vga")))
        return QStringLiteral("hackrf/") + key;
    if (receiverId == QLatin1String("satdump") &&
        (key == QLatin1String("host") || key == QLatin1String("port") ||
         key == QLatin1String("device")))
        return QStringLiteral("satdump/") + key;
    if (receiverId == QLatin1String("b210") &&
        (key == QLatin1String("serial") || key == QLatin1String("channel") ||
         key == QLatin1String("antenna") || key == QLatin1String("wire")))
        return QStringLiteral("b210/") + key;
    if (receiverId == QLatin1String("file") && key == QLatin1String("path"))
        return QStringLiteral("filePath");
    return {};
}

}  // namespace

ReceiverOptions::ReceiverOptions(QGridLayout* grid, QObject* parent)
    : QObject(parent), grid_(grid) {
    // Our block starts where the hand-written rows end and stays there: a grid keeps its row count
    // after widgets are taken out, so recomputing it on every rebuild would walk down the panel a
    // row at a time.
    firstRow_ = grid_ != nullptr ? grid_->rowCount() : 0;
}

void ReceiverOptions::setReceiver(const QString& id) {
    if (id == receiverId_ && !fields_.isEmpty()) return;
    receiverId_ = id;
    rebuild();
}

bool ReceiverOptions::hasField(const QString& key) const {
    for (const auto& field : fields_)
        if (field.key == key) return true;
    return false;
}

QVariant ReceiverOptions::value(const QString& key) const {
    QWidget* w = widgets_.value(key);
    if (w == nullptr) {
        for (const auto& field : fields_)
            if (field.key == key) return stored(field);
        return {};
    }
    if (auto* spin = qobject_cast<QSpinBox*>(w)) return spin->value();
    if (auto* spin = qobject_cast<QDoubleSpinBox*>(w)) return spin->value();
    if (auto* box = qobject_cast<QCheckBox*>(w)) return box->isChecked();
    if (auto* combo = qobject_cast<QComboBox*>(w)) return combo->currentData();
    if (auto* edit = qobject_cast<QLineEdit*>(w)) return edit->text();
    // A path row is a container; its line edit is the value.
    if (auto* edit = w->findChild<QLineEdit*>()) return edit->text();
    return {};
}

QString ReceiverOptions::textValue(const QString& key) const {
    return value(key).toString();
}

QString ReceiverOptions::filePath() const {
    for (const auto& field : fields_)
        if (field.type == nadir::sdk::DeviceFieldType::FilePath) return textValue(field.key);
    return {};
}

void ReceiverOptions::setValue(const QString& key, const QVariant& v) {
    QWidget* w = widgets_.value(key);
    if (w == nullptr) return;
    const QSignalBlocker block(w);
    if (auto* spin = qobject_cast<QSpinBox*>(w)) spin->setValue(v.toInt());
    else if (auto* spin = qobject_cast<QDoubleSpinBox*>(w)) spin->setValue(v.toDouble());
    else if (auto* box = qobject_cast<QCheckBox*>(w)) box->setChecked(v.toBool());
    else if (auto* combo = qobject_cast<QComboBox*>(w)) {
        const int index = combo->findData(v.toString());
        if (index >= 0) combo->setCurrentIndex(index);
    } else if (auto* edit = w->findChild<QLineEdit*>()) edit->setText(v.toString());
    store(key, value(key));
}

void ReceiverOptions::applyTo(nadir::sdk::ReceiverRequest& request) const {
    for (const auto& field : fields_) request.extras.insert(field.key, value(field.key));
}

void ReceiverOptions::setRunning(bool running) {
    running_ = running;
    for (QWidget* w : widgets_) w->setEnabled(!running);
}

QVariant ReceiverOptions::stored(const nadir::sdk::DeviceField& field) const {
    QVariant saved = storedSettings().value(QStringLiteral("receiver/%1/%2").arg(receiverId_, field.key));
    if (!saved.isValid()) {
        const QString legacy = legacyKey(receiverId_, field.key);
        if (!legacy.isEmpty()) saved = storedSettings().value(legacy);
    }
    if (saved.isValid()) {
        if (field.type == nadir::sdk::DeviceFieldType::Choice) {
            const QString text = saved.toString();
            if (field.options.contains(text)) return text;
        } else {
            return saved;
        }
    }
    return field.defaultValue;
}

void ReceiverOptions::store(const QString& key, const QVariant& v) {
    storedSettings().setValue(QStringLiteral("receiver/%1/%2").arg(receiverId_, key), v);
}

QWidget* ReceiverOptions::makeField(const nadir::sdk::DeviceField& field) {
    using nadir::sdk::DeviceFieldType;

    const QVariant initial = stored(field);
    const QString key = field.key;

    if (field.type == DeviceFieldType::Boolean) {
        auto* box = new QCheckBox(field.label);
        box->setChecked(initial.toBool());
        if (!field.note.isEmpty()) box->setToolTip(field.note);
        connect(box, &QCheckBox::toggled, this, [this, key](bool on) {
            store(key, on);
            emit changed();
        });
        widgets_.insert(key, box);
        return box;
    }

    if (field.type == DeviceFieldType::Integer || field.type == DeviceFieldType::Decimal) {
        QWidget* w = nullptr;
        if (field.type == DeviceFieldType::Integer) {
            auto* spin = new QSpinBox;
            spin->setRange(int(field.minimum), int(field.maximum));
            spin->setSingleStep(int(std::max(1.0, field.step)));
            spin->setValue(initial.toInt());
            if (!field.suffix.isEmpty()) spin->setSuffix(QLatin1Char(' ') + field.suffix);
            connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, key](int v) {
                store(key, v);
                emit changed();
            });
            w = spin;
        } else {
            auto* spin = new QDoubleSpinBox;
            spin->setRange(field.minimum, field.maximum);
            spin->setDecimals(field.decimals);
            spin->setSingleStep(field.step);
            spin->setValue(initial.toDouble());
            if (!field.suffix.isEmpty()) spin->setSuffix(QLatin1Char(' ') + field.suffix);
            connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, key](double v) {
                store(key, v);
                emit changed();
            });
            w = spin;
        }
        if (!field.note.isEmpty()) w->setToolTip(field.note);
        widgets_.insert(key, w);
        return w;
    }

    if (field.type == DeviceFieldType::Choice) {
        auto* combo = new QComboBox;
        for (int i = 0; i < field.options.size(); ++i) {
            const QString shown = i < field.optionLabels.size() ? field.optionLabels.at(i)
                                                                : field.options.at(i);
            combo->addItem(shown, field.options.at(i));
        }
        const int at = combo->findData(initial.toString());
        combo->setCurrentIndex(at >= 0 ? at : 0);
        if (!field.note.isEmpty()) combo->setToolTip(field.note);
        connect(combo, &QComboBox::currentIndexChanged, this, [this, key, combo](int) {
            store(key, combo->currentData());
            emit changed();
        });
        widgets_.insert(key, combo);
        return combo;
    }

    if (field.type == DeviceFieldType::FilePath) {
        auto* row = new QWidget;
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(6);
        auto* edit = new QLineEdit(initial.toString());
        edit->setPlaceholderText(QStringLiteral("WAV, or raw I/Q .cs16 / .cs8 / .cu8…"));
        auto* browse = new QPushButton(QStringLiteral("…"));
        browse->setToolTip(QStringLiteral("Choose a recording"));
        browse->setFixedWidth(34);
        lay->addWidget(edit, 1);
        lay->addWidget(browse);
        if (!field.note.isEmpty()) edit->setToolTip(field.note);
        connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] {
            store(key, edit->text().trimmed());
            emit changed();
        });
        connect(browse, &QPushButton::clicked, this, [this, key, edit] {
            auto* host = qobject_cast<QWidget*>(parent());
            const QString path = QFileDialog::getOpenFileName(
                host, QStringLiteral("Select baseband recording"), edit->text(),
                QStringLiteral("Baseband (*.wav *.cs16 *.cs8 *.cu8 *.s16 *.s8 *.u8 *.c16 *.c8);;"
                               "WAV (*.wav);;Raw I/Q int16 (*.cs16 *.s16 *.c16);;"
                               "Raw I/Q int8 (*.cs8 *.s8 *.c8);;Raw I/Q uint8 (*.cu8 *.u8);;"
                               "All files (*.*)"));
            if (path.isEmpty()) return;
            edit->setText(path);
            store(key, path);
            emit changed();
        });
        widgets_.insert(key, row);
        return row;
    }

    auto* edit = new QLineEdit(initial.toString());
    if (field.secret) edit->setEchoMode(QLineEdit::Password);
    if (!field.note.isEmpty()) edit->setToolTip(field.note);
    connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] {
        store(key, edit->text().trimmed());
        emit changed();
    });
    widgets_.insert(key, edit);
    return edit;
}

void ReceiverOptions::rebuild() {
    for (QWidget* w : rowWidgets_) {
        grid_->removeWidget(w);
        w->deleteLater();
    }
    rowWidgets_.clear();
    widgets_.clear();
    fields_ = PluginRegistry::instance().receiverFields(receiverId_);

    int row = firstRow_;
    for (const auto& field : fields_) {
        QWidget* w = makeField(field);
        if (field.type == nadir::sdk::DeviceFieldType::Boolean) {
            grid_->addWidget(w, row, 0, 1, 2);
            rowWidgets_ << w;
        } else {
            auto* caption = nadirstation::ui::label(field.label, "FieldLabel");
            grid_->addWidget(caption, row, 0, Qt::AlignVCenter);
            grid_->addWidget(w, row, 1);
            rowWidgets_ << caption << w;
        }
        ++row;
    }
    setRunning(running_);
}

}  // namespace nadirstation
