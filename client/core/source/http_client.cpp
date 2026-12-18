#include "nxkit/http_client.hpp"

#include <borealis/core/logger.hpp>
#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <thread>

namespace nxkit {

namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

HttpResult fromResponse(const cpr::Response& response) {
    HttpResult result;
    result.status = response.status_code;
    result.body = response.text;

    for (const auto& header : response.header) {
        std::string name = lower(header.first);
        result.headers[name] = header.second;
        if (name == "set-cookie") {
            if (!result.setCookie.empty()) result.setCookie += "; ";
            result.setCookie += header.second;
        }
    }
    for (const auto& cookie : response.cookies) {
        result.cookies[cookie.GetName()] = cookie.GetValue();
    }

    if (response.error) {
        result.transportError = true;
        result.error = response.error.message;
        // curl 的错误缓冲区在某些失败路径（如 multi 接口中断）不会写入文本，
        // 只留错误码，这里兜底把码补上，否则日志/界面上看不到失败原因。
        if (result.error.empty())
            result.error = "curl code " + std::to_string(static_cast<int>(response.error.code));
        return result;
    }

    result.ok = response.status_code >= 200 && response.status_code < 300;
    if (!result.ok) {
        result.error = "HTTP " + std::to_string(response.status_code);
    }
    return result;
}

}  // namespace

std::string mergeCookies(const std::string& existing,
                         const std::map<std::string, std::string>& pairs) {
    std::map<std::string, std::string> merged;
    size_t pos = 0;
    while (pos < existing.size()) {
        size_t end = existing.find("; ", pos);
        if (end == std::string::npos) end = existing.size();
        std::string pair = existing.substr(pos, end - pos);
        size_t eq = pair.find('=');
        if (eq != std::string::npos && eq > 0) merged[pair.substr(0, eq)] = pair.substr(eq + 1);
        pos = end + 2;
    }
    for (const auto& pair : pairs) merged[pair.first] = pair.second;

    std::string out;
    for (const auto& pair : merged) {
        if (!out.empty()) out += "; ";
        out += pair.first + "=" + pair.second;
    }
    return out;
}

nlohmann::json HttpResult::json() const {
    nlohmann::json parsed = nlohmann::json::parse(body, nullptr, false);
    return parsed;
}

namespace {

std::string& defaultCaBundleStorage() {
#ifdef __SWITCH__
    // No system trust store on Switch; use the bundle baked into romfs.
    static std::string path = "romfs:/cacert.pem";
#else
    static std::string path;
#endif
    return path;
}

}  // namespace

const std::string& HttpClient::sharedCaBundle() { return defaultCaBundleStorage(); }

void HttpClient::setDefaultCaBundle(const std::string& path) { defaultCaBundleStorage() = path; }

cpr::SslOptions HttpClient::sslOptions() const {
    cpr::SslOptions options;
    options.verify_host = verifySsl;
    options.verify_peer = verifySsl;
    options.ca_info = caBundlePath();
    return options;
}

void HttpClient::applyCaBundle(cpr::Session& session) {
    std::string path = sharedCaBundle();
    if (path.empty()) return;
    cpr::SslOptions options;
    options.ca_info = path;
    session.SetOption(options);
}

void HttpClient::setBaseUrl(const std::string& url) {
    base = url;
    while (!base.empty() && base.back() == '/') base.pop_back();
}

void HttpClient::setHeader(const std::string& name, const std::string& value) {
    extraHeaders[name] = value;
}

void HttpClient::removeHeader(const std::string& name) { extraHeaders.erase(name); }

void HttpClient::clearHeaders() { extraHeaders.clear(); }

std::map<std::string, std::string>& defaultHeaderStorage() {
    static std::map<std::string, std::string> headers;
    return headers;
}

void HttpClient::setDefaultHeader(const std::string& name, const std::string& value) {
    defaultHeaderStorage()[name] = value;
}

std::string HttpClient::urlFor(const std::string& path) const {
    if (path.empty()) return base;
    if (path.compare(0, 7, "http://") == 0 || path.compare(0, 8, "https://") == 0) return path;
    if (path[0] == '/') return base + path;
    return base + "/" + path;
}

cpr::Header HttpClient::headers() const {
    cpr::Header header;
    for (const auto& entry : defaultHeaderStorage()) header[entry.first] = entry.second;
    for (const auto& entry : extraHeaders) header[entry.first] = entry.second;
    if (!cookieValue.empty()) header["Cookie"] = cookieValue;
    if (!bearer.empty()) header["Authorization"] = "Bearer " + bearer;
    return header;
}

int HttpClient::timeoutFor(int timeout) const { return timeout > 0 ? timeout : timeoutMs; }

cpr::Redirect HttpClient::redirect() const { return cpr::Redirect{followRedirects}; }

