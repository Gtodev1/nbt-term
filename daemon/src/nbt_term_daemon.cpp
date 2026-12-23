// SPDX-License-Identifier: MPL-2.0

#include "nbt/app/accessory.hpp"
#include "nbt/accessory_wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <deque>
#include <vector>

namespace {

const uint8_t TLV_DATA = 0x01;
const uint8_t TLV_RESIZE = 0x02;
const uint8_t TLV_PING = 0x03;
const uint8_t TLV_PONG = 0x04;
const size_t TLV_HEADER_SIZE = 5;
const size_t PYTHON_MAX_FRAME = 65536;

volatile sig_atomic_t g_stop = 0;

void handle_signal(int) {
    g_stop = 1;
}

template <typename T>
class ByteQueue {
public:
    ByteQueue() : closed_(false) {
        pthread_mutex_init(&mutex_, NULL);
        pthread_cond_init(&cond_, NULL);
    }

    ~ByteQueue() {
        pthread_cond_destroy(&cond_);
        pthread_mutex_destroy(&mutex_);
    }

    void push(const T& value) {
        pthread_mutex_lock(&mutex_);
        if (!closed_) {
            queue_.push_back(value);
            pthread_cond_signal(&cond_);
        }
        pthread_mutex_unlock(&mutex_);
    }

    bool pop(T& value) {
        pthread_mutex_lock(&mutex_);
        while (queue_.empty() && !closed_) {
            pthread_cond_wait(&cond_, &mutex_);
        }
        if (queue_.empty()) {
            pthread_mutex_unlock(&mutex_);
            return false;
        }
        value = queue_.front();
        queue_.pop_front();
        pthread_mutex_unlock(&mutex_);
        return true;
    }

    void close() {
        pthread_mutex_lock(&mutex_);
        closed_ = true;
        queue_.clear();
        pthread_cond_broadcast(&cond_);
        pthread_mutex_unlock(&mutex_);
    }

private:
    pthread_mutex_t mutex_;
    pthread_cond_t cond_;
    std::deque<T> queue_;
    bool closed_;
};

struct Session {
    pthread_mutex_t mutex;
    bool active;
    ByteQueue<std::vector<uint8_t> > rx;
    ByteQueue<std::vector<uint8_t> > tx;
};

Session* g_session = NULL;

void mark_inactive(Session* session) {
    if (session == NULL) {
        return;
    }
    pthread_mutex_lock(&session->mutex);
    session->active = false;
    pthread_mutex_unlock(&session->mutex);
    session->rx.close();
    session->tx.close();
}

bool session_active(Session* session) {
    if (session == NULL) {
        return false;
    }
    pthread_mutex_lock(&session->mutex);
    bool active = session->active;
    pthread_mutex_unlock(&session->mutex);
    return active;
}

bool on_accessory_receive(int /*link*/, const uint8_t* data, size_t size, void* user) {
    Session* session = static_cast<Session*>(user);
    if (data == NULL) {
        mark_inactive(session);
        return false;
    }
    if (size > 0) {
        session->rx.push(std::vector<uint8_t>(data, data + size));
    }
    return true;
}

bool queue_tlv(Session* session, uint8_t type, const uint8_t* payload, size_t length) {
    if (length > PYTHON_MAX_FRAME) {
        return false;
    }
    std::vector<uint8_t> frame;
    frame.resize(TLV_HEADER_SIZE + length);
    frame[0] = type;
    frame[1] = static_cast<uint8_t>((length >> 24) & 0xff);
    frame[2] = static_cast<uint8_t>((length >> 16) & 0xff);
    frame[3] = static_cast<uint8_t>((length >> 8) & 0xff);
    frame[4] = static_cast<uint8_t>(length & 0xff);
    if (length > 0) {
        memcpy(&frame[TLV_HEADER_SIZE], payload, length);
    }
    session->tx.push(frame);
    return true;
}

pid_t spawn_shell(int& pty_master) {
    int master = -1;
    int slave = -1;
    pid_t pid = openpty(&master, &slave, NULL, NULL, NULL);
    if (pid == -1) {
        fprintf(stderr, "nbt-term: openpty failed: errno=%d\n", errno);
        pty_master = -1;
        return -1;
    }

    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "nbt-term: fork failed: errno=%d\n", errno);
        close(master);
        close(slave);
        pty_master = -1;
        return -1;
    }

    if (pid == 0) {
        close(master);
        setsid();
        ioctl(slave, TIOCSCTTY, 0);
        dup2(slave, STDIN_FILENO);
        dup2(slave, STDOUT_FILENO);
        dup2(slave, STDERR_FILENO);
        if (slave > STDERR_FILENO) {
            close(slave);
        }
        setenv("TERM", "xterm-256color", 1);
        execl("/bin/sh", "sh", "-i", static_cast<char*>(NULL));
        _exit(127);
    }

    close(slave);
    pty_master = master;
    return pid;
}

