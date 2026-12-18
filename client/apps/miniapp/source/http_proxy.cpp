//
// miniapp: 本地 HTTP 代理实现。
//

#include "miniapp/http_proxy.hpp"

#include <borealis/core/logger.hpp>
#include <curl/curl.h>
#include <mongoose.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>

namespace miniapp {

namespace {

constexpr int kMaxPendingChunks = 512;

std::string urlEncode(const std::string& text) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(kHex[ch >> 4]);
            out.push_back(kHex[ch & 0x0F]);
        }
    }
    return out;
}

std::string urlDecode(const std::string& text) {
    std::string out(text.size(), '\0');
    const int written = mg_url_decode(text.c_str(), static_cast<int>(text.size()), &out[0],
                                      static_cast<int>(out.size()), 0);
    if (written < 0) return text;
    out.resize(static_cast<size_t>(written));
    return out;
}

std::string trimText(const std::string& value) {
    size_t begin = 0;
    size_t end = value.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
    while (end > begin && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(begin, end - begin);
}

std::string lowerText(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

void forEachQuery(const struct mg_str& query, const std::function<void(std::string, std::string)>& fn) {
    size_t pos = 0;
    while (pos < query.len) {
        size_t amp = pos;
        while (amp < query.len && query.ptr[amp] != '&') ++amp;
        const std::string pair(query.ptr + pos, amp - pos);
        const size_t equal = pair.find('=');
        if (equal != std::string::npos) {
            fn(pair.substr(0, equal), urlDecode(pair.substr(equal + 1)));
        }
        pos = amp + 1;
    }
}

// Switch 上证书包烘在 romfs 里，桌面版交给 libcurl 的默认 CA。
std::string proxyCaBundle() {
#ifdef __SWITCH__
    return "romfs:/cacert.pem";
#else
    return {};
#endif
}

const char* statusText(int status) {
    switch (status) {
        case 200: return "OK";
        case 206: return "Partial Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 416: return "Range Not Satisfiable";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        default: return "OK";
    }
}

}  // namespace

struct HttpProxy::Stream {
    std::mutex mutex;
    std::string contentType = "application/octet-stream";
    std::string contentRange;
    std::string acceptRanges = "bytes";
    long long contentLength = -1;
    int status = 0;
    bool headersReady = false;
    bool headerSent = false;
    bool finished = false;
    std::deque<std::string> body;
    std::atomic<bool> cancelled{false};
};

namespace {

size_t writeBodyThrottled(HttpProxy::Stream* stream, const char* data, size_t total);
size_t writeHeaderToStream(HttpProxy::Stream* stream, const char* data, size_t total);

}  // namespace

size_t HttpProxy::curlWriteBody(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* stream = static_cast<Stream*>(userdata);
    if (!stream) return 0;
    return writeBodyThrottled(stream, ptr, size * nmemb);
}

size_t HttpProxy::curlWriteHeader(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* stream = static_cast<Stream*>(userdata);
    if (!stream) return 0;
    return writeHeaderToStream(stream, buffer, size * nitems);
}

namespace {

// 队列满时阻塞 curl 线程形成背压，避免把整个大文件读进内存。
size_t writeBodyThrottled(HttpProxy::Stream* stream, const char* data, size_t total) {
    while (!stream->cancelled.load()) {
        {
            std::lock_guard<std::mutex> lock(stream->mutex);
            if (stream->body.size() < static_cast<size_t>(kMaxPendingChunks)) {
                stream->body.emplace_back(data, total);
                return total;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    return 0;
}

size_t writeHeaderToStream(HttpProxy::Stream* stream, const char* data, size_t total) {
    const std::string line(data, total);
    std::lock_guard<std::mutex> lock(stream->mutex);
    if (line.rfind("HTTP/", 0) == 0) {
        const size_t space = line.find(' ');
        if (space != std::string::npos) {
            stream->status = std::atoi(line.c_str() + space + 1);
        }
        return total;
    }
    const std::string lowered = lowerText(line);
    if (lowered.rfind("content-type:", 0) == 0) {
        stream->contentType = trimText(line.substr(13));
    } else if (lowered.rfind("content-length:", 0) == 0) {
        stream->contentLength = std::atoll(trimText(line.substr(15)).c_str());
    } else if (lowered.rfind("content-range:", 0) == 0) {
        stream->contentRange = trimText(line.substr(14));
    } else if (lowered.rfind("accept-ranges:", 0) == 0) {
        stream->acceptRanges = trimText(line.substr(14));
    } else if (lowered.rfind("transfer-encoding:", 0) == 0 &&
               lowered.find("chunked") != std::string::npos) {
        // 上游是 chunked，长度未知，只能透传后按 EOF 结束。
        stream->contentLength = -1;
    }
    if (line == "\r\n" || line == "\n") stream->headersReady = true;
    return total;
}

}  // namespace

HttpProxy& HttpProxy::instance() {
    static HttpProxy proxy;
    return proxy;
}

HttpProxy::~HttpProxy() { stop(); }

int HttpProxy::start(int port) {
    if (running_.load()) return port_.load();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        streams_.clear();
    }
    running_.store(true);
    port_.store(0);
    worker_ = std::thread([this]() { loop(); });
    // 等监听结果（最多 2 秒），失败时返回 0。
    for (int i = 0; i < 200 && running_.load() && port_.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return port_.load();
}

void HttpProxy::stop() {
    if (!running_.exchange(false)) {
        if (worker_.joinable()) worker_.join();
        return;
    }
    if (worker_.joinable()) worker_.join();
    port_.store(0);
    std::lock_guard<std::mutex> lock(mutex_);
    streams_.clear();
}

void HttpProxy::setHeaders(const std::map<std::string, std::string>& headers) {
    std::lock_guard<std::mutex> lock(mutex_);
    headers_ = headers;
}

std::string HttpProxy::proxyUrl(const std::string& target,
                                const std::map<std::string, std::string>& headers) {
    const int currentPort = port_.load();
    if (currentPort <= 0) return {};
    std::string url = "http://127.0.0.1:" + std::to_string(currentPort) + "/proxy?url=" +
                      urlEncode(target);
    for (const auto& entry : headers) {
        std::string name = entry.first;
        std::transform(name.begin(), name.end(), name.begin(),
                       [](char c) { return c == '-' ? '_' : c; });
        url += "&h_" + name + "=" + urlEncode(entry.second);
    }
    return url;
}

void HttpProxy::loop() {
    struct mg_mgr mgr;
    mg_mgr_init(&mgr);
    const std::string bindUrl = "http://127.0.0.1:0";
    struct mg_connection* listener =
        mg_http_listen(&mgr, bindUrl.c_str(),
                       [](struct mg_connection* c, int ev, void* evData, void* fnData) {
                           auto* self = static_cast<HttpProxy*>(fnData);
                           if (!self) return;
                           if (ev == MG_EV_HTTP_MSG) {
                               auto* hm = static_cast<struct mg_http_message*>(evData);
                               std::string target;
                               std::map<std::string, std::string> inject;
                               forEachQuery(hm->query, [&](std::string key, std::string value) {
                                   if (key == "url") {
                                       target = value;
                                   } else if (key.rfind("h_", 0) == 0) {
                                       std::string name = key.substr(2);
                                       std::transform(name.begin(), name.end(), name.begin(),
                                                      [](char c) { return c == '_' ? '-' : c; });
                                       inject[name] = value;
                                   }
                               });
                               if (target.empty()) {
                                   mg_http_reply(c, 400, "Content-Type: text/plain\r\n",
                                                 "missing url");
                                   return;
                               }
                               std::string range;
                               struct mg_str* rangeHeader = mg_http_get_header(hm, "Range");
                               if (rangeHeader) range.assign(rangeHeader->ptr, rangeHeader->len);

                               auto stream = std::make_shared<Stream>();
                               self->streams_[c] = stream;

                               std::lock_guard<std::mutex> lock(self->mutex_);
                               for (const auto& entry : self->headers_) {
                                   inject.emplace(entry.first, entry.second);
                               }
                               std::string targetCopy = target;
                               std::map<std::string, std::string> injectCopy = inject;
                               std::thread([targetCopy, injectCopy, range, stream]() {
                                   CURL* curl = curl_easy_init();
                                   if (!curl) {
                                       std::lock_guard<std::mutex> streamLock(stream->mutex);
                                       stream->finished = true;
                                       stream->status = 502;
                                       return;
                                   }
                                   struct curl_slist* list = nullptr;
                                   for (const auto& entry : injectCopy) {
                                       list = curl_slist_append(
                                           list, (entry.first + ": " + entry.second).c_str());
                                   }
                                   if (!range.empty()) {
                                       list = curl_slist_append(list, ("Range: " + range).c_str());
                                   }
                                   curl_easy_setopt(curl, CURLOPT_URL, targetCopy.c_str());
                                   if (list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
                                   curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                                                    HttpProxy::curlWriteBody);
                                   curl_easy_setopt(curl, CURLOPT_WRITEDATA, stream.get());
                                   curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION,
                                                    HttpProxy::curlWriteHeader);
                                   curl_easy_setopt(curl, CURLOPT_HEADERDATA, stream.get());
                                   curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
                                   curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
                                   curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
                                   curl_easy_setopt(curl, CURLOPT_TIMEOUT, 0L);
                                   const std::string ca = proxyCaBundle();
                                   if (!ca.empty() && access(ca.c_str(), R_OK) == 0) {
                                       curl_easy_setopt(curl, CURLOPT_CAINFO, ca.c_str());
                                   } else {
                                       curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
                                       curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
                                   }
                                   const CURLcode code = curl_easy_perform(curl);
                                   {
                                       std::lock_guard<std::mutex> streamLock(stream->mutex);
                                       if (stream->status == 0) {
                                           stream->status = code == CURLE_OK ? 200 : 502;
                                       }
                                       stream->finished = true;
                                   }
                                   if (list) curl_slist_free_all(list);
                                   curl_easy_cleanup(curl);
                               }).detach();
                           } else if (ev == MG_EV_CLOSE) {
                               auto it = self->streams_.find(c);
                               if (it != self->streams_.end()) {
                                   it->second->cancelled.store(true);
                                   self->streams_.erase(it);
                               }
                           }
                       },
                       this);
    if (!listener) {
        brls::Logger::error("miniapp httpProxy: cannot listen on 127.0.0.1");
        running_.store(false);
        mg_mgr_free(&mgr);
        return;
    }
    port_.store(static_cast<int>(listener->loc.port));
    brls::Logger::info("miniapp httpProxy: listening on 127.0.0.1:{}", port_.load());

    while (running_.load()) {
        mg_mgr_poll(&mgr, 20);
        dispatchStreams();
    }
    mg_mgr_free(&mgr);
}

void HttpProxy::dispatchStreams() {
    for (auto it = streams_.begin(); it != streams_.end();) {
        struct mg_connection* c = it->first;
        const auto& stream = it->second;
        bool finished = false;
        {
            std::lock_guard<std::mutex> lock(stream->mutex);
            if (!stream->headerSent) {
                if (!stream->headersReady && !stream->finished) {
                    ++it;
                    continue;
                }
                if (stream->status <= 0) stream->status = 502;
                std::string headers;
                headers += "Content-Type: " + stream->contentType + "\r\n";
                headers += "Accept-Ranges: " + stream->acceptRanges + "\r\n";
                if (!stream->contentRange.empty()) {
                    headers += "Content-Range: " + stream->contentRange + "\r\n";
                }
                const bool knownLength = stream->contentLength >= 0;
                if (knownLength) {
                    headers += "Content-Length: " + std::to_string(stream->contentLength) + "\r\n";
                } else {
                    // 长度未知时用 EOF 结束响应，播放器会一直读到断开为止。
                    headers += "Connection: close\r\n";
                }
                headers += "Cache-Control: no-store\r\n";
                mg_printf(c, "HTTP/1.1 %d %s\r\n%s\r\n", stream->status,
                          statusText(stream->status), headers.c_str());
                stream->headerSent = true;
            }
            while (!stream->body.empty()) {
                // 客户端读得慢时先攒着，等发送缓冲消化完再继续。
                if (c->send.len > 256 * 1024) break;
                std::string chunk = std::move(stream->body.front());
                stream->body.pop_front();
                if (!chunk.empty()) mg_send(c, chunk.data(), chunk.size());
            }
            finished = stream->finished;
        }
        if (finished) {
            // 数据发完让 mongoose 关闭连接；is_draining 会把待发内容冲干净再断开。
            c->is_draining = 1;
            it = streams_.erase(it);
            continue;
        }
        ++it;
    }
}

}  // namespace miniapp
