//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Remembers a top-level window's size, position and maximized /
//           full-screen state across runs. Install it on any window; it
//           restores the saved geometry the first time the window is shown
//           and saves it whenever the window is hidden or closed.
//
//           Usage:  WindowMemory::attach(window, "mail");
//

#pragma once

#include <QObject>
#include <QWidget>
#include <QEvent>
#include <QRect>
#include <QSettings>
#include <QString>

class WindowMemory : public QObject
{
public:
    static void attach(QWidget *w, const QString &key)
    {
        if (!w) return;
        w->installEventFilter(new WindowMemory(w, key));
    }

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override
    {
        auto *w = qobject_cast<QWidget *>(obj);
        if (!w) return false;
        switch (ev->type()) {
        case QEvent::Show:
            if (!m_restored) {
                m_restored = true;
                // A plain rect + a maximized flag, applied explicitly. The
                // Qt saveGeometry()/restoreGeometry() blob used before left
                // the WINDOW MANAGER believing a once-maximized window was
                // still maximized while it sat at normal size — from then on
                // the titlebar maximize button did nothing, forever (field
                // report 2026-12-10, the network map).
                const QSettings s;
                const QRect r = s.value(rectKey()).toRect();
                if (r.isValid()) w->setGeometry(r);
                if (s.value(maxKey(), false).toBool())
                    w->setWindowState(w->windowState() | Qt::WindowMaximized);
            }
            break;
        case QEvent::Hide:
        case QEvent::Close:
            // Only once the saved state has been applied: a window hidden
            // before its first show must not overwrite the stored geometry.
            if (m_restored) {
                QSettings s;
                const bool max = w->isMaximized() || w->isFullScreen();
                s.setValue(maxKey(), max);
                // Never store the maximized rect as the normal one: keep the
                // size the window returns to when un-maximized.
                const QRect r = max ? w->normalGeometry() : w->geometry();
                if (r.isValid()) s.setValue(rectKey(), r);
            }
            break;
        default:
            break;
        }
        return false;   // never swallow the event
    }

private:
    WindowMemory(QWidget *parent, const QString &key) : QObject(parent), m_key(key) {}
    // New keys on purpose: the old "/geometry" blobs may carry the poisoned
    // maximized state, so they are abandoned, not migrated.
    QString rectKey() const { return "window/" + m_key + "/rect"; }
    QString maxKey()  const { return "window/" + m_key + "/max"; }

    QString m_key;
    bool    m_restored = false;
};
