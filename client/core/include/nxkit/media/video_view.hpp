//
// nxkit: VideoView — wiliwili-style player facade over MPVCore.
//
// Wraps the libmpv singleton (nxkit::MPVCore) behind the same high-level
// interface wiliwili exposes through its VideoView: setUrl / resume / pause /
// stop / seek / setSpeed / setVolume / draw, plus an MpvEvent subscription
// that forwards playback state to user-supplied callbacks.
//
// Miniapp (and other callers) should talk to VideoView, never to MPVCore
// directly — this keeps the mpv dependency contained and matches wiliwili's
// layering (VideoView owns the mpv event subscription, MPVCore is the low
// level handle).
//

#pragma once

#include <borealis/core/event.hpp>
#include <borealis/core/geometry.hpp>
#include <borealis/core/singleton.hpp>

#include <functional>
#include <string>
#include <vector>

#ifdef NXKIT_WITH_MPV
#include "nxkit/media/mpv_core.hpp"
#endif

namespace nxkit {

/// Playback state snapshot pushed to the onState callback.
struct VideoState {
    bool playing = false;
    bool paused = false;
    bool ended = false;
    bool error = false;
    bool loading = false;
    /// 文件已加载完成，元数据（时长/尺寸）可用。对应 loadedmetadata。
    bool metadataLoaded = false;
    /// 正在等待数据（网络缓冲或 seek 中）。对应 waiting。
    bool waiting = false;
    /// 每次 seek 结束自增，宿主据此派发 seekcomplete。
    unsigned seekSerial = 0;
    double currentTime = 0.0;  // seconds
    double duration = 0.0;     // seconds
    std::string errorText;
};

/// wiliwili-style player facade. Owns the MpvEvent subscription; callers
/// register callbacks instead of polling mpv state every frame.
class VideoView : public brls::Singleton<VideoView> {
public:
    using StateCallback = std::function<void(const VideoState&)>;

    VideoView();
    ~VideoView();

    /// Load a new media url. Passing an empty url is a no-op.
    /// `headers` is set as mpv's `http-header-fields` before loading (e.g.
    /// "Cookie: a=b; c=d"). Pass empty to clear.
    /// `extra` holds per-file mpv options (e.g. "start=30" for initial-time,
    /// "audio-file=..."). Must be option=value pairs.
    void setUrl(const std::string& url, const std::string& headers = "",
                const std::string& extra = "");

    /// Attach an external subtitle file to the current media. Works both
    /// before and after the file is loaded (queued until MPV_LOADED).
    void addSubtitle(const std::string& url);
    /// Drop all currently attached external subtitles.
    void clearSubtitles();

    /// 当前媒体的一条音轨。
    struct AudioTrack {
        int id = 0;
        std::string lang;
        std::string title;
        bool selected = false;
    };
    /// 当前媒体的音轨列表；没有加载媒体时为空。
    std::vector<AudioTrack> audioTracks();
    /// 切换音轨（参数为 track-list 里的音轨 id）。
    bool setAudioTrack(int trackId);
    /// Resume playback (no-op if nothing loaded).
    void resume();
    /// Pause playback.
    void pause();
    /// Stop and unload the current media.
    void stop();
    /// Toggle between play and pause.
    void togglePlay();

    /// Seek to an absolute position in seconds.
    void seek(double seconds);
    /// Seek to a relative offset in seconds.
    void seekRelative(double seconds);
    /// Seek to a percentage [0..1].
    void seekPercent(double percent);

    void setSpeed(double speed);
    void setVolume(int64_t volume);
    void setMute(bool mute);
    void setLoop(bool loop);

    /// State queries (cached from the last MpvEvent).
    bool isValid() const;
    bool isPlaying() const;
    bool isPaused() const;
    bool isEnded() const;
    double getPlaybackTime() const;
    double getDuration() const;

    /// Blit the decoded video into the given content-area rect. Must be
    /// called after NanoVG has finished its frame (same constraint as
    /// MPVCore::draw).
    void draw(brls::Rect rect, float alpha = 1.0f);

    /// Register a callback fired on every meaningful state change (play,
    /// pause, ended, error, time update, duration update). Replaces any
    /// previously registered callback.
    void setStateCallback(StateCallback callback);

    /// Last resolved url passed to setUrl.
    const std::string& getUrl() const { return currentUrl; }

private:
    void fireState();

    /// 直出解码器被拒时 mpv 会静默退回软解，4K 会卡到没法看。这里改用
    /// copy-back（同一颗硬件解码器加一次帧拷贝）重开一次；只在一次播放里
    /// 重试一次，成功后的选择在本次运行内保留。
    bool retryWithCopyBack();

    /// 播放期间禁止息屏，停止/结束/析构时放开。
    void holdAwake(bool hold);

    bool awakeHeld = false;
    bool triedCopyBack = false;
    /// 重开流时要原样带上的 per-file mpv 选项。
    std::string currentExtra;

#ifdef NXKIT_WITH_MPV
    void registerMpvEvent();
    void unregisterMpvEvent();
    // 首次触达才真正初始化 MPVCore（桌面转发器内存受限，启动期初始化会崩）。
    MPVCore& mpv();

    MpvEvent::Subscription eventToken;
    bool registered = false;
#endif
    StateCallback stateCallback;
    std::string currentUrl;
    std::vector<std::string> pendingSubtitles;
    VideoState state;
};

}  // namespace nxkit