cpr::Parameters HttpClient::toParameters(const Query& query) {
    cpr::Parameters parameters;
    for (const auto& pair : query) parameters.Add(cpr::Parameter(pair.first, pair.second));
    return parameters;
}

cpr::Payload HttpClient::toPayload(const Query& form) {
    std::vector<cpr::Pair> pairs;
    pairs.reserve(form.size());
    for (const auto& pair : form) pairs.emplace_back(pair.first, pair.second);
    return cpr::Payload(pairs.begin(), pairs.end());
}

HttpResult HttpClient::get(const std::string& path, const Query& query, int timeout) const {
    cpr::Response response =
        cpr::Get(cpr::Url{urlFor(path)}, toParameters(query), headers(), redirect(), sslOptions(),
                 cpr::Timeout{timeoutFor(timeout)});
    return fromResponse(response);
}

HttpResult HttpClient::post(const std::string& path, const Query& query, const Query& form,
                            int timeout) const {
    cpr::Response response =
        cpr::Post(cpr::Url{urlFor(path)}, toParameters(query), headers(), toPayload(form),
                  redirect(), sslOptions(), cpr::Timeout{timeoutFor(timeout)});
    return fromResponse(response);
}

HttpResult HttpClient::postJson(const std::string& path, const Query& query,
                                const nlohmann::json& body, int timeout) const {
    cpr::Header header = headers();
    header["Content-Type"] = "application/json";

    cpr::Response response =
        cpr::Post(cpr::Url{urlFor(path)}, toParameters(query), header, cpr::Body{body.dump()},
                  redirect(), sslOptions(), cpr::Timeout{timeoutFor(timeout)});
    return fromResponse(response);
}

namespace {

std::string upperText(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return value;
}

size_t curlWriteBody(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t curlWriteHeader(char* buffer, size_t size, size_t nitems, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(buffer, size * nitems);
    return size * nitems;
}

// cpr 这一版没有 CustomRequest，WebDAV 的 PROPFIND / MKCOL / MOVE / COPY
// 走 cpr 会被降级成 GET，所以这里直接用 libcurl 把方法名原样发出去。
HttpResult performCustomMethod(const std::string& verb, const std::string& url,
                               const std::string& body, const cpr::Header& headers,
                               bool verifySsl, bool followRedirects,
                               const std::string& caBundle, int timeoutMs) {
    HttpResult result;
    CURL* curl = curl_easy_init();
    if (!curl) {
        result.transportError = true;
        result.error = "curl init failed";
        return result;
    }
    std::string responseBody;
    std::string rawHeaders;
    struct curl_slist* list = nullptr;
    for (const auto& entry : headers) {
        if (entry.first.empty()) continue;
        list = curl_slist_append(list, (entry.first + ": " + entry.second).c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, verb.c_str());
    if (list) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list);
    if (!body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curlWriteBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, curlWriteHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &rawHeaders);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, followRedirects ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeoutMs));
    if (verifySsl) {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        if (!caBundle.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, caBundle.c_str());
    } else {
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    const CURLcode code = curl_easy_perform(curl);
    if (code == CURLE_OK) {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        result.status = status;
        result.ok = status >= 200 && status < 300;
        result.body = std::move(responseBody);
        size_t pos = 0;
        while (pos < rawHeaders.size()) {
            const size_t end = rawHeaders.find("\r\n", pos);
            const std::string line =
                rawHeaders.substr(pos, end == std::string::npos ? std::string::npos
                                                                : end - pos);
            pos = end == std::string::npos ? rawHeaders.size() : end + 2;
            const size_t colon = line.find(':');
            if (colon == std::string::npos || colon == 0) continue;
            const std::string name = lower(line.substr(0, colon));
            std::string value = line.substr(colon + 1);
            while (!value.empty() && value[0] == ' ') value.erase(value.begin());
            result.headers[name] = value;
            if (name == "set-cookie") {
                if (!result.setCookie.empty()) result.setCookie += "; ";
                result.setCookie += value;
                const size_t semi = value.find(';');
                const std::string pair = value.substr(0, semi);
                const size_t equal = pair.find('=');
                if (equal != std::string::npos) {
                    result.cookies[pair.substr(0, equal)] = pair.substr(equal + 1);
                }
            }
        }
    } else {
        result.transportError = true;
        result.error = curl_easy_strerror(code);
    }
    if (list) curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return result;
}

}  // namespace

