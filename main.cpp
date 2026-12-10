// main.cpp - оболочка NOX Browser: локальный HTTP-сервер (только 127.0.0.1) и мост к ядру на Rust.
// Сборка: g++ -std=c++17 -O2 main.cpp libcore.a -o nox -lpthread -ldl -lm
// Запуск из этой же папки: ./nox  ->  http://127.0.0.1:8080

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

extern "C" {
int nox_valid_name(const char* name);
int nox_register(const char* name, const char* html);
char* nox_resolve(const char* name);
void nox_free(char* p);
}

static const int PORT = 8080;
static const size_t MAX_HEAD = 16 * 1024;
static const size_t MAX_BODY = 600 * 1024;

struct Request {
    std::string method, path, query, body;
    bool ok = false;
    bool host_ok = false;
    bool nox_header = false;
};

static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static std::string url_decode(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) &&
            std::isxdigit((unsigned char)s[i + 2])) {
            out += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else if (s[i] == '+') {
            out += ' ';
        } else {
            out += s[i];
        }
    }
    return out;
}

static std::string query_param(const std::string& query, const std::string& key) {
    size_t pos = 0;
    while (pos <= query.size()) {
        size_t amp = query.find('&', pos);
        std::string pair = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        size_t eq = pair.find('=');
        if (eq != std::string::npos && pair.substr(0, eq) == key) return url_decode(pair.substr(eq + 1));
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return "";
}

// Значение заголовка; head должен быть приведён к нижнему регистру.
static std::string header_value(const std::string& head, const std::string& name) {
    size_t p = head.find("\r\n" + name + ":");
    if (p == std::string::npos) return "";
    p += name.size() + 3;
    size_t e = head.find("\r\n", p);
    std::string v = head.substr(p, e == std::string::npos ? std::string::npos : e - p);
    size_t b = v.find_first_not_of(" \t");
    if (b == std::string::npos) return "";
    size_t en = v.find_last_not_of(" \t\r");
    return v.substr(b, en - b + 1);
}

static Request read_request(int c) {
    Request r;
    std::string buf;
    char tmp[4096];
    size_t head_end = std::string::npos;

    while (head_end == std::string::npos) {
        ssize_t n = recv(c, tmp, sizeof tmp, 0);
        if (n <= 0) return r;
        buf.append(tmp, (size_t)n);
        head_end = buf.find("\r\n\r\n");
        if (head_end == std::string::npos && buf.size() > MAX_HEAD) return r;
    }

    std::string head = buf.substr(0, head_end);
    std::string line = head.substr(0, head.find("\r\n"));
    size_t sp1 = line.find(' ');
    size_t sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp2 == std::string::npos) return r;

    r.method = line.substr(0, sp1);
    std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t q = target.find('?');
    r.path = target.substr(0, q);
    r.query = q == std::string::npos ? "" : target.substr(q + 1);

    std::string lower = head;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });

    std::string host = header_value(lower, "host");
    r.host_ok = host == "127.0.0.1:" + std::to_string(PORT) || host == "localhost:" + std::to_string(PORT);
    r.nox_header = header_value(lower, "x-nox") == "1";

    size_t clen = (size_t)std::strtoul(header_value(lower, "content-length").c_str(), nullptr, 10);
    if (clen > MAX_BODY) return r;

    r.body = buf.substr(head_end + 4);
    while (r.body.size() < clen) {
        ssize_t n = recv(c, tmp, sizeof tmp, 0);
        if (n <= 0) return r;
        r.body.append(tmp, (size_t)n);
    }
    r.body.resize(clen);
    r.ok = true;
    return r;
}

static void send_all(int c, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = send(c, data.data() + off, data.size() - off, 0);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

static void respond(int c, int code, const char* status, const char* type, const std::string& body) {
    std::string head = "HTTP/1.1 " + std::to_string(code) + " " + status + "\r\n" +
                       "Content-Type: " + type + "\r\n" +
                       "Content-Length: " + std::to_string(body.size()) + "\r\n" +
                       "Cache-Control: no-store\r\n" +
                       "X-Content-Type-Options: nosniff\r\n" +
                       "Connection: close\r\n\r\n";
    send_all(c, head);
    send_all(c, body);
}

static void handle(int c) {
    const char* TEXT = "text/plain; charset=utf-8";
    Request r = read_request(c);

    if (!r.ok) return respond(c, 400, "Bad Request", TEXT, "Bad request");
    if (!r.host_ok) return respond(c, 403, "Forbidden", TEXT, "Forbidden");

    if (r.method == "GET" && (r.path == "/" || r.path == "/index.html")) {
        std::string page = read_file("index.html");
        if (page.empty()) return respond(c, 500, "Internal Server Error", TEXT, "index.html не найден рядом с программой");
        return respond(c, 200, "OK", "text/html; charset=utf-8", page);
    }

    if (r.method == "GET" && r.path == "/api/resolve") {
        std::string name = query_param(r.query, "name");
        if (!nox_valid_name(name.c_str())) return respond(c, 400, "Bad Request", TEXT, "Неверный адрес");
        char* html = nox_resolve(name.c_str());
        if (!html) return respond(c, 404, "Not Found", TEXT, "Сайт не найден");
        std::string body(html);
        nox_free(html);
        return respond(c, 200, "OK", "text/html; charset=utf-8", body);
    }

    if (r.method == "POST" && r.path == "/api/register") {
        if (!r.nox_header) return respond(c, 403, "Forbidden", TEXT, "Forbidden");
        std::string name = query_param(r.query, "name");
        if (!nox_register(name.c_str(), r.body.c_str()))
            return respond(c, 400, "Bad Request", TEXT,
                           "Не удалось создать сайт. Имя: a-z, 0-9, дефис и окончание .nox. HTML не пустой, до 512 КБ.");
        return respond(c, 200, "OK", TEXT, "ok");
    }

    respond(c, 404, "Not Found", TEXT, "Not found");
}

int main() {
    std::signal(SIGPIPE, SIG_IGN);

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        std::perror("socket");
        return 1;
    }
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (bind(s, (sockaddr*)&addr, sizeof addr) < 0 || listen(s, 16) < 0) {
        std::perror("bind/listen");
        return 1;
    }
    std::printf("NOX Browser: http://127.0.0.1:%d\n", PORT);

    for (;;) {
        int c = accept(s, nullptr, nullptr);
        if (c < 0) continue;
        timeval tv{5, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        handle(c);
        close(c);
    }
}
