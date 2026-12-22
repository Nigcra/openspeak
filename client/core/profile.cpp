#include "core/profile.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

namespace openspeak {
namespace {

using json = nlohmann::json;
using Bytes = std::vector<std::uint8_t>;

/// Slow on purpose, so that guessing the password of an exported profile takes long.
constexpr int kIterations = 600'000;
constexpr int kTagSize = 16;

struct PkeyFree {
    void operator()(EVP_PKEY* key) const { EVP_PKEY_free(key); }
};
struct MdCtxFree {
    void operator()(EVP_MD_CTX* ctx) const { EVP_MD_CTX_free(ctx); }
};
struct CipherCtxFree {
    void operator()(EVP_CIPHER_CTX* ctx) const { EVP_CIPHER_CTX_free(ctx); }
};
struct MacFree {
    void operator()(EVP_MAC* mac) const { EVP_MAC_free(mac); }
};
struct MacCtxFree {
    void operator()(EVP_MAC_CTX* ctx) const { EVP_MAC_CTX_free(ctx); }
};

void check(bool ok, const char* what) {
    if (!ok)
        throw std::runtime_error{std::string{"cryptography failed: "} + what};
}

Bytes random(std::size_t size) {
    Bytes bytes(size);
    check(RAND_bytes(bytes.data(), static_cast<int>(size)) == 1, "random numbers");
    return bytes;
}

Bytes hmacSha256(const std::array<std::uint8_t, 32>& key, const std::string& message) {
    const std::unique_ptr<EVP_MAC, MacFree> mac{EVP_MAC_fetch(nullptr, "HMAC", nullptr)};
    check(mac != nullptr, "HMAC");
    const std::unique_ptr<EVP_MAC_CTX, MacCtxFree> ctx{EVP_MAC_CTX_new(mac.get())};
    char digest[] = "SHA256";
    const OSSL_PARAM params[] = {OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest, 0),
                                 OSSL_PARAM_construct_end()};
    check(ctx && EVP_MAC_init(ctx.get(), key.data(), key.size(), params) == 1, "HMAC");
    check(EVP_MAC_update(ctx.get(), reinterpret_cast<const unsigned char*>(message.data()), message.size()) == 1,
          "HMAC");
    Bytes out(32);
    std::size_t size = 0;
    check(EVP_MAC_final(ctx.get(), out.data(), &size, out.size()) == 1 && size == 32, "HMAC");
    return out;
}

Bytes sha256(const Bytes& data) {
    Bytes out(32);
    unsigned int size = 0;
    check(EVP_Digest(data.data(), data.size(), out.data(), &size, EVP_sha256(), nullptr) == 1, "SHA-256");
    return out;
}

std::string fingerprintOf(const Bytes& publicKey) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const auto hash = sha256(publicKey);
    std::string text;
    for (int i = 0; i < 8; ++i) {
        if (i > 0 && i % 2 == 0)
            text += '-';
        text += kHex[hash[i] >> 4];
        text += kHex[hash[i] & 0xF];
    }
    return text;
}

Bytes passwordKey(const std::string& password, const Bytes& salt, int iterations) {
    Bytes key(32);
    check(PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()), salt.data(),
                            static_cast<int>(salt.size()), iterations, EVP_sha256(), static_cast<int>(key.size()),
                            key.data()) == 1,
          "PBKDF2");
    return key;
}

std::string base64(const Bytes& data) { return toBase64(data.data(), data.size()); }

Bytes bytesOf(const std::string& text) {
    const auto decoded = fromBase64(text);
    if (!decoded)
        throw std::invalid_argument{"not Base64"};
    return {decoded->begin(), decoded->end()};
}

}  // namespace

Profile Profile::create(std::string name) {
    Profile profile;
    const auto secret = random(profile.secret.size());
    std::copy(secret.begin(), secret.end(), profile.secret.begin());
    profile.name = std::move(name);
    return profile;
}

