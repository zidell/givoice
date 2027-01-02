#include "effect/effect.h"
#include "effect/effecthandler.h"
#include "input.h"
#include "input_event.h"
#include "keyboard_input.h"
#include "workspace.h"
#include "window.h"
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QSet>
#include <QElapsedTimer>
#include <QVector>
#include "../src/shortcut_presets.h"
#include <linux/input-event-codes.h>

namespace KWin {
static const QString app = QStringLiteral("com.videostew.givoice");
static const QString path = QStringLiteral("/com/videostew/givoice/Escape");
static const QString iface = QStringLiteral("com.videostew.givoice.Escape");

class GivoiceEscape final : public Effect, public InputEventFilter {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.videostew.givoice.Keyboard")
public:
    GivoiceEscape() : InputEventFilter(InputFilterOrder::ScreenEdge) {
        auto bus = QDBusConnection::sessionBus();
        bus.registerObject("/com/videostew/givoice/Keyboard", this, QDBusConnection::ExportAllSlots);
        bus.connect(app, path, iface, "StateChanged", this, SLOT(stateChanged(bool)));
        bus.connect(app, path, iface, "CaptionChanged", this, SLOT(captionChanged(bool)));
        bus.connect(app, path, iface, "SubmitStateChanged", this, SLOT(submitStateChanged(bool)));
        bus.connect(app, path, iface, "TriggerChanged", this, SLOT(refreshTriggers()));
        bus.connect(app, path, iface, "TriggersChanged", this, SLOT(triggersChanged(QStringList)));
        auto watcher = new QDBusServiceWatcher(app, bus,
            QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
            [this](const QString &, const QString &, const QString &owner) {
                ++m_generation;
                m_active = false;
                m_captionActive = false;
                m_submitActive = false;
                ++m_submitGeneration;
                ++m_triggerGeneration;
                m_triggers.clear();
                if (!owner.isEmpty()) refresh();
            });
        refresh();
        // GTK's skip-taskbar hint only reaches X11; apply it natively on KDE Wayland.
        auto hideTask = [](Window *window) {
            const auto name = window->resourceClass().toLower();
            if (name == QStringLiteral("com.videostew.givoice") || name == QStringLiteral("givoice"))
                window->setSkipTaskbar(true);
        };
        connect(workspace(), &Workspace::windowAdded, this, hideTask);
        for (auto window : workspace()->windows()) hideTask(window);
        input()->installInputEventFilter(this);
    }
    ~GivoiceEscape() override {
        QDBusConnection::sessionBus().unregisterObject("/com/videostew/givoice/Keyboard");
    }
    bool isActive() const override { return false; }
    bool keyboardKey(KeyboardKeyEvent *event) override {
        // A latched scan code owns repeats and release even if modifiers change
        // or Settings disables/replaces the trigger while the key is held.
        if (m_recordScan && event->nativeScanCode == m_recordScan) {
            if (event->state == KeyboardKeyState::Released) {
                m_recordScan = 0;
                if (m_recordNotified) record(false);
                m_recordNotified = false;
            }
            return true;
        }
        bool matched = false;
        for (const auto *trigger : m_triggers) matched |= matches(event, trigger);
        if (!effects->isScreenLocked() && matched && m_recordScan) return true;
        if (!effects->isScreenLocked() && matched &&
            event->state == KeyboardKeyState::Pressed) {
            m_recordScan = event->nativeScanCode;
            input()->keyboard()->addFilteredKey(event->nativeScanCode);
            m_recordNotified = true;
            record(true);
            return true;
        }
        // Latch the actual scan code, because Escape can be remapped to Caps.
        // Retain repeats and release even after cancellation makes the app idle.
        if (m_consumed.contains(event->nativeScanCode)) {
            if (event->state == KeyboardKeyState::Released) {
                m_consumed.remove(event->nativeScanCode);
                if (event->nativeScanCode == m_captionScan) m_captionScan = 0;
                if (event->nativeScanCode == m_submitScan) {
                    m_submitScan = 0;
                    submitKey(false);
                }
            } else if (event->nativeScanCode == m_captionScan && m_captionActive && !effects->isScreenLocked()) {
                deleteCaption();
            }
            return true;
        }
        const auto mods = event->modifiersRelevantForGlobalShortcuts;
        const bool shortcut = mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        if (m_captionActive && !effects->isScreenLocked() && event->key == Qt::Key_Backspace &&
            !shortcut && !(mods & Qt::ShiftModifier) && event->state == KeyboardKeyState::Pressed) {
            m_captionScan = event->nativeScanCode;
            m_consumed.insert(m_captionScan);
            input()->keyboard()->addFilteredKey(m_captionScan);
            deleteCaption();
            return true;
        }
        const bool plainSpace = event->key == Qt::Key_Space && !shortcut && !(mods & Qt::ShiftModifier);
        // Only retain a timestamp. A space passed to the editor extends the typing burst.
        const bool typing = m_typing.isValid() && m_typing.elapsed() < 1000;
        if (m_submitActive && !effects->isScreenLocked() && !shortcut &&
            event->state != KeyboardKeyState::Released &&
            (plainSpace ? typing : event->key == Qt::Key_Tab || event->key == Qt::Key_Backtab ||
             event->key == Qt::Key_Backspace || event->key == Qt::Key_Delete ||
             (event->key != Qt::Key_Space && !event->text.isEmpty() && event->text.front().isPrint())))
            m_typing.start();
        const bool submit = m_submitActive && plainSpace && !typing;
        if (effects->isScreenLocked() || (!submit && (!m_active || event->key != Qt::Key_Escape)) ||
            event->state != KeyboardKeyState::Pressed)
            return false;
        m_consumed.insert(event->nativeScanCode);
        input()->keyboard()->addFilteredKey(event->nativeScanCode);
        m_submitActive = false;
        ++m_submitGeneration;
        if (!submit) {
            m_active = false;
            ++m_generation;
        }
        if (submit) {
            m_submitScan = event->nativeScanCode;
            submitKey(true);
        } else {
            QDBusConnection::sessionBus().asyncCall(
                QDBusMessage::createMethodCall(app, path, iface, "Cancel"), 1000);
        }
        return true;
    }
public Q_SLOTS:
    QStringList SupportedTriggers() const {
        QStringList triggers;
        for (const auto &preset : shortcut_presets)
            triggers << QString::fromUtf8(preset.trigger);
        return triggers;
    }
private Q_SLOTS:
    void refreshTriggers() { refresh(); }
    void triggerChanged(const QString &trigger) {
        triggersChanged(trigger.isEmpty() ? QStringList{} : QStringList{trigger});
    }
    void triggersChanged(const QStringList &triggers) {
        ++m_triggerGeneration;
        if (m_recordNotified) record(false);
        m_recordNotified = false;
        m_triggers.clear();
        for (const auto &trigger : triggers) {
            auto name = trigger.toUtf8();
            if (const auto *preset = shortcut_preset(name.constData()))
                if (!m_triggers.contains(preset)) m_triggers.append(preset);
        }
    }
    void stateChanged(bool active) {
        ++m_generation;
        m_active = active;
    }
    void captionChanged(bool active) {
        m_captionActive = active;
        if (!active) m_captionScan = 0;
    }
    void submitStateChanged(bool active) {
        ++m_submitGeneration;
        m_submitActive = active;
        if (!active) m_typing.invalidate();
    }
private:
    void deleteCaption() {
        QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(app, path, iface, "DeleteCaption"), 1000);
    }
    void submitKey(bool down) {
        auto message = QDBusMessage::createMethodCall(app, path, iface, "Submit");
        message << down;
        QDBusConnection::sessionBus().asyncCall(message, 1000);
    }
    bool matches(KeyboardKeyEvent *event, const ShortcutPreset *trigger) const {
        unsigned mods = 0;
        auto relevant = event->modifiersRelevantForGlobalShortcuts;
        if (relevant & Qt::ControlModifier) mods |= 1;
        if (relevant & Qt::AltModifier) mods |= 2;
        if (relevant & Qt::ShiftModifier) mods |= 4;
        if (relevant & Qt::MetaModifier) mods |= 8;
        // Standalone modifiers include their own modifier bit in the event.
        if (!trigger->keysym) {
            mods &= ~(trigger->scan_code == KEY_RIGHTALT ? 2u : 1u);
            return event->nativeScanCode == trigger->scan_code && mods == 0;
        }
        return event->nativeVirtualKey == trigger->keysym && mods == trigger->modifiers;
    }
    void record(bool down) {
        auto message = QDBusMessage::createMethodCall(app, path, iface, "Record");
        message << down;
        QDBusConnection::sessionBus().asyncCall(message, 1000);
    }
    void refresh() {
        const auto submitGeneration = ++m_submitGeneration;
        auto submit = QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(app, path, iface, "GetSubmitState"), 1000);
        auto submitWatcher = new QDBusPendingCallWatcher(submit, this);
        connect(submitWatcher, &QDBusPendingCallWatcher::finished, this,
            [this, submitGeneration](QDBusPendingCallWatcher *watcher) {
                QDBusPendingReply<bool> reply = *watcher;
                if (submitGeneration == m_submitGeneration)
                    m_submitActive = !reply.isError() && reply.value();
                watcher->deleteLater();
            });
        const auto triggerGeneration = ++m_triggerGeneration;
        auto trigger = QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(app, path, iface, "GetTriggers"), 1000);
        auto triggerWatcher = new QDBusPendingCallWatcher(trigger, this);
        connect(triggerWatcher, &QDBusPendingCallWatcher::finished, this,
            [this, triggerGeneration](QDBusPendingCallWatcher *watcher) {
                QDBusPendingReply<QStringList> reply = *watcher;
                if (triggerGeneration == m_triggerGeneration) {
                    if (!reply.isError()) triggersChanged(reply.value());
                    else {
                        auto legacy = QDBusConnection::sessionBus().asyncCall(
                            QDBusMessage::createMethodCall(app, path, iface, "GetTrigger"), 1000);
                        auto fallback = new QDBusPendingCallWatcher(legacy, this);
                        connect(fallback, &QDBusPendingCallWatcher::finished, this,
                            [this, triggerGeneration](QDBusPendingCallWatcher *done) {
                                QDBusPendingReply<QString> old = *done;
                                if (triggerGeneration == m_triggerGeneration && !old.isError()) triggerChanged(old.value());
                                done->deleteLater();
                            });
                    }
                }
                watcher->deleteLater();
            });
        const auto generation = ++m_generation;
        auto call = QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(app, path, iface, "GetState"), 1000);
        auto watcher = new QDBusPendingCallWatcher(call, this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, generation](QDBusPendingCallWatcher *watcher) {
                QDBusPendingReply<bool> reply = *watcher;
                if (generation == m_generation)
                    m_active = !reply.isError() && reply.value();
                watcher->deleteLater();
            });
    }
    QVector<const ShortcutPreset *> m_triggers;
    uint32_t m_recordScan = 0;
    bool m_captionActive = false;
    uint32_t m_captionScan = 0;
    uint32_t m_submitScan = 0;
    bool m_recordNotified = false;
    unsigned m_triggerGeneration = 0;
    bool m_active = false;
    QElapsedTimer m_typing;
    bool m_submitActive = false;
    unsigned m_submitGeneration = 0;
    unsigned m_generation = 0;
    QSet<uint32_t> m_consumed;
};
}
KWIN_EFFECT_FACTORY(KWin::GivoiceEscape, "metadata.json")
#include "escape.moc"
