//
// Author  : Sylvain Deguire (VA2OPS)
// Date    : November 2026
// Purpose : Where a chat line that arrived late belongs in a room's history.
//           Its place among its author's own lines is certain (after #n-1,
//           before #n+1). Between those, other stations may have spoken, so
//           it goes by time: the author's send time against each line's time.
//
#pragma once

#include <QList>

template <class M>
int lateInsertIndex(const QList<M> &hist, const M &m)
{
    int lo = -1;
    int hi = hist.size();
    for (int i = 0; i < hist.size(); ++i) {
        const M &x = hist[i];
        if (x.seq == 0 || x.origin != m.origin || x.day != m.day) continue;
        if (x.seq < m.seq) lo = i;
        else if (x.seq > m.seq && hi == hist.size()) hi = i;
    }
    if (hi <= lo) hi = lo + 1;
    if (m.at <= 0) return hi;                // no send time: just before its next line
    for (int i = lo + 1; i < hi; ++i)
        if (hist[i].at > m.at) return i;
    return hi;
}
