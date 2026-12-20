//
// Mesh25 — TileFetcher.cpp
// Author : Sylvain Deguire (VA2OPS)
// Purpose: On-demand online tile fetcher for the shared YAAC/LiaisonSAR map
//          cache (see TileFetcher.h). Modeled on the LiaisonSAR plugin's Java
//          TileFetcher: honest User-Agent, few parallel requests, back off
//          when the network is gone.
//
#include "TileFetcher.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QLocale>
#include <QSqlError>
#include <QStorageInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTimer>
#include <QUrl>
#include <QVariant>

static const int    kParallel = 2;       // OSM tile-usage etiquette: 2 at a time
static const int    kMaxQueue = 600;
static const int    kQuietMs  = 60000;   // repeated failures → quiet for 1 min
static const char  *kUserAgent = "Mesh25-LiaisonOS/1.2 (+https://liaisonos.com)";

// Diagnostic log: every decision the fetcher takes, with its reason, in
// ~/.local/share/liaisonos/mesh25/tilefetch.log — the file to read (or send)
// when "it does not download" and nobody can see why.
void TileFetcher::log(const QString &line)
{
    static QFile f(QDir::homePath() + "/.local/share/liaisonos/mesh25/tilefetch.log");
    if (!f.isOpen()) {
        QDir().mkpath(QFileInfo(f.fileName()).absolutePath());
        f.open(QIODevice::Append | QIODevice::Text);
    }
    if (f.isOpen()) {
        f.write(QDateTime::currentDateTime().toString("HH:mm:ss.zzz ").toUtf8()
                + line.toUtf8() + "\n");
        f.flush();
    }
}

TileFetcher::TileFetcher(QObject *parent) : QObject(parent)
{
    connect(&m_nam, &QNetworkAccessManager::finished, this, &TileFetcher::onFinished);
    log("=== fetcher created ===");
}

QString TileFetcher::keyOf(int z, int x, int y)
{
    return QString::number(z) + "/" + QString::number(x) + "/" + QString::number(y);
}

void TileFetcher::setSource(const MapTiles::CacheSource &src)
{
    // Same file is not enough: an edited URL or a freshly entered API key
    // must take effect without restarting Mesh25.
    if (m_src.file == src.file && m_src.urlTemplate == src.urlTemplate
        && m_src.apiKey == src.apiKey && m_ok) return;
    m_src = src;
    m_queue.clear(); m_queued.clear(); m_inflight.clear(); m_failed.clear();
    m_parked.clear(); m_attempts.clear();
    m_errors = 0; m_quietUntil = 0;
    m_saidNotOk = false; m_saidZoom = false;
    m_batchTotal = 0; m_batchDone = 0;
    m_conn.clear();
    m_ok = !m_src.urlTemplate.isEmpty()
        && !(m_src.urlTemplate.contains("{api_key}") && m_src.apiKey.isEmpty());
    log(QString("source: %1  z%2-%3  url=%4  key=%5  -> %6")
            .arg(m_src.name).arg(m_src.minZ).arg(m_src.maxZ)
            .arg(m_src.urlTemplate.isEmpty() ? "EMPTY!" : m_src.urlTemplate,
                 m_src.apiKey.isEmpty() ? "none" : "set",
                 m_ok ? "CAN FETCH" : "CANNOT FETCH"));
    if (!m_ok)
        emit status(m_src.name + ": downloads OFF — "
                    + (m_src.urlTemplate.isEmpty() ? "no URL template in its source definition"
                                                   : "needs an API key (Tiles ▸ Edit sources…)"),
                    true);
}

QString TileFetcher::urlFor(int z, int x, int y) const
{
    QString u = m_src.urlTemplate;
    u.replace("{z}", QString::number(z));
    u.replace("{x}", QString::number(x));
    u.replace("{y}", QString::number(y));
    u.replace("{api_key}", m_src.apiKey);
    return u;
}

int TileFetcher::pending() const
{
    return m_queue.size() + m_inflight.size();
}

