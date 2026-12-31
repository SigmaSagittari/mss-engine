#ifndef __EMSCRIPTEN__

#include "ui/internal/http_server.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>

#include "core/assert.h"

namespace mss::ui {

struct HttpServer::Connection {
    SOCKET socket;
    HttpServer &server;

    bool sendAll(const std::string &data) {
        std::string::size_type offset = 0;
        while (offset < data.size()) {
            const int sent = send(socket, data.data() + offset, (int)std::min<std::string::size_type>(65536, data.size() - offset), 0);
            if (sent <= 0) return false;
            offset += sent;
        }
        return true;
    }

    void reply(const std::string &status, const std::string &type, const std::string &body, bool expose) {
        std::string header = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
                             "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";
        if (expose) header += "X-Mss-Token: " + server.token + "\r\n";
        if (sendAll(header + "\r\n")) sendAll(body);
    }

    bool stream(bool progress) {
        const std::string type = progress ? "application/x-ndjson" : "application/json";
        return sendAll("HTTP/1.1 200 OK\r\nContent-Type: " + type + "; charset=utf-8\r\n"
                       "Transfer-Encoding: chunked\r\nConnection: close\r\nCache-Control: no-store\r\n"
                       "X-Content-Type-Options: nosniff\r\n\r\n");
    }

    bool chunk(const std::string &line, bool final) {
        char length[32];
        const std::to_chars_result end = std::to_chars(length, length + sizeof(length), line.size() + 1, 16);
        return sendAll(std::string(length, end.ptr) + "\r\n" + line + (final ? "\n\r\n0\r\n\r\n" : "\n\r\n"));
    }

    void reject(const char *status) { reply(status, "text/plain", status, false); }

