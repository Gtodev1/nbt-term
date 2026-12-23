// SPDX-License-Identifier: MPL-2.0
#include "nbt/app/accessory.hpp"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <string>
#include <vector>

namespace {

volatile sig_atomic_t g_stop = 0;
const size_t kFrameHeaderSize = 5;
const size_t kQueueLimit = 1024 * 1024;
const uint8_t kData = 0x01;
const uint8_t kResize = 0x02;
const uint8_t kPing = 0x03;
const uint8_t kPong = 0x04;

void stop_handler(int) {
  g_stop = 1;
}

class ByteQueue {
 public:
  ByteQueue() : bytes_(0), closed_(false) {
    pthread_mutex_init(&mutex_, NULL);
    pthread_cond_init(&ready_, NULL);
  }

  ~ByteQueue() {
    pthread_cond_destroy(&ready_);
    pthread_mutex_destroy(&mutex_);
  }

  bool push(const uint8_t* data, size_t size) {
    pthread_mutex_lock(&mutex_);
    if (closed_ || size > kQueueLimit - bytes_) {
      pthread_mutex_unlock(&mutex_);
      return false;
    }
    if (size != 0) {
      chunks_.push_back(std::vector<uint8_t>(data, data + size));
      bytes_ += size;
      pthread_cond_signal(&ready_);
    }
    pthread_mutex_unlock(&mutex_);
    return true;
  }

  bool pop(std::vector<uint8_t>* out, size_t limit) {
    pthread_mutex_lock(&mutex_);
    while (chunks_.empty() && !closed_) {
      pthread_cond_wait(&ready_, &mutex_);
    }
    if (chunks_.empty()) {
      pthread_mutex_unlock(&mutex_);
      return false;
    }
    std::vector<uint8_t>& front = chunks_.front();
    const size_t count = std::min(limit, front.size());
    out->assign(front.begin(), front.begin() + count);
    if (count == front.size()) {
      chunks_.pop_front();
    } else {
      front.erase(front.begin(), front.begin() + count);
    }
    bytes_ -= count;
    pthread_mutex_unlock(&mutex_);
    return true;
  }

  void close() {
    pthread_mutex_lock(&mutex_);
    closed_ = true;
    pthread_cond_broadcast(&ready_);
    pthread_mutex_unlock(&mutex_);
  }

 private:
  ByteQueue(const ByteQueue&);
  ByteQueue& operator=(const ByteQueue&);
  pthread_mutex_t mutex_;
  pthread_cond_t ready_;
  std::deque<std::vector<uint8_t> > chunks_;
  size_t bytes_;
  bool closed_;
};

struct Session {
  Session(nbt::app::Accessory* accessory, int session_link, int master_fd,
          pid_t child_pid)
      : acc(accessory),
        link(session_link),
        master(master_fd),
        child(child_pid),
        active(true),
        failed(false) {}