void TileFetcher::request(int z, int x, int y, bool force)
{
    if (!m_ok) { if (!m_saidNotOk) { m_saidNotOk = true;
                     log("request REFUSED: source cannot fetch (empty url or missing key)"); }
                 return; }
    if (z < m_src.minZ || z > m_src.maxZ) {
        if (!m_saidZoom) { m_saidZoom = true;
            log(QString("request REFUSED: z%1 outside source range z%2-%3")
                    .arg(z).arg(m_src.minZ).arg(m_src.maxZ));
            emit status(QString("%1: no downloads at zoom %2 (source allows z%3-z%4)")
                            .arg(m_src.name).arg(z).arg(m_src.minZ).arg(m_src.maxZ), true); }
        return;
    }
    const QString key = keyOf(z, x, y);
    if (force) { m_failed.remove(key); m_parked.remove(key); m_attempts.remove(key); }
    if (m_queued.contains(key) || m_inflight.contains(key)) return;
    if (m_failed.contains(key)) { log("skip " + key + ": on the session failed-list"); return; }
    if (m_parked.contains(key)) { log("skip " + key + ": parked until the next resume"); return; }
    if (m_queue.size() >= kMaxQueue) { log("skip " + key + ": queue full"); return; }
    log("queued " + key);
    ++m_batchTotal;
    emit progress(m_batchDone, m_batchTotal);
    m_queue.append(QVector<int>{z, x, y});
    m_queued.insert(key);
    pump();
}

void TileFetcher::pump()
{
    if (!m_ok) return;
    if (QDateTime::currentMSecsSinceEpoch() < m_quietUntil) return;
    while (m_inflight.size() < kParallel && !m_queue.isEmpty()) {
        const QVector<int> t = m_queue.takeFirst();
        const QString key = keyOf(t[0], t[1], t[2]);
        m_queued.remove(key);
        m_inflight.insert(key);
        QNetworkRequest req((QUrl(urlFor(t[0], t[1], t[2]))));
        req.setHeader(QNetworkRequest::UserAgentHeader, kUserAgent);
        // Ask for PNG explicitly, exactly like the YAAC fetcher does. Without
        // it Google content-negotiates a format Qt may not decode here — the
        // tile then fails validation and gets blacklisted: "Google never
        // downloads, only in Mesh25".
        req.setRawHeader("Accept", "image/png,image/*;q=0.9");
        // 15 s, not 8: big tiles (satellite imagery) on a slow link were timing
        // out into three strikes and a session park — "stuck at 13%".
        req.setTransferTimeout(15000);
        QNetworkReply *r = m_nam.get(req);
        r->setProperty("z", t[0]);
        r->setProperty("x", t[1]);
        r->setProperty("y", t[2]);
        // The cache db this reply belongs to. setSource() clears the queue but
        // cannot recall requests already on the wire: without this tag their
        // replies would be stored into whatever source is current when they
        // land — another provider's imagery, cached forever (the mixed-tile
        // patchwork that "Re-download view" existed to repair).
        r->setProperty("src", m_src.file);
        log("GET " + key + "  " + urlFor(t[0], t[1], t[2]));
    }
}