    void file(std::string path) {
        const bool root = path == "/";
        if (root) path = "/index.html";
        if (!path.starts_with('/') || path.find("..") != std::string::npos ||
            path.find_first_not_of("/-_.abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != std::string::npos) {
            reject("404 Not Found");
            return;
        }
        const char *type = "application/octet-stream";
        if (path.ends_with(".html")) type = "text/html; charset=utf-8";
        else if (path.ends_with(".js") || path.ends_with(".mjs")) type = "text/javascript; charset=utf-8";
        else if (path.ends_with(".css")) type = "text/css; charset=utf-8";
        else if (path.ends_with(".wasm")) type = "application/wasm";
        else if (path.ends_with(".svg")) type = "image/svg+xml";
        else if (path.ends_with(".png")) type = "image/png";
        else if (path.ends_with(".json")) type = "application/json";
        std::ifstream input("code/ui/web" + path, std::ios::binary);
        if (!input) {
            // 尚未安装网页时根路径仍供本机客户端取得会话令牌。
            if (root) reply("200 OK", "application/json", "{\"ok\":true}", true);
            else reject("404 Not Found");
            return;
        }
        std::string content{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        if (path == "/index.html") {
            const std::string marker = "__MSS_TOKEN__";
            for (std::string::size_type pos = content.find(marker); pos != std::string::npos; pos = content.find(marker, pos + server.token.size()))
                content.replace(pos, marker.size(), server.token);
        }
        reply("200 OK", type, content, path == "/index.html");
    }

    bool receive(std::string &request) {
        const std::string::size_type begin = request.size();
        request.resize(begin + 8192);
        const int n = recv(socket, request.data() + begin, 8192, 0);
        if (n <= 0) return false;
        request.resize(begin + n);
        return true;
    }

    void serve() {
        std::string request;
        while (request.find("\r\n\r\n") == std::string::npos) {
            if (request.size() > 65536) {
                reject("431 Request Header Fields Too Large");
                return;
            }
            if (!receive(request)) return;
        }
        const std::string::size_type body = request.find("\r\n\r\n") + 4;
        const std::string line = request.substr(0, request.find("\r\n"));
        const std::string::size_type space = line.find(' '), last = line.rfind(' ');
        if (space == last) {
            reject("400 Bad Request");
            return;
        }
        const std::string method = line.substr(0, space);
        std::string path = line.substr(space + 1, last - space - 1);
        const std::string::size_type query = path.find('?');
        if (query != std::string::npos) path.resize(query);
        std::string host, origin, token;
        bool progress = false;
        int length = -1;
        for (std::string::size_type i = line.size() + 2; i < body - 2;) {
            const std::string::size_type end = request.find("\r\n", i), colon = request.find(':', i);
            if (colon >= end) {
                reject("400 Bad Request");
                return;
            }
            std::string key = request.substr(i, colon - i);
            for (char &c : key)
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            i = colon + 1;
            while (i < end && (request[i] == ' ' || request[i] == '\t')) ++i;
            const std::string value = request.substr(i, end - i);
            i = end + 2;
            if (key == "host") host = value;
            else if (key == "origin") origin = value;
            else if (key == "x-mss-token") token = value;
            else if (key == "accept") progress = value == "application/x-ndjson";
            else if (key == "content-length") {
                const auto [p, error] = std::from_chars(value.data(), value.data() + value.size(), length);
                if (error != std::errc() || p != value.data() + value.size() || length < 0) {
                    reject("400 Bad Request");
                    return;
                }
            }
        }
        if (host != server.host || (!origin.empty() && origin != "http://" + server.host) ||
            (method == "POST" && token != server.token)) {
            // 请求头和正文可能分包到达。先发送拒绝响应，再丢弃剩余正文，避免关闭时重置连接。
            reject("403 Forbidden");
            shutdown(socket, SD_SEND);
            int remaining = length < 0 ? 0 : length - (int)(request.size() - body);
            while (remaining > 0) {
                request.clear();
                if (!receive(request)) break;
                remaining -= (int)request.size();
            }
            return;
        }
        if (method == "GET") {
            file(path);
            return;
        }
        if (method != "POST" || !path.starts_with("/api/")) {
            reject("405 Method Not Allowed");
            return;
        }
        if (length < 0) {
            reject("411 Length Required");
            return;
        }
        while (request.size() - body < (unsigned)length)
            if (!receive(request)) return;
        const std::string content = request.substr(body, length);
        // 响应头确认接收顺序。普通响应只写一次终态，流式响应逐行写入。
        if (!stream(progress)) return;
        const Session::Send send = [client = *this](const std::string &message, bool final) mutable {
            const bool sent = client.chunk(message, final);
            if (final) closesocket(client.socket);
            return sent;
        };
        if (!server.session.handle(path, content, send, progress)) send(R"({"ok":false,"error":"InvalidRequest"})", true);
        socket = INVALID_SOCKET;
    }
};

void HttpServer::loadDefault() {
    std::ifstream input("code/ui/web/network.bin", std::ios::binary | std::ios::ate);
    if (!input) return;
    const std::streamoff count = input.tellg();
    if (count <= 0 || count > 0x7fffffff) {
        warn_("默认权重文件长度错误");
        return;
    }
    weights.resize(count);
    input.seekg(0);
    if (!input.read((char *)weights.data, count) || !session.loadModel({weights.data, (int)count}))
        warn_("无法加载默认网络权重");
    weights.release();
}

void HttpServer::run(bool openBrowser) {
    loadDefault();
    std::random_device random;
    for (int i = 0; i < 32; ++i) token += "0123456789abcdef"[random() & 15];
    WSADATA data{};
    assert_(WSAStartup(MAKEWORD(2, 2), &data) == 0, "无法初始化本地网络");
    const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert_(listener != INVALID_SOCKET, "无法建立本地套接字");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    assert_(bind(listener, (sockaddr *)&address, length) == 0 && listen(listener, SOMAXCONN) == 0 &&
            getsockname(listener, (sockaddr *)&address, &length) == 0, "无法监听回环地址");
    host = "127.0.0.1:" + std::to_string(ntohs(address.sin_port));
    const std::string url = "http://" + host + "/";
    std::puts(url.c_str());
    std::fflush(stdout);
    if (openBrowser) ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    for (;;) {
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) break;
        const DWORD timeout = 10000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
        Connection connection{client, *this};
        connection.serve();
        if (connection.socket != INVALID_SOCKET) closesocket(client);
    }
    session.close();
    closesocket(listener);
    WSACleanup();
}

} // 命名空间 mss::ui

#endif
