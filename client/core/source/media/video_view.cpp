//
// nxkit: VideoView implementation — wiliwili-style player facade over MPVCore.
//

#include "nxkit/media/video_view.hpp"

#ifdef NXKIT_WITH_MPV
#include <mpv/client.h>
#endif

#include <borealis/core/application.hpp>
#include <borealis/core/logger.hpp>
#include <borealis/core/platform.hpp>

#include <nlohmann/json.hpp>

namespace nxkit {

VideoView::VideoView() {
    // 注意：这里不能调 registerMpvEvent()。MPVCore 单例一旦触达就会做
    // mpv_initialize（内置脚本加载等大量分配），而桌面转发器（NSP）启动的
    // 进程内存池比 hbmenu 小，启动期初始化会直接崩在 malloc。
    // 因此 MPV 改为首次真正播放（mpv()）时才初始化。
}

#ifdef NXKIT_WITH_MPV
MPVCore& VideoView::mpv() {
    auto& core = MPVCore::instance();
    registerMpvEvent();
    return core;
}
#endif

VideoView::~VideoView() {
#ifdef NXKIT_WITH_MPV
    holdAwake(false);
    unregisterMpvEvent();
#endif
}

void VideoView::holdAwake(bool hold) {
#ifdef NXKIT_WITH_MPV
    if (awakeHeld == hold) return;
    awakeHeld = hold;
    if (auto* platform = brls::Application::getPlatform()) {
        platform->disableScreenDimming(hold, "video playback", "nxminiapp");
    }
#else
    (void)hold;
#endif
}

bool VideoView::retryWithCopyBack() {
#if defined(NXKIT_WITH_MPV) && defined(__SWITCH__)
    auto& core = MPVCore::instance();
    // 用户显式选了软解，或者已经在 copy-back 上，都不该再重开。
    if (MPVCore::PLAYER_HWDEC_METHOD == "no" ||
        MPVCore::PLAYER_HWDEC_METHOD == "nvtegra-copy")
        return false;
    const std::string current = core.getString("hwdec-current");
    if (!current.empty() && current != "no") return false;
    brls::Logger::warning(
        "VideoView: hwdec '{}' fell back to software, retry copy-back",
        MPVCore::PLAYER_HWDEC_METHOD);
    MPVCore::PLAYER_HWDEC_METHOD = "nvtegra-copy";
    core.command_async("set", "hwdec", "nvtegra-copy");
    core.setUrl(currentUrl, currentExtra, "replace");
    return true;
#else
    return false;
#endif
}

void VideoView::setUrl(const std::string& url, const std::string& headers,
                       const std::string& extra) {
    currentUrl = url;
#ifdef NXKIT_WITH_MPV
    if (url.empty()) return;
    currentExtra = extra;
    triedCopyBack = false;
    state = VideoState{};
    state.loading = true;
    state.waiting = true;
    pendingSubtitles.clear();
    fireState();
    // http-header-fields 必须通过全局 set 设置，不能走 loadfile 的 per-file 选项
    // （mpv 会把选项串按 option=value 解析，破坏 Cookie 等含 =/; 的值）。
    auto& core = mpv();
    if (!core.isValid()) {
        // 懒初始化失败（多为内存不足）：转成页面上的错误，不要拖垮整个容器。
        state.error = true;
        state.errorText = "视频播放器初始化失败（内存不足）";
        state.loading = false;
        state.waiting = false;
        fireState();
        return;
    }
    core.setHttpHeaders(headers);
    core.setUrl(url, extra, "replace");
    // 起播就压住息屏：小程序里的视频经常放着放着就没人按手柄了。
    holdAwake(true);
#else
    (void)url;
    (void)headers;
    (void)extra;
    state = VideoState{};
    state.error = true;
    state.errorText = "当前构建未启用视频播放";
    fireState();
#endif
}

void VideoView::addSubtitle(const std::string& url) {
    if (url.empty()) return;
#ifdef NXKIT_WITH_MPV
    if (state.metadataLoaded) {
        mpv().command_async("sub-add", url, "select");
    } else {
        pendingSubtitles.push_back(url);
    }
#else
    (void)url;
#endif
}

void VideoView::clearSubtitles() {
    pendingSubtitles.clear();
#ifdef NXKIT_WITH_MPV
    if (registered) mpv().command_async("sub-remove", "all");
#endif
}

std::vector<VideoView::AudioTrack> VideoView::audioTracks() {
    std::vector<AudioTrack> tracks;
#ifdef NXKIT_WITH_MPV
    if (!registered) return tracks;
    // mpv 的 track-list 是 node 属性，用 property_string 读出来就是 JSON。
    const std::string text = mpv().getString("track-list");
    if (text.empty()) return tracks;
    nlohmann::json list = nlohmann::json::parse(text, nullptr, false);
    if (list.is_discarded() || !list.is_array()) return tracks;
    for (const auto& item : list) {
        if (!item.is_object()) continue;
        if (item.value("type", std::string()) != "audio") continue;
        AudioTrack track;
        track.id = item.value("id", 0);
        track.lang = item.value("lang", std::string());
        track.title = item.value("title", std::string());
        track.selected = item.value("selected", false);
        tracks.push_back(std::move(track));
    }
#endif
    return tracks;
}

bool VideoView::setAudioTrack(int trackId) {
#ifdef NXKIT_WITH_MPV
    if (!registered) return false;
    mpv().command_async("set", "aid", trackId);
    return true;
#else
    (void)trackId;
    return false;
#endif
}

void VideoView::resume() {
#ifdef NXKIT_WITH_MPV
    mpv().resume();
#endif
}

void VideoView::pause() {
#ifdef NXKIT_WITH_MPV
    if (registered) mpv().pause();
#endif
}

void VideoView::stop() {
#ifdef NXKIT_WITH_MPV
    // 未初始化过 MPV 时不要在这里触发初始化：退出流程也会调 stop()，
    // 为了停止一个从没播放过的视频而去初始化 mpv 会白吃一大块内存。
    if (registered) mpv().stop();
    holdAwake(false);
#endif
    state.ended = false;
    state.playing = false;
    state.paused = false;
    state.currentTime = 0.0;
    fireState();
}

void VideoView::togglePlay() {
#ifdef NXKIT_WITH_MPV
    auto& core = mpv();
    if (core.isPaused()) {
        core.resume();
    } else {
        core.pause();
    }
#endif
}

void VideoView::seek(double seconds) {
#ifdef NXKIT_WITH_MPV
    mpv().seek(static_cast<int64_t>(seconds));
#endif
}

void VideoView::seekRelative(double seconds) {
#ifdef NXKIT_WITH_MPV
    mpv().seekRelative(static_cast<int64_t>(seconds));
#endif
}

void VideoView::seekPercent(double percent) {
#ifdef NXKIT_WITH_MPV
    mpv().seekPercent(percent);
#endif
}

void VideoView::setSpeed(double speed) {
#ifdef NXKIT_WITH_MPV
    mpv().setSpeed(speed);
#endif
}

void VideoView::setVolume(int64_t volume) {
#ifdef NXKIT_WITH_MPV
    mpv().setVolume(volume);
#endif
}

void VideoView::setMute(bool mute) {
#ifdef NXKIT_WITH_MPV
    mpv().command_async("set", "mute", mute ? "yes" : "no");
#endif
}

void VideoView::setLoop(bool loop) {
#ifdef NXKIT_WITH_MPV
    mpv().command_async("set", "loop-file", loop ? "inf" : "no");
#endif
}

bool VideoView::isValid() const {
#ifdef NXKIT_WITH_MPV
    // MPV 是懒初始化的，播放前 registered 仍为 false，但构建本身支持播放。
    // 只有初始化过且确实没拿到 mpv 上下文，才算不可用。
    return !registered || MPVCore::instance().isValid();
#else
    return false;
#endif
}

bool VideoView::isPlaying() const { return state.playing; }

bool VideoView::isPaused() const { return state.paused; }

bool VideoView::isEnded() const { return state.ended; }

double VideoView::getPlaybackTime() const { return state.currentTime; }

double VideoView::getDuration() const { return state.duration; }

void VideoView::draw(brls::Rect rect, float alpha) {
#ifdef NXKIT_WITH_MPV
    // 从未播放过视频时不要为了画空白区域而初始化 MPV。
    if (registered) mpv().draw(rect, alpha);
#else
    (void)rect;
    (void)alpha;
#endif
}

void VideoView::setStateCallback(StateCallback callback) {
    stateCallback = std::move(callback);
}

void VideoView::fireState() {
    if (stateCallback) stateCallback(state);
}

#ifdef NXKIT_WITH_MPV

void VideoView::registerMpvEvent() {
    if (registered) return;
    registered = true;

    eventToken = MPVCore::instance().getEvent()->subscribe(
        [this](MpvEventEnum event) {
            auto& mpv = MPVCore::instance();
            switch (event) {
                case MpvEventEnum::MPV_LOADED:
                    state.loading = false;
                    state.waiting = false;
                    state.metadataLoaded = true;
                    state.error = false;
                    state.errorText.clear();
                    state.duration = static_cast<double>(mpv.duration);
                    // 文件加载前登记的 external 字幕此时才能挂上。
                    for (const auto& subtitle : pendingSubtitles) {
                        mpv.command_async("sub-add", subtitle, "select");
                    }
                    pendingSubtitles.clear();
                    // 直出解码器被系统拒绝时 mpv 不会报错，只是悄悄用 CPU 解；
                    // 这里读到软解就改用 copy-back 重开，避免 4K 卡死。
                    if (!triedCopyBack && MPVCore::HARDWARE_DEC &&
                        retryWithCopyBack()) {
                        triedCopyBack = true;
                        state.metadataLoaded = false;
                        state.loading = true;
                        state.waiting = true;
                    }
                    break;
                case MpvEventEnum::MPV_RESUME:
                    state.playing = true;
                    state.paused = false;
                    state.ended = false;
                    state.loading = false;
                    break;
                case MpvEventEnum::MPV_PAUSE:
                    state.playing = false;
                    state.paused = true;
                    break;
                case MpvEventEnum::MPV_STOP:
                    state.playing = false;
                    state.paused = false;
                    // stop 不是播完：切集/重置时把 ended 留着会让页面误判成
                    // 上一段播完而自动跳下一集。
                    state.ended = false;
                    state.loading = false;
                    state.waiting = false;
                    break;
                case MpvEventEnum::LOADING_START:
                    state.loading = true;
                    state.waiting = true;
                    break;
                case MpvEventEnum::LOADING_END:
                    state.loading = false;
                    state.waiting = false;
                    break;
                case MpvEventEnum::MPV_SEEK_END:
                    state.waiting = false;
                    state.seekSerial += 1;
                    break;
                case MpvEventEnum::UPDATE_DURATION:
                    state.duration = static_cast<double>(mpv.duration);
                    break;
                case MpvEventEnum::UPDATE_PROGRESS:
                    state.currentTime = mpv.getPlaybackTime();
                    state.duration = static_cast<double>(mpv.duration);
                    break;
                case MpvEventEnum::END_OF_FILE:
                    state.playing = false;
                    state.paused = false;
                    state.ended = true;
                    state.currentTime = state.duration;
                    break;
                case MpvEventEnum::MPV_FILE_ERROR: {
                    const int code = MPVCore::instance().mpv_error_code;
                    std::string detail = "视频加载失败";
                    switch (code) {
                        case MPV_ERROR_LOADING_FAILED:
                            detail = "视频加载失败（格式不支持、编码不受支持或网络中断）";
                            break;
                        case MPV_ERROR_UNSUPPORTED:
                            detail = "视频格式或编码不受支持";
                            break;
                        case MPV_ERROR_NOMEM:
                            detail = "内存不足，播放器无法解码此视频";
                            break;
                        case MPV_ERROR_INVALID_PARAMETER:
                            detail = "视频参数无效";
                            break;
                        default: break;
                    }
                    const char* reason = mpv_error_string(code);
                    state.error = true;
                    state.errorText = detail + " [mpv " + std::to_string(code) + ": " +
                                      (reason ? reason : "unknown") + "]";
                    state.playing = false;
                    state.loading = false;
                    // 播放失败就放掉常亮，别让一个报错页面把屏幕一直点着。
                    holdAwake(false);
                    brls::Logger::error("VideoView: playback failed: {} [mpv {}: {}]",
                                        detail, code, reason ? reason : "unknown");
                    break;
                }
                default:
                    return;  // no state change worth firing
            }
            fireState();
        });
}

void VideoView::unregisterMpvEvent() {
    if (!registered) return;
    registered = false;
    MPVCore::instance().getEvent()->unsubscribe(eventToken);
}

#endif  // NXKIT_WITH_MPV

}  // namespace nxkit
