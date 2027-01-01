#include <arpa/inet.h>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <poll.h>
#include <queue>
#include <signal.h>
#include <sstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
using namespace std;

volatile sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }
using Data = shared_ptr<const string>;
class Cache {
  mutex mu;
  list<string> recent;
  unordered_map<string, pair<Data, list<string>::iterator>> items;

public:
  Data load(int root, const string &file) {
    {
      lock_guard guard(mu);
      auto hit = items.find(file);
      if (hit != items.end()) {
        recent.splice(recent.begin(), recent, hit->second.second);
        return hit->second.first;
      }
    }
    // Never hold the cache lock over a disk read.
    int fd = openat(root, file.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
      return {};
    struct stat st{};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        st.st_size > 1048576) {
      close(fd);
      return {};
    }
    auto data = make_shared<string>(st.st_size, '\0');
    size_t at = 0;
    while (at < data->size()) {
      auto n = read(fd, data->data() + at, data->size() - at);
      if (n <= 0) {
        close(fd);
        return {};
      }
      at += n;
    }
    close(fd);
    lock_guard guard(mu);
    if (items.count(file))
      return items.at(file).first;
    if (items.size() == 32) {
      items.erase(recent.back());
      recent.pop_back();
    }
    recent.push_front(file);
    items[file] = {data, recent.begin()};
    return data;
  }
} files;
void writeAll(int fd, string_view bytes) {
  while (!bytes.empty()) {
    auto n = send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    if (n <= 0)
      return;
    bytes.remove_prefix(n);
  }
}
void serve(int fd, int root) {
  timeval timeout{2, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  string header, method, path, version, extra;
  auto until = chrono::steady_clock::now() + chrono::seconds(3);
  auto reply = [&](string status, string_view data = "",
                   string mime = "text/plain") {
    string h = "HTTP/1.1 " + status +
               "\r\nConnection: close\r\nContent-Type: " + mime +
               "\r\nContent-Length: " + to_string(data.size()) +
               "\r\nX-Content-Type-Options: nosniff\r\n";
    if (status == "405 Method Not Allowed")
      h += "Allow: GET, HEAD\r\n";
    writeAll(fd, h + "\r\n");
    if (method != "HEAD")
      writeAll(fd, data);
    static mutex logLock;
    lock_guard guard(logLock);
    clog << status << '\n';
  };
  while (header.find("\r\n\r\n") == string::npos) {
    if (chrono::steady_clock::now() > until)
      return reply("408 Request Timeout");
    char buf[1024];
    auto n = recv(fd, buf, sizeof(buf), 0);
    if (n <= 0)
      return;
    header.append(buf, n);
    if (header.size() > 8192)
      return reply("431 Request Header Fields Too Large");
  }
  istringstream line(header.substr(0, header.find("\r\n")));
  if (!(line >> method >> path >> version) || line >> extra ||
      (version != "HTTP/1.1" && version != "HTTP/1.0") || path[0] != '/')
    return reply("400 Bad Request");
  if (method != "GET" && method != "HEAD")
    return reply("405 Method Not Allowed");
  string file = path.substr(0, path.find('?')).substr(1);
  if (file.empty())
    file = "index.html";
  if (file.front() == '.' ||
      file.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVW"
                             "XYZ0123456789._-") != string::npos)
    return reply("403 Forbidden");
  auto data = files.load(root, file);
  if (!data)
    return reply("404 Not Found");
  auto ext = file.substr(file.rfind('.') + 1);
  static const unordered_map<string, string> types = {{"html", "text/html"},
                                                      {"css", "text/css"},
                                                      {"js", "text/javascript"},
                                                      {"txt", "text/plain"},
                                                      {"png", "image/png"}};
  reply("200 OK", *data,
        types.count(ext) ? types.at(ext) : "application/octet-stream");
}
int main(int argc, char **argv) {
  int port = 8080;
  if (argc == 2) {
    istringstream input(argv[1]);
    if (!(input >> port) || !input.eof() || port < 0 || port > 65535)
      return 2;
  }
  int root = open("www", O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
  int listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(port);
  if (root < 0 || listener < 0 ||
      bind(listener, (sockaddr *)&addr, sizeof(addr)) ||
      listen(listener, 128)) {
    perror("startup");
    return 1;
  }
  signal(SIGTERM, stop);
  signal(SIGINT, stop);
  mutex mu;
  condition_variable ready;
  queue<int> pending;
  bool done = false;
  vector<thread> workers;
  for (int i = 0; i < 4; i++)
    workers.emplace_back([&] {
      while (true) {
        unique_lock lock(mu);
        ready.wait(lock, [&] { return done || !pending.empty(); });
        if (pending.empty())
          return;
        int fd = pending.front();
        pending.pop();
        lock.unlock();
        serve(fd, root);
        close(fd);
      }
    });
  socklen_t size = sizeof(addr);
  getsockname(listener, (sockaddr *)&addr, &size);
  cout << ntohs(addr.sin_port) << endl;
  while (!stopping) {
    pollfd p{listener, POLLIN, 0};
    if (poll(&p, 1, 100) <= 0)
      continue;
    int fd = accept(listener, nullptr, nullptr);
    if (fd < 0)
      continue;
    lock_guard guard(mu);
    if (pending.size() == 64) {
      send(
          fd,
          "HTTP/1.1 503 Busy\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
          sizeof("HTTP/1.1 503 Busy\r\nContent-Length: 0\r\nConnection: "
                 "close\r\n\r\n") -
              1,
          MSG_NOSIGNAL | MSG_DONTWAIT);
      close(fd);
    } else {
      pending.push(fd);
      ready.notify_one();
    }
  }
  close(listener);
  {
    lock_guard guard(mu);
    done = true;
  }
  ready.notify_all();
  for (auto &t : workers)
    t.join();
  close(root);
}