void TileFetcher::onFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    const int z = reply->property("z").toInt();
    const int x = reply->property("x").toInt();
    const int y = reply->property("y").toInt();
    const QString key = keyOf(z, x, y);
    m_inflight.remove(key);

    const QString src = reply->property("src").toString();
    if (src != m_src.file) {
        log("DROP " + key + ": fetched for " + QFileInfo(src).fileName()
            + " but the source is now " + QFileInfo(m_src.file).fileName());
        pump();   // keep the new source's queue moving
        return;   // never store one provider's tile in another's cache
    }

    if (reply->error() == QNetworkReply::NoError) {
        m_errors = 0;
        m_throttleStreak = 0;        // the provider serves us again
        m_attempts.remove(key);
        const QByteArray data = reply->readAll();
        // A captive portal or error page is not a tile: store only what
        // actually decodes as an image.
        QImage probe;
        const bool decoded = !data.isEmpty() && probe.loadFromData(data);
        QString serr;
        if (decoded && store(z, x, y, data, &serr)) {
            m_storeFails = 0;
            log(QString("OK  %1  %2 bytes stored").arg(key).arg(data.size()));
            emit tileStored(z, x, y);
            const int left = m_queue.size() + m_inflight.size();
            emit status(left > 0 ? QString("downloading map… %1 tiles left").arg(left)
                                 : QString("map downloads: up to date"), false);
        } else if (decoded) {
            // The tile is FINE — the CACHE cannot be written (disk full,
            // permissions, corruption). This must be LOUD: silently retrying
            // showed "0% and no message" for an entire afternoon. Park the
            // tile, tell the operator the diagnosed reason once, and stop
            // hammering a dead cache after a few failures.
            ++m_storeFails;
            m_parked.insert(key);
            log("STORE FAIL " + key + ": " + serr);
            if (m_storeFails == 1) {
                const QString why = diagnoseStore(serr);
                emit status("cannot WRITE the map cache — " + why, true);
                emit cacheTrouble(m_src.file, why);
            }
            if (m_storeFails == 6) {
                m_ok = false;
                emit status(m_src.name + ": downloads STOPPED — the cache file cannot "
                            "be written. Fix or recreate it (🗂 Tiles).", true);
            }
        } else if (++m_attempts[key] < 3) {
            log(QString("BAD %1  %2 bytes, first=%3 — not a decodable tile, retry %4/3")
                    .arg(key).arg(data.size())
                    .arg(QString(data.left(8).toHex())).arg(m_attempts[key]));
            // Not a decodable tile this time (format negotiation, captive
            // portal, truncated body): retry, never blacklist outright — a
            // permanent ban on a transient answer is how "Google never
            // downloads" happened.
            m_queue.append(QVector<int>{z, x, y});
            m_queued.insert(key);
        } else {
            m_failed.insert(key);
        }
    } else {
        const int http = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        log(QString("ERR %1  http=%2  %3").arg(key).arg(http).arg(reply->errorString()));
        emit status(QString("%1: download error%2 — %3")
                        .arg(m_src.name)
                        .arg(http ? QString(" HTTP %1").arg(http) : QString())
                        .arg(reply->errorString()), true);
        if (http == 401 || http == 403 || http == 404) {
            // The server answered: this tile (or key) is a no — connectivity
            // is fine, so keep going, just never ask for it again.
            m_failed.insert(key);
        } else {
            // Transient (timeout, 429 throttle, offline): the tile goes BACK
            // to the front of the queue — a "re-download view" repair must
            // eventually cover every tile, not silently drop the stragglers.
            const bool throttled = (http == 429);
            if (throttled) {
                // Throttling is the SERVER pacing us, never the tile's fault:
                // no strike. (429s used to burn the three strikes and park
                // every tile for the session — the fetch froze mid-batch and
                // "never resumed".)
                m_queue.prepend(QVector<int>{z, x, y});
                m_queued.insert(key);
            } else if (++m_attempts[key] < 3) {
                m_queue.prepend(QVector<int>{z, x, y});
                m_queued.insert(key);
            } else {
                // Three transient strikes: PARK it, don't ban it — the next
                // resume lifts the park, so a bad patch of network can never
                // freeze the rest of the session.
                m_parked.insert(key);
            }
            if (throttled || ++m_errors >= 3) {
                emit status(throttled
                        ? m_src.name + ": provider throttling — short pause, then resuming"
                        : "offline — map downloads paused (cache only), retrying in 1 min",
                        true);
                // Throttled: a short polite pause. Offline: a longer one. The
                // queue is KEPT either way and drains when we wake up.
                const int quiet = throttled ? 10000 : kQuietMs;
                m_quietUntil = QDateTime::currentMSecsSinceEpoch() + quiet;
                QTimer::singleShot(quiet + 50, this, [this] {
                    m_errors = 0;
                    // Amnesty: parked tiles and their strike counts reset, so
                    // the viewport's re-request really retries them.
                    m_parked.clear();
                    m_attempts.clear();
                    emit resumed();
                    pump();
                });
            }
        }
    }
    // Batch bookkeeping: anything no longer pending (stored, parked or
    // failed) counts as done; a requeued transient stays pending. When the
    // batch drains, report completion and start fresh.
    const QString doneKey = keyOf(z, x, y);
    if (!m_queued.contains(doneKey) && !m_inflight.contains(doneKey)) ++m_batchDone;
    if (m_queue.isEmpty() && m_inflight.isEmpty()) {
        emit progress(m_batchTotal, m_batchTotal);
        m_batchTotal = 0;
        m_batchDone = 0;
    } else {
        emit progress(m_batchDone, m_batchTotal);
    }
    pump();
}

