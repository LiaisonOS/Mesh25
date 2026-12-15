//
// Author : Sylvain Deguire (VA2OPS)
//
#include "TakIdentity.h"

#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QNetworkInterface>
#include <QSslCertificate>
#include <QStandardPaths>

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/pkcs12.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace {

// Two-tier, like a real TAK server: Mesh25-CA signs a separate server cert.
// ATAK's validator wants a leaf signed by the truststore CA, not the CA
// served as its own leaf.
QByteArray g_caPem;     // Mesh25-CA certificate
QByteArray g_caKeyPem;  // Mesh25-CA key (signs the leaf + client cert on demand)
QByteArray g_certPem;   // server leaf certificate (CN=mesh25)
QByteArray g_keyPem;    // server leaf key
QString    g_exportDir; // operator-chosen folder for the p12 exports

QString dataDir()
{
    QString d = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(d);
    return d;
}
QString caCertPath()    { return dataDir() + "/mesh25-ca.crt"; }
QString caKeyPath()     { return dataDir() + "/mesh25-ca.key"; }
QString certPath()      { return dataDir() + "/tak-server.crt"; }
QString keyPath()       { return dataDir() + "/tak-server.key"; }
QString p12Path()       { return dataDir() + "/mesh25-truststore.p12"; }
QString clientP12Path() { return dataDir() + "/mesh25-client.p12"; }

// Hand a finished file to the operator: copy it into the chosen export folder.
QString pushToExport(const QString &src, const QString &name, QString *err)
{
    if (g_exportDir.isEmpty()) return src;          // no folder picked: app data it is
    const QString dst = g_exportDir + "/" + name;
    QFile::remove(dst);                             // copy() refuses to overwrite
    if (!QFile::copy(src, dst)) {
        if (err) *err = "cannot copy to " + dst + " (kept at " + src + ")";
        return QString();
    }
    return dst;
}

// ATAK (BouncyCastle) rejects a p12 without an integrity MAC, and classic
// TAK tooling ships SHA1 MACs — not OpenSSL 3's SHA-256 default.
bool macP12(PKCS12 *p12, const char *pass)
{
    return PKCS12_set_mac(p12, pass, -1, nullptr, 0,
                          PKCS12_DEFAULT_ITER, EVP_sha1()) == 1;
}

bool writeP12(PKCS12 *p12, const QString &path)
{
    BIO *bp = BIO_new_file(path.toLocal8Bit().constData(), "wb");
    bool wrote = bp && i2d_PKCS12_bio(bp, p12);
    if (bp) BIO_free(bp);
    return wrote;
}

QByteArray certToPem(X509 *c)
{
    BIO *b = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(b, c);
    char *p = nullptr; long n = BIO_get_mem_data(b, &p);
    QByteArray out(p, int(n));
    BIO_free(b);
    return out;
}

QByteArray keyToPem(EVP_PKEY *k)
{
    BIO *b = BIO_new(BIO_s_mem());
    PEM_write_bio_PrivateKey(b, k, nullptr, nullptr, 0, nullptr, nullptr);
    char *p = nullptr; long n = BIO_get_mem_data(b, &p);
    QByteArray out(p, int(n));
    BIO_free(b);
    return out;
}

X509 *pemToCert(const QByteArray &pem)
{
    BIO *b = BIO_new_mem_buf(pem.constData(), pem.size());
    X509 *c = PEM_read_bio_X509(b, nullptr, nullptr, nullptr);
    BIO_free(b);
    return c;
}

EVP_PKEY *pemToKey(const QByteArray &pem)
{
    BIO *b = BIO_new_mem_buf(pem.constData(), pem.size());
    EVP_PKEY *k = PEM_read_bio_PrivateKey(b, nullptr, nullptr, nullptr);
    BIO_free(b);
    return k;
}

bool writePem(const QString &path, const QByteArray &pem, bool secret)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(pem);
    f.close();
    if (secret)
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

// The station's current non-loopback IPv4 addresses, for the leaf SAN and for
// the staleness check.
QList<QHostAddress> lanAddresses()
{
    QList<QHostAddress> out;
    const auto addrs = QNetworkInterface::allAddresses();
    for (const QHostAddress &a : addrs)
        if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback())
            out << a;
    return out;
}