  nbt::app::Accessory* acc;
  int link;
  int master;
  pid_t child;
  std::atomic<bool> active;
  std::atomic<bool> failed;
  ByteQueue rx;
  ByteQueue tx;
};

void close_queues(Session* session) {
  session->rx.close();
  session->tx.close();
}

bool on_accessory_receive(int, const uint8_t* data, size_t size, void* user) {
  Session* session = static_cast<Session*>(user);
  if (data == NULL) {
    session->active.store(false);
    close_queues(session);
    return false;
  }
  if (!session->active.load() || !session->rx.push(data, size)) {
    session->active.store(false);
    close_queues(session);
    return false;
  }
  return true;
}

void append_u32(std::vector<uint8_t>* out, uint32_t value) {
  out->push_back(static_cast<uint8_t>((value >> 24) & 0xff));
  out->push_back(static_cast<uint8_t>((value >> 16) & 0xff));
  out->push_back(static_cast<uint8_t>((value >> 8) & 0xff));
  out->push_back(static_cast<uint8_t>(value & 0xff));
}

std::vector<uint8_t> frame(uint8_t type, const uint8_t* payload,
                           size_t length) {
  std::vector<uint8_t> result;
  result.reserve(kFrameHeaderSize + length);
  result.push_back(type);
  append_u32(&result, static_cast<uint32_t>(length));
  if (length != 0) result.insert(result.end(), payload, payload + length);
  return result;
}

void* rx_tlv_dispatcher_thread(void* arg) {
  Session* session = static_cast<Session*>(arg);
  std::vector<uint8_t> buffered;
  std::vector<uint8_t> chunk;
  const size_t max_payload = NBT_ACCESSORY_BODY_MAX - kFrameHeaderSize;

  while (session->active.load() && session->rx.pop(&chunk, kQueueLimit)) {
    buffered.insert(buffered.end(), chunk.begin(), chunk.end());
    size_t offset = 0;
    while (buffered.size() - offset >= kFrameHeaderSize) {
      const uint8_t type = buffered[offset];
      const uint32_t length =
          (static_cast<uint32_t>(buffered[offset + 1]) << 24) |
          (static_cast<uint32_t>(buffered[offset + 2]) << 16) |
          (static_cast<uint32_t>(buffered[offset + 3]) << 8) |
          static_cast<uint32_t>(buffered[offset + 4]);
      if (length > max_payload) {
        session->failed.store(true);
        session->active.store(false);
        close_queues(session);
        break;
      }
      if (buffered.size() - offset - kFrameHeaderSize < length) break;

      const uint8_t* payload = &buffered[offset + kFrameHeaderSize];
      if (type == kData) {
        size_t written = 0;
        while (written < length) {
          const ssize_t n = write(session->master, payload + written,
                                  length - written);
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) {
            session->failed.store(true);
            session->active.store(false);
            close_queues(session);
            break;
          }
          written += static_cast<size_t>(n);
        }
      } else if (type == kResize && length == 4) {
        struct winsize ws;
        memset(&ws, 0, sizeof(ws));
        ws.ws_col = static_cast<unsigned short>((payload[0] << 8) | payload[1]);
        ws.ws_row = static_cast<unsigned short>((payload[2] << 8) | payload[3]);
        if (ioctl(session->master, TIOCSWINSZ, &ws) != 0) {
          perror("ioctl(TIOCSWINSZ)");
        }
      } else if (type == kPing) {
        const std::vector<uint8_t> pong = frame(kPong, payload, length);
        if (!session->tx.push(pong.data(), pong.size())) {
          session->failed.store(true);
          session->active.store(false);
          close_queues(session);
        }
      }
      offset += kFrameHeaderSize + length;
      if (!session->active.load()) break;
    }
    if (offset != 0) {
      buffered.erase(buffered.begin(), buffered.begin() + offset);
    }
    if (buffered.size() > max_payload + kFrameHeaderSize) {
      session->failed.store(true);
      session->active.store(false);
      close_queues(session);
    }
  }
  return NULL;
}

void* pty_reader_thread(void* arg) {
  Session* session = static_cast<Session*>(arg);
  uint8_t buffer[4096];
  while (session->active.load()) {
    const ssize_t count = read(session->master, buffer, sizeof(buffer));
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) break;
    const std::vector<uint8_t> data =
        frame(kData, buffer, static_cast<size_t>(count));
    if (!session->tx.push(data.data(), data.size())) {
      session->failed.store(true);
      session->active.store(false);
      break;
    }
  }
  if (session->active.exchange(false)) close_queues(session);
  return NULL;
}

void* accessory_writer_thread(void* arg) {
  Session* session = static_cast<Session*>(arg);
  std::vector<uint8_t> chunk;
  while (session->tx.pop(&chunk, NBT_ACCESSORY_BODY_MAX)) {
    if (!session->acc->write(session->link, chunk.data(), chunk.size(), 5000)) {
      session->failed.store(true);
      session->active.store(false);
      close_queues(session);
      break;
    }
  }
  return NULL;
}

bool start_shell(int* master, int* slave, pid_t* child) {
  if (openpty(master, slave, NULL, NULL, NULL) != 0) {
    perror("openpty");
    return false;
  }
  const pid_t pid = fork();
  if (pid < 0) {
    perror("fork");
    close(*master);
    close(*slave);
    return false;
  }
  if (pid == 0) {
    close(*master);
    if (setsid() < 0 || ioctl(*slave, TIOCSCTTY, 0) < 0 ||
        dup2(*slave, STDIN_FILENO) < 0 ||
        dup2(*slave, STDOUT_FILENO) < 0 ||
        dup2(*slave, STDERR_FILENO) < 0) {
      _exit(127);
    }
    if (*slave > STDERR_FILENO) close(*slave);
    setenv("TERM", "xterm-256color", 1);
    execl("/bin/sh", "sh", "-i", static_cast<char*>(NULL));
    _exit(127);
  }
  close(*slave);
  *child = pid;
  return true;
}

