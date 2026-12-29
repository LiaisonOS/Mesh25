// RangeTestWindow - Mesh25 range test.
// Author: Sylvain Deguire (VA2OPS)
#include "Instance.h"
#include "RangeTestWindow.h"
#include "Geo.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSpinBox>
#include <QPushButton>
#include <QLabel>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QHeaderView>
#include <QTimer>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRandomGenerator>

static bool posToLatLon(const QString &pos, double &lat, double &lon)
{
    const QStringList ll = pos.split(',');
    if (ll.size() == 2) {
        bool a = false, b = false;
        lat = ll.at(0).toDouble(&a);
        lon = ll.at(1).toDouble(&b);
        return a && b;
    }
    return Geo::gridToLatLon(pos.trimmed(), lat, lon);
}

RangeTestWindow::RangeTestWindow(const QString &me, std::function<void(const QJsonObject &)> cmd,
                                 std::function<QString()> pos, QWidget *parent)
    : QWidget(parent, Qt::Window), m_me(me), m_cmd(std::move(cmd)), m_pos(std::move(pos))
{
    setWindowTitle(QStringLiteral("Range test — LiaisonOS Mesh25") + (mesh25::instanceName().isEmpty() ? QString() : QStringLiteral("  [") + mesh25::instanceLabel() + QStringLiteral("]")));
    resize(640, 420);
    QVBoxLayout *lay = new QVBoxLayout(this);
    lay->addWidget(new QLabel("Send numbered pings with your position; every station logs which ones it "
                              "heard and how far you were. Drive or walk away while it runs.", this));
    QHBoxLayout *row = new QHBoxLayout();
    m_count = new QSpinBox(this);
    m_count->setRange(1, 200);
    m_count->setValue(10);
    m_every = new QSpinBox(this);
    m_every->setRange(10, 900);
    m_every->setValue(30);
    m_every->setSuffix(" s");
    m_go = new QPushButton("Start", this);
    row->addWidget(new QLabel("Pings:", this));
    row->addWidget(m_count);
    row->addWidget(new QLabel("every", this));
    row->addWidget(m_every);
    row->addStretch(1);
    row->addWidget(m_go);
    lay->addLayout(row);
    m_state = new QLabel("Not sending. Pings from other stations show below.", this);
    lay->addWidget(m_state);
    m_tree = new QTreeWidget(this);
    m_tree->setHeaderLabels({ "Station / ping", "Heard", "Their position", "Distance", "Signature" });
    m_tree->header()->setStretchLastSection(false);
    lay->addWidget(m_tree, 1);
    lay->addWidget(new QLabel("Results are saved automatically to " + QString(mesh25::dataDir()).replace(QDir::homePath(), "~") + "/rangetest.csv "
                              "— nothing to do.", this));

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &RangeTestWindow::sendNext);
    connect(m_go, &QPushButton::clicked, this, [this]() { m_run.isEmpty() ? start() : stop(); });
}

void RangeTestWindow::start()
{
    m_run = QString::number(QRandomGenerator::global()->bounded(0x1000, 0xFFFF), 16).toUpper();
    m_n = 0;
    m_of = m_count->value();
    m_count->setEnabled(false);
    m_every->setEnabled(false);
    m_go->setText("Stop");
    sendNext();
    m_timer->start(m_every->value() * 1000);
}

void RangeTestWindow::stop()
{
    m_timer->stop();
    if (!m_run.isEmpty())
        m_state->setText(QString("Run %1 stopped after %2 of %3 pings.").arg(m_run).arg(m_n).arg(m_of));
    m_run.clear();
    m_count->setEnabled(true);
    m_every->setEnabled(true);
    m_go->setText("Start");
}