// subjectAltName must cover every address ATAK may dial: loopback always, plus
// the LAN addresses at generation time for the tablets and phones on the net.
QByteArray sanString()
{
    QByteArray san = "DNS:localhost,IP:127.0.0.1";
    const auto addrs = lanAddresses();
    for (const QHostAddress &a : addrs)
        san += ",IP:" + a.toString().toLatin1();
    return san;
}

// Does the stored leaf cover every address the station holds right now?
// Extra (stale) addresses in the cert are harmless; a missing one means an
// ATAK on the LAN would fail hostname validation — re-mint then.
bool leafCoversCurrentAddresses(const QByteArray &leafPem)
{
    const QList<QSslCertificate> parsed = QSslCertificate::fromData(leafPem, QSsl::Pem);
    if (parsed.isEmpty()) return false;
    const auto san = parsed.first().subjectAlternativeNames();
    const QList<QString> ips = san.values(QSsl::IpAddressEntry);
    const auto addrs = lanAddresses();
    for (const QHostAddress &a : addrs)
        if (!ips.contains(a.toString())) return false;
    return true;
}

// Build a certificate. issuerCert/issuerKey null = self-signed (the CA).
X509 *makeCert(EVP_PKEY *pkey, const char *cn, X509 *issuerCert, EVP_PKEY *issuerKey,
               bool isCa, const char *eku, const QByteArray &san)
{
    X509 *cert = X509_new();
    if (!cert) return nullptr;

    X509_set_version(cert, 2); // v3

    unsigned char serial[8];
    RAND_bytes(serial, sizeof serial);
    serial[0] &= 0x7F; // keep the serial positive
    BIGNUM *bn = BN_bin2bn(serial, sizeof serial, nullptr);
    BN_to_ASN1_INTEGER(bn, X509_get_serialNumber(cert));
    BN_free(bn);

    X509_gmtime_adj(X509_getm_notBefore(cert), -60L * 60 * 24);       // 1 day back (clock skew)
    X509_gmtime_adj(X509_getm_notAfter(cert), 60L * 60 * 24 * 3650);  // 10 years

    X509_NAME *name = X509_get_subject_name(cert);
    auto add = [&](const char *field, const char *val) {
        X509_NAME_add_entry_by_txt(name, field, MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>(val), -1, -1, 0);
    };
    add("C", "CA"); add("O", "LiaisonOS"); add("OU", "Mesh25"); add("CN", cn);
    X509_set_issuer_name(cert, issuerCert ? X509_get_subject_name(issuerCert) : name);
    X509_set_pubkey(cert, pkey);

    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuerCert ? issuerCert : cert, cert, nullptr, nullptr, 0);
    auto addExt = [&](int nid, const char *value) {
        X509_EXTENSION *ex = X509V3_EXT_conf_nid(nullptr, &ctx, nid, value);
        if (!ex) return false;
        X509_add_ext(cert, ex, -1);
        X509_EXTENSION_free(ex);
        return true;
    };

    bool ok = addExt(NID_basic_constraints, isCa ? "critical,CA:TRUE" : "critical,CA:FALSE")
           && addExt(NID_key_usage, isCa ? "keyCertSign,cRLSign,digitalSignature"
                                         : "digitalSignature,keyEncipherment")
           && addExt(NID_subject_key_identifier, "hash");
    if (ok && eku) ok = addExt(NID_ext_key_usage, eku);
    if (ok && !san.isEmpty()) ok = addExt(NID_subject_alt_name, san.constData());
    if (!ok || !X509_sign(cert, issuerKey ? issuerKey : pkey, EVP_sha256())) {
        X509_free(cert);
        return nullptr;
    }
    return cert;
}