HttpResult HttpClient::request(const std::string& method, const std::string& path,
                               const std::string& body, const std::string& contentType,
                               int timeout) const {
    const std::string verb = upperText(method);
    cpr::Session session;
    session.SetUrl(cpr::Url{urlFor(path)});
    cpr::Header header = headers();
    if (!contentType.empty()) header["Content-Type"] = contentType;
    session.SetHeader(header);
    session.SetRedirect(redirect());
    session.SetSslOptions(sslOptions());
    session.SetTimeout(cpr::Timeout{timeoutFor(timeout)});
    if (!body.empty() && verb != "GET" && verb != "HEAD") session.SetBody(cpr::Body{body});

    cpr::Response response;
    if (verb == "POST") {
        response = session.Post();
    } else if (verb == "PUT") {
        response = session.Put();
    } else if (verb == "DELETE") {
        response = session.Delete();
    } else if (verb == "PATCH") {
        response = session.Patch();
    } else if (verb == "HEAD") {
        response = session.Head();
    } else if (verb == "OPTIONS") {
        response = session.Options();
    } else if (verb == "GET" || verb.empty()) {
        response = session.Get();
    } else {
        return performCustomMethod(verb, urlFor(path), body, header, verifySsl,
                                   followRedirects, caBundlePath(), timeoutFor(timeout));
    }
    return fromResponse(response);
}

void HttpClient::requestAsync(const std::string& method, const std::string& path,
                              const std::string& body, const std::string& contentType,
                              std::function<void(const HttpResult&)> callback,
                              int timeout) const {
    const std::string verb = upperText(method);
    auto session = std::make_shared<cpr::Session>();
    session->SetUrl(cpr::Url{urlFor(path)});
    cpr::Header header = headers();
    if (!contentType.empty()) header["Content-Type"] = contentType;
    session->SetHeader(header);
    session->SetRedirect(redirect());
    session->SetSslOptions(sslOptions());
    session->SetTimeout(cpr::Timeout{timeoutFor(timeout)});
    if (!body.empty() && verb != "GET" && verb != "HEAD") session->SetBody(cpr::Body{body});

    auto then = [callback](const cpr::Response& response) {
        callback(fromResponse(response));
    };
    if (verb == "POST") {
        session->PostCallback(then);
    } else if (verb == "PUT") {
        session->PutCallback(then);
    } else if (verb == "DELETE") {
        session->DeleteCallback(then);
    } else if (verb == "PATCH") {
        session->PatchCallback(then);
    } else if (verb == "HEAD") {
        session->HeadCallback(then);
    } else if (verb == "OPTIONS") {
        session->OptionsCallback(then);
    } else if (verb == "GET" || verb.empty()) {
        session->GetCallback(then);
    } else {
        // PROPFIND / MKCOL / MOVE / COPY 等：在独立线程里用 libcurl 发送。
        const std::string url = urlFor(path);
        const int effectiveTimeout = timeoutFor(timeout);
        const bool verify = verifySsl;
        const bool follow = followRedirects;
        const std::string ca = caBundlePath();
        const cpr::Header captured = header;
        std::thread([verb, url, body, captured, verify, follow, ca, effectiveTimeout,
                     callback]() {
            HttpResult result = performCustomMethod(verb, url, body, captured, verify, follow,
                                                    ca, effectiveTimeout);
            if (result.transportError) {
                brls::Logger::error("miniapp httpRequest {} {} transport error: {}", verb, url,
                                    result.error);
            } else if (!result.ok) {
                brls::Logger::warning("miniapp httpRequest {} {} status={}", verb, url,
                                      static_cast<int>(result.status));
            }
            callback(result);
        }).detach();
    }
}

void HttpClient::getAsync(const std::string& path, const Query& query,
                          std::function<void(const HttpResult&)> callback, int timeout) const {
    cpr::GetCallback([callback](const cpr::Response& response) { callback(fromResponse(response)); },
                     cpr::Url{urlFor(path)}, toParameters(query), headers(), redirect(), sslOptions(),
                     cpr::Timeout{timeoutFor(timeout)});
}

void HttpClient::postAsync(const std::string& path, const Query& query, const Query& form,
                           std::function<void(const HttpResult&)> callback, int timeout) const {
    cpr::PostCallback([callback](const cpr::Response& response) { callback(fromResponse(response)); },
                      cpr::Url{urlFor(path)}, toParameters(query), headers(), toPayload(form),
                      redirect(), sslOptions(), cpr::Timeout{timeoutFor(timeout)});
}

void HttpClient::postJsonAsync(const std::string& path, const Query& query,
                               const nlohmann::json& body,
                               std::function<void(const HttpResult&)> callback, int timeout) const {
    cpr::Header header = headers();
    header["Content-Type"] = "application/json";

    cpr::PostCallback([callback](const cpr::Response& response) { callback(fromResponse(response)); },
                      cpr::Url{urlFor(path)}, toParameters(query), header, cpr::Body{body.dump()},
                      redirect(), sslOptions(), cpr::Timeout{timeoutFor(timeout)});
}

}  // namespace nxkit
