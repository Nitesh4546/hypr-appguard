#pragma once

#include <chrono>
#include <string>

namespace AppLock {
    class Auth {
      public:
        static std::string defaultConfigPath();
        static bool        hasPasswordConfigured(const std::string& path = defaultConfigPath());
        static bool        setPassword(const std::string& password, std::string& err, const std::string& path = defaultConfigPath());
        static bool        verifyPassword(const std::string& password, std::string& err, const std::string& path = defaultConfigPath());

        // Rate limiting state
        static int         failedAttempts();
        static int         remainingLockoutSeconds();
        static void        resetRateLimit();

      private:
        static inline int m_failedAttempts = 0;
        static inline std::chrono::steady_clock::time_point m_lockedUntil{};
    };
}
