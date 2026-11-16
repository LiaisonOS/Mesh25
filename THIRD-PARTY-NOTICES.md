# Third-party notices

Mesh25 is licensed under the MIT License (see `LICENSE`). It links and builds on
the following third-party components, whose licenses apply to those components.

## Qt 6 — LGPL v3
Mesh25 **dynamically links** the Qt 6 libraries (Core, Gui, Widgets, Network,
SerialPort), used under the **GNU Lesser General Public License v3**. Per the
LGPL, users are free to replace the Qt libraries with modified versions and
relink; dynamic linking satisfies this. Qt is a trademark of The Qt Company.
Source and license: https://www.qt.io/licensing and https://code.qt.io

## OpenSSL — Apache License 2.0
Ed25519 signing/verification uses **OpenSSL 3** (libssl/libcrypto), under the
Apache License 2.0. https://www.openssl.org

## zlib — zlib License
Packet payload compression uses **zlib** (raw DEFLATE), under the zlib License.
https://zlib.net

## ChatterVox — MIT License (inspiration & credit)
Mesh25 grew out of QtChattervox, a Qt front-end to **ChatterVox** by
**Brannon Dorsey** — an open-source (MIT) signed text-messaging protocol for
amateur packet radio: https://github.com/brannondorsey/chattervox

Mesh25 is a clean-sheet, all-C++ reimplementation: it contains **no ChatterVox
source code**, uses its own packet format, and replaces ChatterVox's ECDSA P-192
cryptography with Ed25519. It keeps the spirit — authenticated text over amateur
radio — and we gratefully acknowledge ChatterVox as the foundation and
inspiration. (ChatterVox's MIT license is included in its repository.)
