#pragma once

#include <string>

struct wl_event_source;

namespace AppLock {
    class SocketServer {
      public:
        static SocketServer& instance();

        bool start();
        void stop();
        void pollOnce();
        std::string socketPath() const;

      private:
        SocketServer() = default;
        void handleClient(int clientFd);

        int              m_listenFd    = -1;
        wl_event_source* m_eventSource = nullptr;
        std::string      m_socketPath;
    };
}
