//
// Mesh25 — Keystore.cpp
//
#include <functional>
#include <cstdio>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include "Keystore.h"
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace mesh25 {

Keystore::Keystore(std::string path) : m_path(std::move(path))
{
    if (!m_path.empty()) load();
}

std::string Keystore::normalize(const std::string &callsign)
{
    std::string s = callsign;
    const auto dash = s.find('-');
    if (dash != std::string::npos) s = s.substr(0, dash);   // strip SSID
    for (char &c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}

void Keystore::load()
{
    loadFrom(m_path);
}

void Keystore::loadFrom(const std::string &file)
{
    m_keys.clear();
    m_myPublic.clear();
    std::ifstream f(file);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos) line = line.substr(0, hash);
        std::istringstream is(line);
        // Format: CALLSIGN PUBHEX [PRIVHEX|-] [TRUST(V|S)]
        std::string call, pub, priv, trust;
        if (!(is >> call >> pub)) continue;
        is >> priv; is >> trust;
        Entry e;
        e.publicHex  = pub;
        e.privateHex = (priv == "-" ? "" : priv);
        // Our own key (has a private) is verified; else per the trust token,
        // defaulting to "seen" (back-compat with 2-field peer lines).
        e.verified = !e.privateHex.empty() || trust == "V";
        m_keys[normalize(call)].push_back(e);
        if (!e.privateHex.empty()) m_myPublic = e.publicHex;
    }
}

void Keystore::save() const
{
    if (!saveToFile(m_path))
        throw std::runtime_error("Keystore: cannot write " + m_path);
}

bool Keystore::saveToFile(const std::string &file) const
{
    // Written beside, then swapped in: never a half-written key file.
    const std::string tmp = file + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << "# Mesh25 keystore — CALLSIGN PUBHEX PRIVHEX|- TRUST(V|S)\n";
        for (const auto &kv : m_keys)
            for (const Entry &e : kv.second)
                f << kv.first << ' ' << e.publicHex << ' '
                  << (e.privateHex.empty() ? "-" : e.privateHex) << ' '
                  << (e.verified ? 'V' : 'S') << '\n';
        f.flush();
        if (!f) { std::remove(tmp.c_str()); return false; }
    }
    if (std::rename(tmp.c_str(), file.c_str()) != 0) { std::remove(tmp.c_str()); return false; }
    return true;
}

void Keystore::change(const std::function<void()> &op)
{
    if (m_path.empty()) { op(); return; }
    const int fd = ::open((m_path + ".lock").c_str(), O_CREAT | O_RDWR, 0600);
    if (fd >= 0) ::flock(fd, LOCK_EX);
    // What is on disk NOW is the truth (every change is saved at once, so this
    // copy's memory only lacks what another copy wrote since).
    { std::ifstream probe(m_path); if (probe) loadFrom(m_path); }
    try {
        op();
        save();
    } catch (...) {
        if (fd >= 0) { ::flock(fd, LOCK_UN); ::close(fd); }
        throw;
    }
    if (fd >= 0) { ::flock(fd, LOCK_UN); ::close(fd); }
}

bool Keystore::importFrom(const std::string &file)
{
    std::ifstream probe(file);
    if (!probe) return false;                 // can't read the source
    if (m_path.empty()) { loadFrom(file); return true; }
    const int fd = ::open((m_path + ".lock").c_str(), O_CREAT | O_RDWR, 0600);
    if (fd >= 0) ::flock(fd, LOCK_EX);
    loadFrom(file);                           // adopt its contents (identity + peers)
    const bool ok = saveToFile(m_path);       // persist to our own location
    if (fd >= 0) { ::flock(fd, LOCK_UN); ::close(fd); }
    if (!ok) throw std::runtime_error("Keystore: cannot write " + m_path);
    return true;
}

KeyPair Keystore::generateIdentity(const std::string &callsign)
{
    KeyPair kp;
    change([&]() {
        // Another copy of Mesh25, started at the same moment, may just have
        // made the identity: it is taken, never a second one for one callsign.
        for (const Entry &e : m_keys[normalize(callsign)])
            if (!e.privateHex.empty()) { kp.publicHex = e.publicHex; kp.privateHex = e.privateHex; m_myPublic = e.publicHex; return; }
        kp = generateKeyPair();
        m_keys[normalize(callsign)].push_back({ kp.publicHex, kp.privateHex, true });  // ours = verified
        m_myPublic = kp.publicHex;
    });
    return kp;
}

