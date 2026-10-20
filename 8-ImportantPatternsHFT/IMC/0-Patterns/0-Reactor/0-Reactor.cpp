#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>

#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>
#include <thread>
#include <atomic>
#include <stdexcept>
#include <memory>
#include <chrono>

// --- CORE INTERFACE ---
struct IEventHandler {
    virtual void handle_event(uint32_t events) = 0;
    virtual ~IEventHandler() = default;
};

// --- THE REACTOR ---
class EventLoop {
public:
    explicit EventLoop(int32_t max_events = 128)
        : max_events_(max_events), events_(max_events) {
        epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
        if (epoll_fd_ < 0) {
            throw std::runtime_error("Failed to create epoll instance");
        }
    }

    ~EventLoop() {
        if (epoll_fd_ >= 0) ::close(epoll_fd_);
    }

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    static bool set_non_blocking(int32_t fd) {
        int32_t flags = ::fcntl(fd, F_GETFL, 0);
        if (flags < 0) return false;
        return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) >= 0;
    }

    bool add_fd(int32_t fd, IEventHandler* handler) {
        if (fd < 0 || !handler) return false;

        epoll_event ev{};
        // CRITICAL FIX: Explicitly strictly using Edge-Triggered (EPOLLET)
        // EPOLLRDHUP handles clean peer disconnections
        ev.events = EPOLLIN | EPOLLET | EPOLLRDHUP | EPOLLERR;
        ev.data.ptr = handler;

        return ::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) >= 0;
    }

    bool remove_fd(int32_t fd) {
        return ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr) >= 0;
    }

    int32_t poll_and_dispatch(int32_t timeout_ms = 0) {
        int32_t nfds = ::epoll_wait(epoll_fd_, events_.data(), max_events_, timeout_ms);
        
        if (nfds < 0) {
            if (errno == EINTR) return 0; // Handled signal, not a real error
            return -1;
        }

        for (int32_t i = 0; i < nfds; ++i) {
            // O(1) instantaneous routing using the union pointer
            auto* handler = static_cast<IEventHandler*>(events_[i].data.ptr);
            if (handler) {
                handler->handle_event(events_[i].events);
            }
        }
        return nfds;
    }

    void run() {
        running_.store(true, std::memory_order_release);
        while (running_.load(std::memory_order_acquire)) {
            poll_and_dispatch(-1); // Block until an event occurs
        }
    }

    void stop() {
        running_.store(false, std::memory_order_release);
        
        // Wake up epoll_wait by writing to a dummy pipe/eventfd if it's stuck waiting.
        // For simplicity in this script, we'll let the threads join naturally if traffic is active.
    }

private:
    int32_t epoll_fd_{-1};
    int32_t max_events_;
    std::vector<epoll_event> events_;
    std::atomic<bool> running_{false};
};


// --- STRESS TEST SETUP ---

// The Handler that aggressively drains Edge-Triggered sockets
class SocketReader : public IEventHandler {
public:
    int32_t fd_;
    std::atomic<int64_t>& global_byte_counter_;

    SocketReader(int32_t fd, std::atomic<int64_t>& byte_counter) 
        : fd_(fd), global_byte_counter_(byte_counter) {}

    void handle_event(uint32_t events) override {
        // Handle socket errors or disconnections
        if (events & (EPOLLERR | EPOLLRDHUP | EPOLLHUP)) {
            return; 
        }
        
        // Because we are using EPOLLET (Edge-Triggered), we MUST read in a while(true) loop 
        // until we hit EAGAIN. If we don't, we will leave bytes in the kernel buffer and 
        // epoll will NEVER wake us up again.
        if (events & EPOLLIN) {
            char buffer[4096]; // Larger buffer for efficiency
            while (true) {
                int32_t n = ::read(fd_, buffer, sizeof(buffer));
                
                if (n > 0) {
                    // Successfully read 'n' bytes
                    global_byte_counter_.fetch_add(n, std::memory_order_relaxed);
                } 
                else if (n == -1) {
                    // EAGAIN or EWOULDBLOCK means the kernel buffer is completely empty.
                    // We are safe to break and let epoll_wait sleep again.
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else {
                        // A real socket error occurred
                        break;
                    }
                } 
                else {
                    // n == 0 means the peer closed the connection cleanly
                    break;
                }
            }
        }
    }
};

int main() {
    constexpr int NUM_PRODUCERS = 4;
    constexpr int MSGS_PER_PRODUCER = 50000;
    constexpr int BYTES_PER_MSG = 10;
    const int64_t TARGET_BYTES = (int64_t)NUM_PRODUCERS * MSGS_PER_PRODUCER * BYTES_PER_MSG;

    EventLoop loop(128);
    std::atomic<int64_t> total_received_bytes{0};

    std::vector<int32_t> write_fds;
    std::vector<std::unique_ptr<SocketReader>> readers;

    std::cout << "[Main] Setting up " << NUM_PRODUCERS << " producer sockets..." << std::endl;

    // 1. Setup multiple non-blocking sockets
    for (int i = 0; i < NUM_PRODUCERS; ++i) {
        int32_t sv[2];
        assert(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
        
        int32_t read_fd = sv[0];
        int32_t write_fd = sv[1];
        
        assert(EventLoop::set_non_blocking(read_fd));
        assert(EventLoop::set_non_blocking(write_fd));
        
        readers.push_back(std::make_unique<SocketReader>(read_fd, total_received_bytes));
        assert(loop.add_fd(read_fd, readers.back().get()));
        
        write_fds.push_back(write_fd);
    }

    // 2. Start Reactor in a background thread
    std::thread reactor_thread([&]() {
        std::cout << "[Reactor] Thread started. Waiting for events..." << std::endl;
        loop.run();
        std::cout << "[Reactor] Thread stopped." << std::endl;
    });

    // 3. Start Producers to blast data concurrently
    std::cout << "[Main] Starting producers. Target bytes: " << TARGET_BYTES << std::endl;
    std::vector<std::thread> producers;
    for (int i = 0; i < NUM_PRODUCERS; ++i) {
        producers.emplace_back([fd = write_fds[i], id = i]() {
            const char* payload = "1234567890"; // exactly 10 bytes
            
            for (int m = 0; m < MSGS_PER_PRODUCER; ++m) {
                int32_t written = ::write(fd, payload, BYTES_PER_MSG);
                
                // If write buffer gets full, spin-wait a bit to let the reactor catch up
                while (written == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    std::this_thread::yield();
                    written = ::write(fd, payload, BYTES_PER_MSG);
                }
            }
        });
    }

    // 4. Wait for producers to finish pushing to the kernel
    for (auto& t : producers) t.join();
    std::cout << "[Main] All producers finished writing to sockets." << std::endl;

    // 5. Spin until the Reactor processes every single byte
    while (total_received_bytes.load(std::memory_order_relaxed) < TARGET_BYTES) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::cout << "[Main] Successfully processed all " << total_received_bytes.load() << " bytes!" << std::endl;

    // 6. Cleanup
    loop.stop();

    // Force epoll_wait to wake up by closing the write ends of the sockets, 
    // which triggers an EPOLLRDHUP on the read ends.
    for (auto fd : write_fds) {
        ::close(fd);
    }
    
    reactor_thread.join();
    
    for (auto& reader : readers) {
        ::close(reader->fd_);
    }

    std::cout << "[Main] Clean shutdown complete." << std::endl;
    return 0;
}