void run_session(nbt::app::Accessory* acc, int link) {
  int master = -1;
  int slave = -1;
  pid_t child = -1;
  if (!start_shell(&master, &slave, &child)) {
    acc->abort(link);
    acc->close(link, 3000);
    return;
  }

  Session session(acc, link, master, child);
  if (!acc->receive(link, on_accessory_receive, &session)) {
    perror("Accessory::receive");
    session.active.store(false);
    close_queues(&session);
  }

  pthread_t rx_thread;
  pthread_t pty_thread;
  pthread_t writer_thread;
  bool rx_started = false;
  bool pty_started = false;
  bool writer_started = false;
  bool child_reaped = false;
  if (session.active.load()) {
    int thread_error =
        pthread_create(&rx_thread, NULL, rx_tlv_dispatcher_thread, &session);
    if (thread_error == 0)
      rx_started = true;
    else
      fprintf(stderr, "pthread_create(rx_tlv_dispatcher_thread): %s\n",
              strerror(thread_error));
    if (rx_started &&
        (thread_error =
             pthread_create(&pty_thread, NULL, pty_reader_thread, &session)) == 0)
      pty_started = true;
    else if (rx_started)
      fprintf(stderr, "pthread_create(pty_reader_thread): %s\n",
              strerror(thread_error));
    if (pty_started &&
        (thread_error = pthread_create(&writer_thread, NULL,
                                       accessory_writer_thread, &session)) == 0)
      writer_started = true;
    else if (pty_started)
      fprintf(stderr, "pthread_create(accessory_writer_thread): %s\n",
              strerror(thread_error));
    if (!writer_started) {
      session.active.store(false);
      close_queues(&session);
    }
  }

  while (session.active.load() && !g_stop) {
    int status = 0;
    const pid_t result = waitpid(child, &status, WNOHANG);
    if (result == child) {
      child_reaped = true;
      session.active.store(false);
      close_queues(&session);
      break;
    }
    if (result < 0 && errno != EINTR) {
      perror("waitpid");
      session.failed.store(true);
      session.active.store(false);
      close_queues(&session);
      break;
    }
    usleep(50000);
  }

  session.active.store(false);
  close_queues(&session);
  acc->abort(link);
  const char* reason = acc->why(link);
  fprintf(stderr, "accessory link %d ended: %s%s\n", link,
          reason != NULL ? reason : "", session.failed.load() ? " (worker failure)" : "");
  acc->close(link, 3000);
  close(master);
  int status = 0;
  if (!child_reaped) {
    kill(child, SIGHUP);
    pid_t result;
    do {
      result = waitpid(child, &status, 0);
    } while (result < 0 && errno == EINTR);
  }
  if (rx_started) pthread_join(rx_thread, NULL);
  if (pty_started) pthread_join(pty_thread, NULL);
  if (writer_started) pthread_join(writer_thread, NULL);
}

}  // namespace

int main() {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_handler = stop_handler;
  sigemptyset(&action.sa_mask);
  sigaction(SIGINT, &action, NULL);
  sigaction(SIGTERM, &action, NULL);

  nbt::app::Accessory acc;
  if (!acc.init(-1)) {
    fprintf(stderr, "Accessory::init failed: %s\n", strerror(errno));
    return 1;
  }
  const nbt::app::Accessory::Identity identity = {
      "NBTFoundry", "NBTTerm", "Remote QNX Shell over AOA", "0.1",
      "https://github.com/NBTFoundry", "G31-TERM-01"};
  if (!acc.hello(identity, 5000)) {
    fprintf(stderr, "Accessory::hello failed: %s\n", strerror(errno));
    acc.stop();
    return 1;
  }
  fprintf(stderr, "Accessory driver claimed: %s\n",
          acc.driver_claimed() ? "yes" : "no");

  while (!g_stop) {
    nbt::app::Accessory::Device devices[16];
    const size_t count = acc.devices(devices, 16);
    if (count == 0) {
      if (acc.switch_phones(500, 2000) < 0 && errno != ETIMEDOUT) {
        fprintf(stderr, "Accessory::switch_phones failed: %s\n",
                strerror(errno));
      }
      usleep(100000);
      continue;
    }

    for (size_t i = 0; i < count && !g_stop; ++i) {
      const char* key = devices[i].key;
      if (acc.take_present_at_start(key)) {
        fprintf(stderr, "Resetting accessory present at startup: %s\n", key);
        if (!acc.reset(key, 3000)) {
          fprintf(stderr, "Accessory::reset(%s) failed: %s\n", key,
                  strerror(errno));
          continue;
        }
        continue;
      }
      const int link = acc.open(key, 5000);
      if (link < 0) {
        fprintf(stderr, "Accessory::open(%s) failed: %s\n", key,
                strerror(errno));
        continue;
      }
      fprintf(stderr, "Opened accessory %s on link %d\n", key, link);
      run_session(&acc, link);
    }
  }
  acc.stop();
  return 0;
}