ProfileLogin signLogin(const Profile& profile, const std::string& nonce, const std::string& serverId,
                       const std::optional<SeenServer>& seen) {
    // The same derivation everywhere: this is what keeps the key for a server the same.
    const auto seed = hmacSha256(profile.secret, "openspeak identity v1\n" + serverId);
    const std::unique_ptr<EVP_PKEY, PkeyFree> key{
        EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, seed.data(), seed.size())};
    check(key != nullptr, "Ed25519 key");
    Bytes publicKey(32);
    std::size_t size = publicKey.size();
    check(EVP_PKEY_get_raw_public_key(key.get(), publicKey.data(), &size) == 1 && size == 32, "public key");

    const auto message =
        seen ? "openspeak login v2\n" + nonce + "\n" + serverId + "\n" + seen->key + "\n" + seen->host
             : "openspeak login v1\n" + nonce + "\n" + serverId;
    const std::unique_ptr<EVP_MD_CTX, MdCtxFree> ctx{EVP_MD_CTX_new()};
    check(ctx && EVP_DigestSignInit(ctx.get(), nullptr, nullptr, nullptr, key.get()) == 1, "signing");
    Bytes signature(64);
    std::size_t signatureSize = signature.size();
    check(EVP_DigestSign(ctx.get(), signature.data(), &signatureSize,
                         reinterpret_cast<const unsigned char*>(message.data()), message.size()) == 1 &&
              signatureSize == 64,
          "signing");
    return {base64(publicKey), base64(signature), fingerprintOf(publicKey)};
}

std::string exportProfile(const Profile& profile, const std::string& password) {
    const json inner{{"secret", toBase64(profile.secret.data(), profile.secret.size())}, {"name", profile.name}};
    const auto plain = inner.dump();
    const auto salt = random(16);
    const auto iv = random(12);
    const auto key = passwordKey(password, salt, kIterations);

    const std::unique_ptr<EVP_CIPHER_CTX, CipherCtxFree> ctx{EVP_CIPHER_CTX_new()};
    check(ctx && EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.data(), iv.data()) == 1,
          "encryption");
    Bytes sealed(plain.size() + kTagSize);
    int written = 0;
    check(EVP_EncryptUpdate(ctx.get(), sealed.data(), &written, reinterpret_cast<const unsigned char*>(plain.data()),
                            static_cast<int>(plain.size())) == 1,
          "encryption");
    int last = 0;
    check(EVP_EncryptFinal_ex(ctx.get(), sealed.data() + written, &last) == 1, "encryption");
    check(EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTagSize, sealed.data() + written + last) == 1,
          "encryption");
    sealed.resize(static_cast<std::size_t>(written + last + kTagSize));
    return json{{"openspeak_profile", 1}, {"iterations", kIterations}, {"salt", base64(salt)},
                {"iv", base64(iv)},       {"sealed", base64(sealed)}}
        .dump(2);
}

std::optional<Profile> importProfile(const std::string& text, const std::string& password) {
    try {
        const auto outer = json::parse(text);
        if (outer.at("openspeak_profile") != 1)
            return std::nullopt;
        const int iterations = outer.at("iterations");
        if (iterations < 1 || iterations > 10'000'000)
            return std::nullopt;
        const auto salt = bytesOf(outer.at("salt"));
        const auto iv = bytesOf(outer.at("iv"));
        auto sealed = bytesOf(outer.at("sealed"));
        if (iv.size() != 12 || sealed.size() < kTagSize)
            return std::nullopt;
        const auto key = passwordKey(password, salt, iterations);

        const std::unique_ptr<EVP_CIPHER_CTX, CipherCtxFree> ctx{EVP_CIPHER_CTX_new()};
        check(ctx && EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.data(), iv.data()) == 1,
              "decryption");
        const auto size = static_cast<int>(sealed.size() - kTagSize);
        std::string plain(static_cast<std::size_t>(size), '\0');
        int written = 0;
        check(EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()), &written, sealed.data(),
                                size) == 1,
              "decryption");
        check(EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTagSize, sealed.data() + size) == 1,
              "decryption");
        int last = 0;
        // Fails with a wrong password, as the tag does not match then.
        if (EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(plain.data()) + written, &last) != 1)
            return std::nullopt;

        const auto inner = json::parse(plain);
        const auto secret = bytesOf(inner.at("secret"));
        if (secret.size() != 32)
            return std::nullopt;
        Profile profile;
        std::copy(secret.begin(), secret.end(), profile.secret.begin());
        profile.name = inner.at("name");
        return profile;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string toBase64(const std::uint8_t* data, std::size_t size) {
    std::string text(4 * ((size + 2) / 3), '\0');
    const int written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(text.data()), data, static_cast<int>(size));
    text.resize(static_cast<std::size_t>(written));
    return text;
}

std::optional<std::string> fromBase64(const std::string& text) {
    if (text.size() % 4 != 0)
        return std::nullopt;
    std::string bytes(3 * text.size() / 4, '\0');
    const int written = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
                                        reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()));
    if (written < 0)
        return std::nullopt;
    // EVP_DecodeBlock counts the padding as zero bytes.
    std::size_t padding = 0;
    if (!text.empty() && text.back() == '=')
        padding = text.size() >= 2 && text[text.size() - 2] == '=' ? 2 : 1;
    bytes.resize(static_cast<std::size_t>(written) - padding);
    return bytes;
}

}  // namespace openspeak