// Mint a fresh server leaf under the EXISTING CA (station address changed).
// The truststore and client p12 carry only the CA, so devices that already
// imported them stay trusted — nothing to re-import on the tablets.
bool regenerateLeaf(QString *err)
{
    auto fail = [&](const QString &m) { if (err) *err = m; return false; };

    X509 *ca = pemToCert(g_caPem);
    EVP_PKEY *caKey = pemToKey(g_caKeyPem);
    if (!ca || !caKey) {
        if (ca) X509_free(ca);
        if (caKey) EVP_PKEY_free(caKey);
        return fail("stored CA unreadable");
    }

    EVP_PKEY *srvKey = EVP_RSA_gen(2048);
    X509 *srv = srvKey ? makeCert(srvKey, "mesh25", ca, caKey,
                                  false, "serverAuth,clientAuth", sanString()) : nullptr;
    X509_free(ca); EVP_PKEY_free(caKey);
    if (!srv) {
        if (srvKey) EVP_PKEY_free(srvKey);
        return fail("server certificate generation failed");
    }

    g_certPem = certToPem(srv);
    g_keyPem  = keyToPem(srvKey);
    X509_free(srv); EVP_PKEY_free(srvKey);
    if (g_certPem.isEmpty() || g_keyPem.isEmpty())
        return fail("PEM encode failed");

    if (!writePem(certPath(), g_certPem, false))   return fail("cannot write " + certPath());
    if (!writePem(keyPath(), g_keyPem, true))      return fail("cannot write " + keyPath());
    return true;
}

bool generate(QString *err)
{
    auto fail = [&](const QString &m) { if (err) *err = m; return false; };

    EVP_PKEY *caKey = EVP_RSA_gen(2048);
    X509 *ca = caKey ? makeCert(caKey, "Mesh25-CA", nullptr, nullptr,
                                true, nullptr, QByteArray()) : nullptr;
    if (!ca) {
        if (caKey) EVP_PKEY_free(caKey);
        return fail("CA generation failed");
    }

    EVP_PKEY *srvKey = EVP_RSA_gen(2048);
    X509 *srv = srvKey ? makeCert(srvKey, "mesh25", ca, caKey,
                                  false, "serverAuth,clientAuth", sanString()) : nullptr;
    if (!srv) {
        if (srvKey) EVP_PKEY_free(srvKey);
        X509_free(ca); EVP_PKEY_free(caKey);
        return fail("server certificate generation failed");
    }

    g_caPem    = certToPem(ca);
    g_caKeyPem = keyToPem(caKey);
    g_certPem  = certToPem(srv);
    g_keyPem   = keyToPem(srvKey);
    X509_free(srv); EVP_PKEY_free(srvKey);
    X509_free(ca);  EVP_PKEY_free(caKey);
    if (g_caPem.isEmpty() || g_caKeyPem.isEmpty() || g_certPem.isEmpty() || g_keyPem.isEmpty())
        return fail("PEM encode failed");

    if (!writePem(caCertPath(), g_caPem, false))   return fail("cannot write " + caCertPath());
    if (!writePem(caKeyPath(), g_caKeyPem, true))  return fail("cannot write " + caKeyPath());
    if (!writePem(certPath(), g_certPem, false))   return fail("cannot write " + certPath());
    if (!writePem(keyPath(), g_keyPem, true))      return fail("cannot write " + keyPath());

    // The exports pair with this identity: drop any built for an older one.
    QFile::remove(p12Path());
    QFile::remove(clientP12Path());
    return true;
}

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace

