//
// Mesh25 — chatorder_test.cpp
// Author : Sylvain Deguire (VA2OPS)
// Purpose: where a late chat line is inserted. Exit 0 = PASS.
//
//   g++ -std=c++17 -fPIC $(pkg-config --cflags Qt6Core) -Iapp \
//       test/chatorder_test.cpp $(pkg-config --libs Qt6Core) -o /tmp/chatorder && /tmp/chatorder
//
#include "ChatOrder.h"
#include <QString>
#include <cstdio>

struct M { QString who, origin, day; int seq = 0; qint64 at = 0; };
static int g_fails = 0;

static M line(const QString &who, int seq, qint64 at)
{
    M m; m.who = who; m.origin = who; m.day = "1122"; m.seq = seq; m.at = at; return m;
}
static M other(const QString &who, qint64 at) { M m; m.who = who; m.at = at; return m; }

static void check(const char *what, const QList<M> &h, const M &late, int want)
{
    const int got = lateInsertIndex(h, late);
    printf("  %s  %s (index %d, want %d)\n", got == want ? "\033[32m✓\033[0m" : "\033[31m✗\033[0m",
           what, got, want);
    if (got != want) ++g_fails;
}

int main()
{
    // The field case: A1, B speaks, A2 lost, A3. A2 was sent BEFORE B's line.
    QList<M> h = { line("A", 1, 10), other("B", 20), line("A", 3, 40) };
    check("late #2 sent before B's line goes before it", h, line("A", 2, 15), 1);
    check("late #2 sent after B's line goes after it",   h, line("A", 2, 25), 2);
    check("no send time: just before #3",                h, line("A", 2, 0), 2);

    // Never outside its author's own order, even with a skewed clock.
    check("clock early: still after #1",                 h, line("A", 2, 5), 1);
    check("clock late: still before #3",                 h, line("A", 2, 99), 2);

    // Lost LAST line (found by the QRT): after everything said since #1.
    QList<M> t = { line("A", 1, 10), other("B", 20), other("C", 30) };
    check("last line sent between B and C",              t, line("A", 2, 25), 2);
    check("last line sent after everyone",               t, line("A", 2, 35), 3);

    // Several stations, several holes from the same author.
    QList<M> m = { line("A", 1, 10), other("B", 12), line("A", 2, 14), other("C", 16),
                   other("B", 18), line("A", 5, 30) };
    check("#3 lands after C's line by time",             m, line("A", 3, 17), 4);
    check("other authors' numbers are ignored",          m, line("A", 4, 25), 5);

    printf(g_fails ? "\033[31m❌ %d failure(s)\033[0m\n" : "\033[32m✅ CHAT ORDER OK\033[0m\n", g_fails);
    return g_fails ? 1 : 0;
}
