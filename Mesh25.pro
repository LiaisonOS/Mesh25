QT += core gui widgets network serialport sql websockets

TARGET   = Mesh25
TEMPLATE = app

CONFIG  += c++17

INCLUDEPATH += engine app

# Remote-head server: QtWebSockets statically linked, same arrangement as
# QtPatWinlink (the stations ship no dynamic Qt6WebSockets for Qt apps).
QTWEBSOCKETS_LIB = /home/va2ops/LiaisonOS/libs/qtwebsockets/build/lib/x86_64-linux-gnu/libQt6WebSockets.a
QTWEBSOCKETS_INC = /home/va2ops/LiaisonOS/libs/qtwebsockets/build/include/QtWebSockets
INCLUDEPATH += $$QTWEBSOCKETS_INC
LIBS        += $$QTWEBSOCKETS_LIB

# GUI (carried over from QtChattervox, backend swapped for the in-process engine)
SOURCES += app/main.cpp app/MainWindow.cpp app/MailWindow.cpp app/NetMapWindow.cpp app/RangeTestWindow.cpp app/AudioLevels.cpp app/RawViewWindow.cpp app/TileSourcesDialog.cpp app/RemoteHead.cpp app/CotBridge.cpp app/TakIdentity.cpp app/ObjectManagerDialog.cpp app/WxService.cpp
HEADERS += app/Theme.h app/MainWindow.h app/MailWindow.h app/NetMapWindow.h app/RangeTestWindow.h app/AudioLevels.h app/Geo.h app/WindowMemory.h app/ChatOrder.h app/RawViewWindow.h app/TileSourcesDialog.h app/RemoteHead.h app/CotBridge.h app/TakIdentity.h app/ObjectManagerDialog.h app/WxService.h app/UtmGrid.h

# Native engine (no Node, no bridge)
SOURCES += engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
           engine/Keystore.cpp engine/Ax25.cpp engine/KissFraming.cpp \
           engine/KissTnc.cpp engine/MeshEngine.cpp engine/CallsignDb.cpp \
           engine/MapTiles.cpp engine/TileFetcher.cpp engine/Aprs.cpp
HEADERS += engine/Instance.h engine/Hex.h engine/Crypto.h engine/Compression.h engine/Packet.h \
           engine/Keystore.h engine/Ax25.h engine/KissFraming.h \
           engine/KissTnc.h engine/MeshEngine.h engine/CallsignDb.h \
           engine/MapTiles.h engine/TileFetcher.h engine/Aprs.h

# Scripted-drill support (ScenarioRunner + on-screen typing + the three
# Shift+Ctrl bindings) is a DEV facility for demo recordings and scripted
# on-air tests. It is EXCLUDED from production builds at the build level:
# the sources are not compiled, nothing is linked, and all GUI touchpoints
# are behind #ifdef MESH25_DRILL - a production binary contains none of it.
#     dev build:   ./build.sh --drill     (qmake6 Mesh25.pro CONFIG+=drill)
#     prod build:  ./build.sh
drill {
    DEFINES += MESH25_DRILL
    SOURCES += engine/ScenarioRunner.cpp
    HEADERS += engine/ScenarioRunner.h
    # ./build.sh --drill --nobeacons : no automatic beacons (recorded drills)
    nobeacons: DEFINES += MESH25_NOBEACONS
}

LIBS += -lssl -lcrypto -lz