bool TileFetcher::openStore(QString *err)
{
    if (!m_conn.isEmpty()) return true;
    QDir().mkpath(QFileInfo(m_src.file).absolutePath());
    const QString name = "tilefetch_" + QString::number(qHash(m_src.file), 16);
    QSqlDatabase db = QSqlDatabase::contains(name)
                    ? QSqlDatabase::database(name)
                    : QSqlDatabase::addDatabase("QSQLITE", name);
    if (!db.isOpen()) {
        db.setDatabaseName(m_src.file);
        if (!db.open()) {
            if (err) *err = "cannot open: " + db.lastError().text();
            return false;
        }
    }
    QSqlQuery q(db);
    // YAAC (LiaisonSAR plugin) may be writing the same file at the same time.
    q.exec("PRAGMA busy_timeout = 3000");
    // Full durability, explicitly: a tile cache rebuilt is minutes, a corrupt
    // shared cache is an afternoon (lived it). Never trade safety for speed
    // on a file three applications write.
    q.exec("PRAGMA synchronous = FULL");
    // Normalize a cache that was left in WAL mode (its writes then hide in
    // the -wal file, invisible to other readers): fold the WAL in and use
    // plain journaling, so every stored tile lands in the main .db at once.
    q.exec("PRAGMA wal_checkpoint(TRUNCATE)");
    q.exec("PRAGMA journal_mode = DELETE");
    // Same schema as the LiaisonSAR TileCache — one shared format everywhere.
    q.exec("CREATE TABLE IF NOT EXISTS tiles ("
           "z INTEGER NOT NULL, "
           "x INTEGER NOT NULL, "
           "y INTEGER NOT NULL, "
           "data BLOB NOT NULL, "
           "extension TEXT NOT NULL, "
           "created_at INTEGER NOT NULL, "
           "updated_at INTEGER, "
           "expires_at INTEGER, "
           "PRIMARY KEY (z, x, y))");
    m_conn = name;
    return true;
}

void TileFetcher::reopenStore()
{
    m_conn.clear();          // the old connection was removed with the dead db
    m_storeFails = 0;
    m_parked.clear();
    m_attempts.clear();
    m_ok = !m_src.urlTemplate.isEmpty()
        && !(m_src.urlTemplate.contains("{api_key}") && m_src.apiKey.isEmpty());
    log("reopenStore: fresh cache for " + m_src.file
        + (m_ok ? " — fetching re-armed" : " — still cannot fetch (url/key)"));
}

QString TileFetcher::diagnoseStore(const QString &sqlErr) const
{
    const QStorageInfo st(QFileInfo(m_src.file).absolutePath());
    if (st.isValid() && st.bytesAvailable() < 16LL * 1024 * 1024)
        return QString("the disk is FULL (%1 free): free some space")
                   .arg(QLocale().formattedDataSize(st.bytesAvailable()));
    const QFileInfo fi(m_src.file);
    if (fi.exists() && !fi.isWritable())
        return "the cache file is NOT WRITABLE (owner/permissions)";
    // SQLite writes need to CREATE a journal beside the db: a read-only
    // DIRECTORY, or a stale root-owned -journal/-wal leftover (a persistence
    // restore run as root does this), blocks every write while the .db file
    // itself looks perfectly fine.
    if (!QFileInfo(fi.absolutePath()).isWritable())
        return "the cache DIRECTORY is not writable (owner/permissions): "
               + fi.absolutePath();
    for (const QString &side : { m_src.file + "-journal", m_src.file + "-wal" }) {
        const QFileInfo si(side);
        if (si.exists() && !si.isWritable())
            return "a stale journal file blocks writes (wrong owner): " + side;
    }
    if (sqlErr.contains("locked", Qt::CaseInsensitive))
        return "another program holds the cache locked (YAAC running?) — close it";
    if (sqlErr.contains("malformed", Qt::CaseInsensitive)
        || sqlErr.contains("corrupt", Qt::CaseInsensitive)
        || sqlErr.contains("not a database", Qt::CaseInsensitive))
        return "the cache file is CORRUPT";
    return sqlErr;
}

bool TileFetcher::store(int z, int x, int y, const QByteArray &data, QString *err)
{
    if (!openStore(err)) return false;
    QSqlQuery q(QSqlDatabase::database(m_conn));
    q.prepare("INSERT OR REPLACE INTO tiles "
              "(z, x, y, data, extension, created_at, updated_at, expires_at) "
              "VALUES (?, ?, ?, ?, '.png', ?, ?, NULL)");
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    q.addBindValue(z);
    q.addBindValue(x);
    q.addBindValue(y);
    q.addBindValue(data);
    q.addBindValue(now);
    q.addBindValue(now);
    if (q.exec()) return true;
    if (err) *err = q.lastError().text();
    return false;
}