void RangeTestWindow::sendNext()
{
    if (m_run.isEmpty()) return;
    if (m_n >= m_of) {
        const QString run = m_run;
        stop();
        m_state->setText(QString("Run %1 done: %2 pings sent.").arg(run).arg(m_of));
        return;
    }
    ++m_n;
    QJsonObject c;
    c.insert("type", "range-ping");
    c.insert("run", m_run);
    c.insert("n", m_n);
    c.insert("of", m_of);
    c.insert("pos", m_pos ? m_pos() : QString());
    m_cmd(c);
    if (m_n >= m_of) {                      // last one queued: finish after it is sent
        m_timer->stop();
        const QString run = m_run;
        m_run.clear();
        m_count->setEnabled(true);
        m_every->setEnabled(true);
        m_go->setText("Start");
        m_state->setText(QString("Run %1: last ping (%2 of %2) queued.").arg(run).arg(m_of));
    }
}

void RangeTestWindow::onSent(const QVariantMap &d)
{
    const QString run = d.value("run").toString();
    m_state->setText(QString("Run %1: ping %2 of %3 sent from %4.")
                         .arg(run).arg(d.value("n").toInt()).arg(d.value("of").toInt())
                         .arg(d.value("pos").toString().isEmpty() ? QString("(no position)") : d.value("pos").toString()));
    logCsv({ QDateTime::currentDateTimeUtc().toString(Qt::ISODate), "sent", m_me, run,
             QString::number(d.value("n").toInt()), QString::number(d.value("of").toInt()),
             d.value("pos").toString(), QString(), QString(), QString() });
}

void RangeTestWindow::onRx(const QVariantMap &d)
{
    const QString from = d.value("from").toString(), run = d.value("run").toString();
    const int n = d.value("n").toInt(), of = d.value("of").toInt();
    const QString pos = d.value("pos").toString(), ver = d.value("verification").toString();
    const QString key = from + '|' + run;

    QString dist;
    double la1, lo1, la2, lo2;
    const QString myPos = m_pos ? m_pos() : QString();
    if (posToLatLon(pos, la1, lo1) && posToLatLon(myPos, la2, lo2))
        dist = QString::number(Geo::distanceKm(la1, lo1, la2, lo2), 'f', 1) + " km";

    QSet<int> &got = m_heard[key];
    const bool dup = got.contains(n);
    got.insert(n);
    QTreeWidgetItem *top = m_runs.value(key);
    if (!top) {
        top = new QTreeWidgetItem(m_tree);
        m_runs.insert(key, top);
        m_tree->insertTopLevelItem(0, m_tree->takeTopLevelItem(m_tree->indexOfTopLevelItem(top)));
        top->setExpanded(true);
    }
    const int highest = *std::max_element(got.cbegin(), got.cend());
    top->setText(0, QString("%1 — run %2").arg(from, run));
    top->setText(1, QString("%1 of %2 (%3%)").arg(got.size()).arg(of)
                        .arg(of > 0 ? got.size() * 100 / of : 0));
    top->setToolTip(1, QString("%1 heard; the last one numbered %2").arg(got.size()).arg(highest));
    if (!dup) {
        QTreeWidgetItem *it = new QTreeWidgetItem(top, {
            QString("#%1  %2").arg(n).arg(QDateTime::currentDateTime().toString("HH:mm:ss")),
            "heard", pos, dist, ver });
        if (ver == "Invalid") it->setForeground(4, QBrush(QColor("#ff6b6b")));
        top->insertChild(0, top->takeChild(top->indexOfChild(it)));
    }
    for (int c = 0; c < m_tree->columnCount(); ++c) m_tree->resizeColumnToContents(c);
    logCsv({ QDateTime::currentDateTimeUtc().toString(Qt::ISODate), "heard", from, run,
             QString::number(n), QString::number(of), pos, myPos,
             dist.isEmpty() ? QString() : dist.chopped(3), ver });
}

void RangeTestWindow::logCsv(const QStringList &fields)
{
    const QString dir = mesh25::dataDir();
    QDir().mkpath(dir);
    QFile f(dir + "/rangetest.csv");
    const bool fresh = !f.exists();
    if (!f.open(QIODevice::Append | QIODevice::Text)) return;
    if (fresh) f.write("utc,event,station,run,ping,of,position,my_position,distance_km,signature\n");
    QStringList q;
    for (QString v : fields) {
        v.replace('"', "\"\"");
        q << (v.contains(',') ? '"' + v + '"' : v);
    }
    f.write((q.join(',') + '\n').toUtf8());
}