void* rx_tlv_dispatcher_thread(void* arg) {
    struct DispatcherArg {
        Session* session;
        int master;
    };
    DispatcherArg* dispatcher = static_cast<DispatcherArg*>(arg);
    Session* session = dispatcher->session;
    int pty_master = dispatcher->master;
    std::vector<uint8_t> stream;
    std::vector<uint8_t> chunk;

    while (session_active(session) && session->rx.pop(chunk)) {
        stream.insert(stream.end(), chunk.begin(), chunk.end());
        while (stream.size() >= TLV_HEADER_SIZE) {
            size_t length = (static_cast<size_t>(stream[1]) << 24)
                | (static_cast<size_t>(stream[2]) << 16)
                | (static_cast<size_t>(stream[3]) << 8)
                | static_cast<size_t>(stream[4]);
            if (length > (NBT_ACCESSORY_BODY_MAX - TLV_HEADER_SIZE)) {
                fprintf(stderr, "nbt-term: reject oversized TLV frame: %zu bytes\n", length);
                mark_inactive(session);
                return NULL;
            }
            size_t frame_size = TLV_HEADER_SIZE + length;
            if (stream.size() < frame_size) {
                break;
            }

            uint8_t type = stream[0];
            const uint8_t* payload = &stream[TLV_HEADER_SIZE];
            if (type == TLV_DATA) {
                ssize_t written = 0;
                while (written < static_cast<ssize_t>(length)) {
                    ssize_t n = write(pty_master, payload + written,
                                      static_cast<size_t>(length) - static_cast<size_t>(written));
                    if (n < 0) {
                        if (errno == EINTR) {
                            continue;
                        }
                        mark_inactive(session);
                        return NULL;
                    }
                    written += n;
                }
            } else if (type == TLV_RESIZE) {
                if (length == 4) {
                    uint16_t cols = static_cast<uint16_t>((payload[0] << 8) | payload[1]);
                    uint16_t rows = static_cast<uint16_t>((payload[2] << 8) | payload[3]);
                    struct winsize ws;
                    memset(&ws, 0, sizeof(ws));
                    ws.ws_col = cols;
                    ws.ws_row = rows;
                    if (ioctl(pty_master, TIOCSWINSZ, &ws) < 0) {
                        fprintf(stderr, "nbt-term: TIOCSWINSZ failed: errno=%d\n", errno);
                    }
                }
            } else if (type == TLV_PING) {
                queue_tlv(session, TLV_PONG, payload, length);
            }
            stream.erase(stream.begin(), stream.begin() + static_cast<std::ptrdiff_t>(frame_size));
        }
    }
    return NULL;
}

void* pty_reader_thread(void* arg) {
    struct PtyArg {
        Session* session;
        int master;
    };
    PtyArg* pty = static_cast<PtyArg*>(arg);
    Session* session = pty->session;
    int pty_master = pty->master;
    uint8_t buffer[4096];

    while (session_active(session)) {
        ssize_t n = read(pty_master, buffer, sizeof(buffer));
        if (n > 0) {
            queue_tlv(session, TLV_DATA, buffer, static_cast<size_t>(n));
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            mark_inactive(session);
            break;
        }
    }
    return NULL;
}

void* accessory_writer_thread(void* arg) {
    struct WriterArgument {
        Session* session;
        nbt::app::Accessory* accessory;
        int link;
    };
    WriterArgument* writer = static_cast<WriterArgument*>(arg);
    std::vector<uint8_t> chunk;

    while (writer->session->tx.pop(chunk)) {
        if (chunk.size() > NBT_ACCESSORY_BODY_MAX) {
            size_t offset = 0;
            while (offset < chunk.size()) {
                size_t size = chunk.size() - offset;
                if (size > NBT_ACCESSORY_BODY_MAX) {
                    size = NBT_ACCESSORY_BODY_MAX;
                }
                if (!writer->accessory->write(writer->link, &chunk[offset], size, 5000)) {
                    mark_inactive(writer->session);
                    return NULL;
                }
                offset += size;
            }
        } else if (!writer->accessory->write(writer->link, &chunk[0], chunk.size(), 5000)) {
            mark_inactive(writer->session);
            return NULL;
        }
    }
    return NULL;
}

}  // namespace

