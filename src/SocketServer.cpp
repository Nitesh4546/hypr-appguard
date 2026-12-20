#include "SocketServer.hpp"
#include "LockManager.hpp"

#include <hyprland/src/Compositor.hpp>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sodium.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>

namespace AppLock {

    namespace {
        std::string computeSocketPath() {
            const char* xdg = std::getenv("XDG_RUNTIME_DIR");
            const char* his = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
            if (xdg && xdg[0] != '\0' && his && his[0] != '\0')
                return std::string(xdg) + "/hypr/" + his + "/.applock.sock";
            if (xdg && xdg[0] != '\0')
                return std::string(xdg) + "/hypr-applock.sock";
            return "/tmp/hypr-applock-" + std::to_string(getuid()) + ".sock";
        }
    }

    SocketServer& SocketServer::instance() {
        static SocketServer inst;
        return inst;
    }

    std::string SocketServer::socketPath() const {
        return m_socketPath;
    }

    bool SocketServer::start() {
        if (m_listenFd >= 0)
            return true;

        m_socketPath = computeSocketPath();
        unlink(m_socketPath.c_str());

        m_listenFd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (m_listenFd < 0)
            return false;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (m_socketPath.size() >= sizeof(addr.sun_path)) {
            close(m_listenFd);
            m_listenFd = -1;
            return false;
        }
        std::strncpy(addr.sun_path, m_socketPath.c_str(), sizeof(addr.sun_path) - 1);

        if (bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            close(m_listenFd);
            m_listenFd = -1;
            return false;
        }

        chmod(m_socketPath.c_str(), 0600);

        if (listen(m_listenFd, 8) < 0) {
            close(m_listenFd);
            m_listenFd = -1;
            unlink(m_socketPath.c_str());
            return false;
        }

        if (g_pCompositor && g_pCompositor->m_wlEventLoop) {
            m_eventSource = wl_event_loop_add_fd(
                g_pCompositor->m_wlEventLoop,
                m_listenFd,
                WL_EVENT_READABLE,
                [](int, uint32_t, void* data) -> int {
                    static_cast<SocketServer*>(data)->pollOnce();
                    return 0;
                },
                this);
        }

        return true;
    }

    void SocketServer::stop() {
        if (m_eventSource) {
            wl_event_source_remove(m_eventSource);
            m_eventSource = nullptr;
        }
        if (m_listenFd >= 0) {
            close(m_listenFd);
            m_listenFd = -1;
        }
        if (!m_socketPath.empty()) {
            unlink(m_socketPath.c_str());
            m_socketPath.clear();
        }
    }

    void SocketServer::pollOnce() {
        if (m_listenFd < 0)
            return;

        pollfd pfd{};
        pfd.fd     = m_listenFd;
        pfd.events = POLLIN;
        if (poll(&pfd, 1, 0) <= 0 || !(pfd.revents & POLLIN))
            return;

        while (true) {
            int clientFd = accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
            if (clientFd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    break;
                break;
            }
            handleClient(clientFd);
            close(clientFd);
        }
    }

    void SocketServer::handleClient(int clientFd) {
        // Set a short read timeout so a stalled client cannot block the compositor
        timeval tv{};
        tv.tv_sec  = 0;
        tv.tv_usec = 200000;
        setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        std::string line;
        char buf[1024];
        while (line.size() < 4096) {
            const ssize_t n = recv(clientFd, buf, sizeof(buf), 0);
            if (n <= 0)
                break;
            line.append(buf, static_cast<size_t>(n));
            if (line.find('\n') != std::string::npos)
                break;
        }

        const auto nl = line.find('\n');
        if (nl != std::string::npos)
            line.resize(nl);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();

        std::string response;
        if (line == "CANCEL") {
            LockManager::instance().cancelUnlockPrompt();
            response = "OK\n";
        } else if (line.starts_with("UNLOCK ")) {
            std::string password = line.substr(7);
            std::string err;
            if (LockManager::instance().verifyAndUnlock(password, err)) {
                response = "OK\n";
            } else {
                response = "ERR " + err + "\n";
            }
            sodium_memzero(password.data(), password.size());
        } else {
            response = "ERR Unknown command\n";
        }

        sodium_memzero(line.data(), line.size());
        (void)send(clientFd, response.data(), response.size(), MSG_NOSIGNAL);
    }

}
