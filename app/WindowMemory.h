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
                const QByteArray g = QSettings().value(settingsKey()).toByteArray();
                if (!g.isEmpty()) w->restoreGeometry(g);
            }
            break;
        case QEvent::Hide:
        case QEvent::Close:
            // Only once the saved state has been applied: a window hidden
            // before its first show must not overwrite the stored geometry.
            if (m_restored) QSettings().setValue(settingsKey(), w->saveGeometry());
            break;
        default:
            break;
        }
        return false;   // never swallow the event
    }

private:
    WindowMemory(QWidget *parent, const QString &key) : QObject(parent), m_key(key) {}
    QString settingsKey() const { return "window/" + m_key + "/geometry"; }

    QString m_key;
    bool    m_restored = false;
};