bool Keystore::hasPrivateKey(const std::string &callsign) const
{
    auto it = m_keys.find(normalize(callsign));
    if (it == m_keys.end()) return false;
    for (const Entry &e : it->second) if (!e.privateHex.empty()) return true;
    return false;
}

void Keystore::addPublicKey(const std::string &callsign, const std::string &publicHex, bool verified)
{
    {   // nothing to write when it is known already (the common case, at every frame)
        const auto it = m_keys.find(normalize(callsign));
        if (it != m_keys.end())
            for (const Entry &e : it->second)
                if (e.publicHex == publicHex && (e.verified || !verified)) return;
    }
    change([&]() {
        auto &v = m_keys[normalize(callsign)];
        for (Entry &e : v) if (e.publicHex == publicHex) {   // already known
            if (verified) e.verified = true;
            return;
        }
        v.push_back({ publicHex, "", verified });
    });
}

void Keystore::replacePublicKey(const std::string &callsign, const std::string &publicHex)
{
    change([&]() {
        auto &v = m_keys[normalize(callsign)];
        // Drop peer (no-private) keys, keep our own identity if this is us, add the new.
        std::vector<Entry> kept;
        for (const Entry &e : v) if (!e.privateHex.empty()) kept.push_back(e);
        kept.push_back({ publicHex, "", false });   // accepted re-key starts as 'seen'
        v = kept;
    });
}

bool Keystore::hasKey(const std::string &callsign) const
{
    auto it = m_keys.find(normalize(callsign));
    return it != m_keys.end() && !it->second.empty();
}

bool Keystore::keyMatches(const std::string &callsign, const std::string &publicHex) const
{
    auto it = m_keys.find(normalize(callsign));
    if (it == m_keys.end()) return false;
    for (const Entry &e : it->second) if (e.publicHex == publicHex) return true;
    return false;
}

bool Keystore::isVerified(const std::string &callsign) const
{
    auto it = m_keys.find(normalize(callsign));
    if (it == m_keys.end()) return false;
    for (const Entry &e : it->second) if (e.verified) return true;
    return false;
}

void Keystore::setVerified(const std::string &callsign, bool v)
{
    change([&]() {
        auto it = m_keys.find(normalize(callsign));
        if (it == m_keys.end()) return;
        for (Entry &e : it->second) e.verified = v;
    });
}

void Keystore::removeKey(const std::string &callsign)
{
    change([&]() { m_keys.erase(normalize(callsign)); });
}

std::vector<Keystore::KeyInfo> Keystore::listKeys() const
{
    std::vector<KeyInfo> out;
    for (const auto &kv : m_keys)
        for (const Entry &e : kv.second)
            out.push_back({ kv.first, e.publicHex, e.verified, !e.privateHex.empty() });
    return out;
}

std::vector<std::string> Keystore::publicKeys(const std::string &callsign) const
{
    std::vector<std::string> out;
    auto it = m_keys.find(normalize(callsign));
    if (it != m_keys.end())
        for (const Entry &e : it->second) out.push_back(e.publicHex);
    return out;
}

std::vector<uint8_t> Keystore::sign(const std::string &callsign, const std::string &message) const
{
    auto it = m_keys.find(normalize(callsign));
    if (it != m_keys.end())
        for (const Entry &e : it->second)
            if (!e.privateHex.empty())
                return mesh25::sign(message, e.privateHex);
    throw std::runtime_error("Keystore: no private key for " + callsign);
}

Keystore::Verification Keystore::verify(const std::string &callsign, const std::string &message,
                                        const std::vector<uint8_t> &signature) const
{
    if (signature.empty()) return Verification::NotSigned;
    auto it = m_keys.find(normalize(callsign));
    if (it == m_keys.end() || it->second.empty()) return Verification::KeyNotFound;
    for (const Entry &e : it->second)
        if (mesh25::verify(message, signature, e.publicHex))
            return Verification::Valid;
    return Verification::Invalid;
}

} // namespace mesh25