namespace TakIdentity {

void setExportDir(const QString &dir)
{
    g_exportDir = dir.trimmed();
}

bool ensure(QString *err)
{
    if (g_certPem.isEmpty()) {
        // All four pieces, or regenerate the lot (also migrates the early
        // single-cert layout, which had no CA files).
        g_caPem    = readAll(caCertPath());
        g_caKeyPem = readAll(caKeyPath());
        g_certPem  = readAll(certPath());
        g_keyPem   = readAll(keyPath());
        if (g_caPem.isEmpty() || g_caKeyPem.isEmpty()
            || g_certPem.isEmpty() || g_keyPem.isEmpty()) {
            g_caPem.clear(); g_caKeyPem.clear(); g_certPem.clear(); g_keyPem.clear();
            return generate(err);
        }
    }
    // The station moved to another network since the leaf was minted? Keep the
    // CA (devices' truststores stay good) and re-mint only the leaf.
    if (!leafCoversCurrentAddresses(g_certPem))
        return regenerateLeaf(err);
    return true;
}

QByteArray certPem()      { return g_certPem; }
QByteArray keyPem()       { return g_keyPem; }
QByteArray caCertPem()    { return g_caPem; }
QByteArray certChainPem() { return g_certPem + g_caPem; }

QString exportTruststore(QString *err)
{
    auto fail = [&](const QString &m) { if (err) *err = m; return QString(); };
    if (!ensure(err)) return QString();

    X509 *ca = pemToCert(g_caPem);
    if (!ca) return fail("stored CA unreadable");

    // CA-only bag (no key), classic SHA1/3DES encoding like TAK tooling.
    STACK_OF(X509) *cas = sk_X509_new_null();
    sk_X509_push(cas, ca);
    PKCS12 *p12 = PKCS12_create("atakatak", "Mesh25-CA", nullptr, nullptr, cas,
                                NID_pbe_WithSHA1And3_Key_TripleDES_CBC,
                                NID_pbe_WithSHA1And3_Key_TripleDES_CBC,
                                PKCS12_DEFAULT_ITER, PKCS12_DEFAULT_ITER, 0);
    sk_X509_free(cas);
    X509_free(ca);
    if (!p12) return fail("PKCS12_create failed");

    bool wrote = macP12(p12, "atakatak") && writeP12(p12, p12Path());
    PKCS12_free(p12);
    if (!wrote) return fail("cannot write " + p12Path());

    return pushToExport(p12Path(), "mesh25-truststore.p12", err);
}

QString exportClientCert(QString *err)
{
    auto fail = [&](const QString &m) { if (err) *err = m; return QString(); };
    if (!ensure(err)) return QString();

    // Reuse the client p12 built on a previous start — but only if it parses
    // and carries a MAC (early builds wrote MAC-less ones ATAK rejects).
    if (QFile::exists(clientP12Path())) {
        BIO *bo = BIO_new_file(clientP12Path().toLocal8Bit().constData(), "rb");
        PKCS12 *old = bo ? d2i_PKCS12_bio(bo, nullptr) : nullptr;
        if (bo) BIO_free(bo);
        const bool good = old && PKCS12_mac_present(old);
        if (old) PKCS12_free(old);
        if (good)
            return pushToExport(clientP12Path(), "mesh25-client.p12", err);
        QFile::remove(clientP12Path());
    }

    X509 *ca = pemToCert(g_caPem);
    EVP_PKEY *caKey = pemToKey(g_caKeyPem);
    if (!ca || !caKey) {
        if (ca) X509_free(ca);
        if (caKey) EVP_PKEY_free(caKey);
        return fail("stored CA unreadable");
    }

    EVP_PKEY *pkey = EVP_RSA_gen(2048);
    X509 *cert = pkey ? makeCert(pkey, "mesh25-client", ca, caKey,
                                 false, "clientAuth", QByteArray()) : nullptr;
    PKCS12 *p12 = nullptr;
    if (cert) {
        STACK_OF(X509) *cas = sk_X509_new_null();
        sk_X509_push(cas, ca);
        p12 = PKCS12_create("atakatak", "mesh25-client", pkey, cert, cas,
                            NID_pbe_WithSHA1And3_Key_TripleDES_CBC,
                            NID_pbe_WithSHA1And3_Key_TripleDES_CBC,
                            PKCS12_DEFAULT_ITER, PKCS12_DEFAULT_ITER, 0);
        sk_X509_free(cas);
    }
    bool wrote = p12 && macP12(p12, "atakatak") && writeP12(p12, clientP12Path());
    if (p12) PKCS12_free(p12);
    if (cert) X509_free(cert);
    if (pkey) EVP_PKEY_free(pkey);
    X509_free(ca); EVP_PKEY_free(caKey);
    if (!wrote) return fail("client p12 build failed");

    return pushToExport(clientP12Path(), "mesh25-client.p12", err);
}

} // namespace TakIdentity
