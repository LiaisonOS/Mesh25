// RangeTestWindow - Mesh25 range test: send numbered pings with our position,
// see who heard which ones (and how far away they were), logged to CSV.
// Author: Sylvain Deguire (VA2OPS)
#pragma once

#include <QWidget>
#include <QVariantMap>
#include <QJsonObject>
#include <QHash>
#include <QSet>
#include <functional>

class QSpinBox;
class QPushButton;
class QLabel;
class QTreeWidget;
class QTreeWidgetItem;
class QTimer;

class RangeTestWindow : public QWidget
{
    Q_OBJECT
public:
    // cmd: sends an engine command. pos: our position now ("lat,lon" from GPS, or a grid).
    RangeTestWindow(const QString &me, std::function<void(const QJsonObject &)> cmd,
                    std::function<QString()> pos, QWidget *parent = nullptr);

    void onSent(const QVariantMap &d);     // engine "range-sent"
    void onRx(const QVariantMap &d);       // engine "range-rx"

private:
    void start();
    void stop();
    void sendNext();
    void logCsv(const QStringList &fields);

    QString m_me;
    std::function<void(const QJsonObject &)> m_cmd;
    std::function<QString()> m_pos;

    QSpinBox    *m_count = nullptr;
    QSpinBox    *m_every = nullptr;
    QPushButton *m_go    = nullptr;
    QLabel      *m_state = nullptr;
    QTreeWidget *m_tree  = nullptr;
    QTimer      *m_timer = nullptr;

    QString m_run;                         // our run id, empty when not sending
    int m_n = 0, m_of = 0;

    QHash<QString, QTreeWidgetItem *> m_runs;   // "FROM|run" -> its row
    QHash<QString, QSet<int>> m_heard;          // "FROM|run" -> ping numbers heard
};
