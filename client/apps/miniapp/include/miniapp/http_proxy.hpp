//
// miniapp: 本地 HTTP 代理。
//
// 播放器（libmpv）需要「带自定义 header、透传 Range」的地址时，可以先起这个代理，
// 再把代理地址交给 <video> 播放：
//   http://127.0.0.1:<port>/proxy?url=<encodeURIComponent(target)>&h_<name>=<value>
// 上游请求由 libcurl 在独立线程发出，响应边收边转发，不会把整个文件读进内存。
//

#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

struct mg_connection;

namespace miniapp {

class HttpProxy {
public:
    static HttpProxy& instance();

    /// 启动监听；port=0 时由系统分配。返回实际端口，失败返回 0。
    int start(int port);
    void stop();
    bool running() const { return running_.load(); }
    int port() const { return port_.load(); }

    /// 追加到所有转发请求的 header（如 user-agent / cookie）。
    void setHeaders(const std::map<std::string, std::string>& headers);
    /// 生成代理地址；target 与 headers 都会被 URL 编码。
    std::string proxyUrl(const std::string& target,
                         const std::map<std::string, std::string>& headers);

    HttpProxy(const HttpProxy&) = delete;
    HttpProxy& operator=(const HttpProxy&) = delete;

    /// 单条转发连接的状态；定义在 .cpp 内。
    struct Stream;

private:
    HttpProxy() = default;
    ~HttpProxy();

    static size_t curlWriteBody(char* ptr, size_t size, size_t nmemb, void* userdata);
    static size_t curlWriteHeader(char* buffer, size_t size, size_t nitems, void* userdata);
    void loop();
    void dispatchStreams();

    std::atomic<bool> running_{false};
    std::atomic<int> port_{0};
    std::thread worker_;
    mutable std::mutex mutex_;
    std::map<std::string, std::string> headers_;
    // 只在 poll 线程访问，按连接保存转发状态。
    std::map<mg_connection*, std::shared_ptr<Stream>> streams_;
};

}  // namespace miniapp
