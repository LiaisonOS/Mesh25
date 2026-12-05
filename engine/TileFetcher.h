//
// Mesh25 — TileFetcher.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: Phase 2 of the shared map cache — fetch tiles missing from the
//          pinned YAAC/LiaisonSAR cache from its online provider, on demand,
//          and store them into the SAME per-provider SQLite cache (one cache,
//          grown by whichever app is used). Offline, or after repeated
//          failures, it goes quiet and the map simply shows what the cache
//          holds. Cached tiles never expire: this fetcher only ADDS tiles,
//          it never refreshes one that exists.
//
#pragma once

#include <QObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QVector>
#include <QNetworkAccessManager>
#include "MapTiles.h"

class QNetworkReply;

class TileFetcher : public QObject
{
    Q_OBJECT
public:
    explicit TileFetcher(QObject *parent = nullptr);

    // The provider to fetch for (the pinned cache source); clears the queue
    // when it changes. A template needing {api_key} with none configured
    // disables fetching — a wall of 401s helps no one.
    void setSource(const MapTiles::CacheSource &src);
    bool canFetch() const { return m_ok; }

    // Queue one tile (deduped). force: fetch even if the server refused it
    // earlier this session — used by "re-download view" to replace tiles that
    // are in the cache but wrong (an old polluted cache, a half-drawn tile).
    void request(int z, int x, int y, bool force = false);

    // Diagnostic log (also usable by the map window for its gate decisions):
    // ~/.local/share/liaisonos/mesh25/tilefetch.log
    static void log(const QString &line);

signals:
    void tileStored(int z, int x, int y);   // now in the cache db — redraw it
    // User-facing state for the map's status strip: problems are loud and
    // persistent (the operator must never wonder WHY nothing downloads),
    // progress is quiet and disappears when idle.
    void status(const QString &msg, bool problem);
    // Batch progress: done/total of everything queued since the fetcher was
    // last idle. Reaches (total, total) when the batch completes, then resets.
    void progress(int done, int total);
    // The offline back-off ended: the viewport should re-request what is
    // still missing (the queue was dropped when we went quiet).
    void resumed();

private slots:
    void onFinished(QNetworkReply *reply);

private:
    static QString keyOf(int z, int x, int y);
    void pump();                            // keep up to kParallel requests out
    bool openStore();                       // RW connection, creates the db/table
    bool store(int z, int x, int y, const QByteArray &data);
    QString urlFor(int z, int x, int y) const;

    QNetworkAccessManager  m_nam;
    MapTiles::CacheSource  m_src;
    bool                   m_ok = false;
    QString                m_conn;          // write connection name
    QList<QVector<int>>    m_queue;         // {z,x,y} waiting
    QSet<QString>          m_queued;        // mirror of m_queue for dedup
    QSet<QString>          m_inflight;      // on the wire
    QSet<QString>          m_failed;        // server said no: not re-asked this session
    QHash<QString, int>    m_attempts;      // transient failures per tile (3 strikes)
    int                    m_errors = 0;    // consecutive network failures
    qint64                 m_quietUntil = 0; // offline backoff deadline (ms epoch)
    bool                   m_saidNotOk = false, m_saidZoom = false;  // log once
    int                    m_batchTotal = 0, m_batchDone = 0;  // progress batch
};
