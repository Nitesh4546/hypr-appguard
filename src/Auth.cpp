#include "Auth.hpp"

#include <sodium.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/stat.h>

namespace fs = std::filesystem;

namespace AppLock {

    namespace {
        bool ensureSodiumInit() {
            static const bool ok = (sodium_init() >= 0);
            return ok;
        }

        std::string trim(const std::string& s) {
            size_t start = 0;
            while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
                ++start;
            size_t end = s.size();
            while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
                --end;
            return s.substr(start, end - start);
        }

        bool readStoredHash(const std::string& path, std::string& hashOut, std::string& err) {
            std::ifstream in(path);
            if (!in.is_open()) {
                err = "Password not configured (" + path + " not found). Run applock-setpass first.";
                return false;
            }

            std::string line;
            while (std::getline(in, line)) {
                const std::string t = trim(line);
                if (t.empty() || t[0] == '#')
                    continue;
                const auto eq = t.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string key = trim(t.substr(0, eq));
                const std::string val = trim(t.substr(eq + 1));
                if (key == "password_hash" && !val.empty()) {
                    hashOut = val;
                    return true;
                }
            }

            err = "No password_hash found in " + path + ". Run applock-setpass.";
            return false;
        }
    }

    std::string Auth::defaultConfigPath() {
        const char* xdg = std::getenv("XDG_CONFIG_HOME");
        if (xdg && xdg[0] != '\0')
            return std::string(xdg) + "/hypr/applock.conf";
        const char* home = std::getenv("HOME");
        if (home && home[0] != '\0')
            return std::string(home) + "/.config/hypr/applock.conf";
        return "/tmp/applock.conf";
    }

    bool Auth::hasPasswordConfigured(const std::string& path) {
        std::string hash, err;
        return readStoredHash(path, hash, err);
    }

    bool Auth::setPassword(const std::string& password, std::string& err, const std::string& path) {
        if (!ensureSodiumInit()) {
            err = "Failed to initialize libsodium";
            return false;
        }
        if (password.empty()) {
            err = "Password cannot be empty";
            return false;
        }

        char hash[crypto_pwhash_STRBYTES];
        if (crypto_pwhash_str(hash,
                              password.data(),
                              password.size(),
                              crypto_pwhash_OPSLIMIT_INTERACTIVE,
                              crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) {
            err = "Out of memory while hashing password";
            return false;
        }

        std::error_code ec;
        const fs::path p(path);
        if (p.has_parent_path())
            fs::create_directories(p.parent_path(), ec);

        std::ofstream out(path, std::ios::trunc);
        if (!out.is_open()) {
            sodium_memzero(hash, sizeof(hash));
            err = "Failed to write " + path + ": " + std::strerror(errno);
            return false;
        }

        out << "# hypr-app-lock password configuration (Argon2id)\n";
        out << "password_hash = " << hash << "\n";
        out.close();

        sodium_memzero(hash, sizeof(hash));
        chmod(path.c_str(), 0600);
        return true;
    }

    int Auth::failedAttempts() {
        return m_failedAttempts;
    }

    int Auth::remainingLockoutSeconds() {
        const auto now = std::chrono::steady_clock::now();
        if (now >= m_lockedUntil)
            return 0;
        return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(m_lockedUntil - now).count()) + 1;
    }

    void Auth::resetRateLimit() {
        m_failedAttempts = 0;
        m_lockedUntil    = {};
    }

    bool Auth::verifyPassword(const std::string& password, std::string& err, const std::string& path) {
        if (!ensureSodiumInit()) {
            err = "Failed to initialize libsodium";
            return false;
        }

        const int rem = remainingLockoutSeconds();
        if (rem > 0) {
            err = "Too many failed attempts. Wait " + std::to_string(rem) + "s.";
            return false;
        }

        std::string storedHash;
        if (!readStoredHash(path, storedHash, err))
            return false;

        if (crypto_pwhash_str_verify(storedHash.c_str(), password.data(), password.size()) == 0) {
            resetRateLimit();
            return true;
        }

        ++m_failedAttempts;
        if (m_failedAttempts >= 3) {
            const int exponent = std::min(m_failedAttempts - 3, 4);
            const int delaySec = 5 * (1 << exponent); // 5s, 10s, 20s, 40s, 80s
            m_lockedUntil      = std::chrono::steady_clock::now() + std::chrono::seconds(delaySec);
            err = "Incorrect password. Locked out for " + std::to_string(delaySec) + "s.";
        } else {
            err = "Incorrect password (" + std::to_string(m_failedAttempts) + "/3).";
        }
        return false;
    }

}
