QT += core gui widgets network serialport

TARGET   = Mesh25
TEMPLATE = app

CONFIG  += c++17

INCLUDEPATH += engine app

# GUI (carried over from QtChattervox, backend swapped for the in-process engine)
SOURCES += app/main.cpp app/MainWindow.cpp app/MailWindow.cpp app/NetMapWindow.cpp
HEADERS += app/MainWindow.h app/MailWindow.h app/NetMapWindow.h app/Geo.h

# Native engine (no Node, no bridge)
SOURCES += engine/Crypto.cpp engine/Compression.cpp engine/Packet.cpp \
           engine/Keystore.cpp engine/Ax25.cpp engine/KissFraming.cpp \
           engine/KissTnc.cpp engine/MeshEngine.cpp
HEADERS += engine/Hex.h engine/Crypto.h engine/Compression.h engine/Packet.h \
           engine/Keystore.h engine/Ax25.h engine/KissFraming.h \
           engine/KissTnc.h engine/MeshEngine.h

LIBS += -lssl -lcrypto -lz