int main() {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);

    nbt::app::Accessory acc;
    if (!acc.init(-1)) {
        fprintf(stderr, "nbt-term: acc.init(-1) failed: errno=%d\n", errno);
        return 1;
    }

    nbt::app::Accessory::Identity identity = {
        "NBTFoundry",
        "NBTTerm",
        "Remote QNX Shell over AOA",
        "0.1",
        "https://github.com/NBTFoundry",
        "G31-TERM-01"
    };
    if (!acc.hello(identity, 5000)) {
        fprintf(stderr, "nbt-term: acc.hello failed: errno=%d\n", errno);
        acc.stop();
        return 1;
    }
    fprintf(stdout, "nbt-term: accessory driver claimed: %s\n",
            acc.driver_claimed() ? "yes" : "no");

    while (!g_stop) {
        nbt::app::Accessory::Device devs[16];
        memset(devs, 0, sizeof(devs));
        size_t count = acc.devices(devs, 16);
        if (count == 0) {
            int switched = acc.switch_phones(500, 2000);
            if (switched < 0) {
                fprintf(stderr, "nbt-term: switch_phones failed: errno=%d\n", errno);
            }
            usleep(100000);
            continue;
        }

        size_t selected = count;
        bool continue_discovery = false;
        for (size_t i = 0; i < count; ++i) {
            if (acc.take_present_at_start(devs[i].key)) {
                fprintf(stdout, "nbt-term: taking present-at-start device %s\n", devs[i].key);
                acc.reset(devs[i].key, 3000);
                continue_discovery = true;
            }
            if (!continue_discovery && selected == count) {
                selected = i;
                break;
            }
        }
        if (continue_discovery) {
            usleep(100000);
            continue;
        }
        if (selected == count) {
            usleep(100000);
            continue;
        }

        int link = acc.open(devs[selected].key, 5000);
        if (link < 0) {
            fprintf(stderr, "nbt-term: acc.open failed: errno=%d\n", errno);
            usleep(100000);
            continue;
        }

        Session session;
        pthread_mutex_init(&session.mutex, NULL);
        session.active = true;
        g_session = &session;
        if (!acc.receive(link, on_accessory_receive, &session)) {
            fprintf(stderr, "nbt-term: acc.receive failed: errno=%d\n", errno);
            mark_inactive(&session);
            acc.abort(link);
            acc.close(link, 3000);
            pthread_mutex_destroy(&session.mutex);
            g_session = NULL;
            continue;
        }

        int pty_master = -1;
        pid_t shell_pid = spawn_shell(pty_master);
        if (shell_pid < 0 || pty_master < 0) {
            mark_inactive(&session);
            acc.abort(link);
            acc.close(link, 3000);
            pthread_mutex_destroy(&session.mutex);
            g_session = NULL;
            continue;
        }

        // Worker arguments use the session master values.  Pointers are kept
        // in a small shared structure by the three worker threads.
        struct PtyArg {
            Session* session;
            int master;
        };
        PtyArg pty_arg = { &session, pty_master };

        // The dispatcher and PTY reader need the shared master descriptor.
        struct DispatcherArg {
            Session* session;
            int master;
        };
        DispatcherArg dispatcher_arg = { &session, pty_master };

        pthread_t rx_thread;
        pthread_t pty_thread;
        pthread_t tx_thread;

        pthread_create(&rx_thread, NULL, rx_tlv_dispatcher_thread, &dispatcher_arg);
        pthread_create(&pty_thread, NULL, pty_reader_thread, &pty_arg);

        struct WriterArgument {
            Session* session;
            nbt::app::Accessory* accessory;
            int link;
        };
        WriterArgument writer_arg = { &session, &acc, link };
        pthread_create(&tx_thread, NULL, accessory_writer_thread, &writer_arg);

        while (!g_stop && session_active(&session)) {
            usleep(50000);
        }

        mark_inactive(&session);
        acc.abort(link);
        fprintf(stdout, "nbt-term: link %d ended: %s\n", link, acc.why(link));
        acc.close(link, 3000);

        close(pty_master);
        kill(shell_pid, SIGHUP);
        int wait_status = 0;
        while (waitpid(shell_pid, &wait_status, 0) < 0) {
            if (errno != EINTR) {
                break;
            }
        }

        pthread_join(rx_thread, NULL);
        pthread_join(pty_thread, NULL);
        pthread_join(tx_thread, NULL);
        pthread_mutex_destroy(&session.mutex);
        g_session = NULL;
    }

    acc.stop();
    return 0;
}
