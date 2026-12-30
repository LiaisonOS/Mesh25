//
// Mesh25 — Keystore.h
// Author : Sylvain Deguire (VA2OPS)
// Purpose: operator identity + trusted peer public keys, with sign-by-callsign
//          and verify. Simple line-based text file (one entry per line), easy
//          for an operator to inspect/edit:
//
//          # Mesh25 keystore
//          VA2OPS <pubhex> <privhex>     # our identity (has a private key)
//          VA2GWM <pubhex>               # a trusted peer (public only)
//
// Keyed by BASE callsign (SSID stripped), uppercased — one identity per op.
//
#pragma once
#include <functional>
#include "Crypto.h"
#include <string>
#include <vector>
#include <map>
#include <cstdint>

namespace mesh25 {

class Keystore {
public:
    // Mirrors the states the GUI already understands.
    enum class Verification { NotSigned, KeyNotFound, Valid, Invalid };

    explicit Keystore(std::string path = "");

    void load();              // from path() (no-op if the file is absent)
    void save() const;        // to path()

    // Export the whole keystore (identity + learned peer keys) to a file, and
    // adopt a keystore file as our own (for cloning an identity to another
    // station of the same operator, e.g. VA2OPS-1 → VA2OPS-2). importFrom
    // REPLACES the in-memory store with the file's contents, then saves to path().
    bool saveToFile(const std::string &file) const;
    bool importFrom(const std::string &file);

    // Create + store our own identity (keypair with a private key) and save.
    KeyPair generateIdentity(const std::string &callsign);

    bool hasPrivateKey(const std::string &callsign) const;
    void addPublicKey(const std::string &callsign, const std::string &publicHex,
                      bool verified = false);                    // learn/trust a peer key
    void replacePublicKey(const std::string &callsign, const std::string &publicHex);  // accept a re-key
    std::vector<std::string> publicKeys(const std::string &callsign) const;

    bool hasKey(const std::string &callsign) const;             // any public key stored?
    bool keyMatches(const std::string &callsign, const std::string &publicHex) const;
    bool isVerified(const std::string &callsign) const;         // operator-confirmed key?
    void setVerified(const std::string &callsign, bool v = true);
    void removeKey(const std::string &callsign);                // forget a station's key
    std::string myPublicKey() const { return m_myPublic; }      // our own public key hex

    struct KeyInfo { std::string callsign, publicHex; bool verified; bool hasPrivate; };
    std::vector<KeyInfo> listKeys() const;                      // for a key-management view

    // Sign message as callsign. Throws std::runtime_error if we hold no private key.
    std::vector<uint8_t> sign(const std::string &callsign, const std::string &message) const;

    // Verify a signature attributed to callsign against every key we trust for it.
    Verification verify(const std::string &callsign, const std::string &message,
                        const std::vector<uint8_t> &signature) const;

    const std::string &path() const { return m_path; }

private:
    struct Entry { std::string publicHex; std::string privateHex; bool verified = false; };
    std::map<std::string, std::vector<Entry>> m_keys;                 // base callsign -> keys
    std::string m_path;
    std::string m_myPublic;                                           // our own public key hex

    static std::string normalize(const std::string &callsign);       // upper + strip SSID
    void loadFrom(const std::string &file);                          // parse a keystore file
    // Every change goes through here: the file is locked, read again (another
    // copy of Mesh25 may have written it), the change is applied, the file is
    // written whole and swapped in. Two running copies no longer undo each other.
    void change(const std::function<void()> &op);
};

} // namespace mesh25
