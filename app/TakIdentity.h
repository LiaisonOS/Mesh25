//
// Author : Sylvain Deguire (VA2OPS)
//
#pragma once
#include <QByteArray>
#include <QString>

// Per-station TLS identity for the local TAK-server bridge. Generated with
// libcrypto on first run and stored in the app's data dir — no key ever ships
// in a package or the repo. ATAK devices trust it by importing the
// mesh25-truststore.p12 this exports (pw atakatak).
//
// Desktop twist: ATAK devices dial this station over the LAN, so the server
// leaf's subjectAltName must carry the station's CURRENT addresses. ensure()
// re-mints the leaf (keeping the CA) whenever an address is missing — an
// already-imported truststore stays valid, since it only holds the CA.
namespace TakIdentity {

// Load the identity from app data, generating it on first run and re-minting
// the server leaf when the station's addresses changed since generation.
bool ensure(QString *err = nullptr);

// PEM of the server leaf certificate / its private key / the Mesh25-CA that
// signed it. Empty until ensure() has succeeded. certChainPem() is leaf+CA,
// ready for QSslConfiguration::setLocalCertificateChain.
QByteArray certPem();
QByteArray keyPem();
QByteArray caCertPem();
QByteArray certChainPem();

// Where the exports land: the folder the operator picked (persisted by the
// caller). Empty = alongside the identity in the app data dir.
void setExportDir(const QString &dir);

// Build mesh25-truststore.p12 (CA only, password "atakatak") in the export
// folder. Returns the file's full path, or an empty string with *err set.
QString exportTruststore(QString *err = nullptr);

// Build mesh25-client.p12 (password "atakatak"): a throwaway client identity
// signed by this station's CA, for ATAK's "client certificate" slot. The
// bridge runs VerifyNone, so this cert grants nothing — it only satisfies
// ATAK's UI.
QString exportClientCert(QString *err = nullptr);

} // namespace TakIdentity
