#include "Auth.hpp"

#include <sodium.h>

#include <iostream>
#include <string>
#include <termios.h>
#include <unistd.h>

namespace {
    std::string readPasswordPrompt(const std::string& prompt) {
        std::cout << prompt << std::flush;

        struct termios oldt {};
        struct termios newt {};
        const bool isTty = isatty(STDIN_FILENO);
        if (isTty) {
            tcgetattr(STDIN_FILENO, &oldt);
            newt = oldt;
            newt.c_lflag &= ~ECHO;
            tcsetattr(STDIN_FILENO, TCSANOW, &newt);
        }

        std::string line;
        std::getline(std::cin, line);

        if (isTty) {
            tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
            std::cout << "\n";
        }
        return line;
    }
}

int main(int argc, char* argv[]) {
    if (sodium_init() < 0) {
        std::cerr << "Failed to initialize libsodium\n";
        return 1;
    }

    bool fromStdin = false;
    std::string configPath = AppLock::Auth::defaultConfigPath();

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--stdin") {
            fromStdin = true;
        } else if (arg == "--config" && i + 1 < argc) {
            configPath = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: applock-setpass [--stdin] [--config <path>]\n"
                      << "Sets the Argon2id password hash in ~/.config/hypr/applock.conf\n";
            return 0;
        }
    }

    std::string pass1;
    if (fromStdin) {
        if (!std::getline(std::cin, pass1)) {
            std::cerr << "Failed to read password from stdin\n";
            return 1;
        }
    } else {
        pass1 = readPasswordPrompt("New applock password: ");
        std::string pass2 = readPasswordPrompt("Confirm password: ");
        const bool match = (pass1 == pass2);
        sodium_memzero(pass2.data(), pass2.size());
        if (!match) {
            sodium_memzero(pass1.data(), pass1.size());
            std::cerr << "Passwords do not match.\n";
            return 1;
        }
    }

    std::string err;
    const bool ok = AppLock::Auth::setPassword(pass1, err, configPath);
    sodium_memzero(pass1.data(), pass1.size());

    if (!ok) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    std::cout << "Password saved to " << configPath << "\n";
    return 0;
}
