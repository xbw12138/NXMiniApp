//
// miniapp: 长生命周期的 QuickJS 运行环境。
//
// 一个 JsRuntime 对应一个页面实例：持有 JSContext，注入 Page/App/wx/定时器，
// 通过 JsRuntimeHost 把宿主能力（渲染、存储、网络、导航、弹窗）暴露给脚本。
//

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <quickjs.h>

#include "miniapp/json.hpp"

namespace miniapp {

/// WXML 构建期的局部变量（wx:for 的 item/index 等）。
struct EvalLocal {
    std::string name;
    JsonValue value;
};

/// 脚本可调用的宿主能力。
class JsRuntimeHost {
public:
    virtual ~JsRuntimeHost() = default;

    /// setData 之后触发；宿主在合适的时机重建渲染树。
    virtual void onDataChanged() = 0;

    virtual void showToast(const std::string& title, const std::string& icon,
                           int durationMs) = 0;
    virtual void showLoading(const std::string& title) = 0;
    virtual void hideLoading() = 0;
    virtual void showModal(const std::string& title, const std::string& content,
                           bool showCancel,
                           std::function<void(bool confirm)> done) = 0;
    virtual void setNavigationBarTitle(const std::string& title) = 0;

    /// 异步网络请求；done 可能在工作线程被调用。
    /// transportOk=false 表示没拿到任何 HTTP 响应（DNS/连接/超时/TLS 失败）；
    /// 只要拿到了响应（含 4xx/5xx），transportOk 都为 true，由脚本按 status 自行处理。
    using HttpDone = std::function<void(bool transportOk, int status, const std::string& body,
                                       const std::map<std::string, std::string>& headers,
                                       const std::map<std::string, std::string>& cookies,
                                       const std::string& error)>;
    virtual void httpRequest(const std::string& method, const std::string& url,
                             const std::map<std::string, std::string>& headers,
                             const std::string& body, int timeoutMs, HttpDone done) = 0;

    /// SMB 数据源能力。done 可能在工作线程被调用。
    /// result 语义：connect 成功时为会话 id，listFiles 成功时为 JSON 数组字符串。
    using SmbDone = std::function<void(bool ok, const std::string& result,
                                       const std::string& error)>;
    virtual void smbConnect(const std::string& server, const std::string& share,
                            const std::string& user, const std::string& password,
                            const std::string& domain, SmbDone done) {}
    virtual void smbListFiles(const std::string& id, const std::string& path,
                              SmbDone done) {}
    /// 一次递归扫描目录树（原生侧完成遍历），result 为文件数组 JSON。
    /// progress 在工作线程被调用，携带 (已遍历目录数, 已收集文件数)。
    virtual void smbScan(const std::string& id, const std::string& path, int maxDepth,
                         int maxEntries, SmbDone done,
                         std::function<void(int, int)> progress = {}) {}
    /// 取消正在进行的 SMB 扫描（非阻塞）。
    virtual void smbCancelScan() {}
    /// 媒体库增量扫描：复用已有 SMB 会话，按目录 mtime 决定是否重列，结果落盘。
    virtual void mediaScan(const std::string& sourceId, const std::string& smbId,
                           const std::string& root, int maxDepth, int maxFiles, SmbDone done) {}
    /// 读取媒体库一页（JSON 数组），instant 无网络请求。root 需与扫描时一致。
    virtual void mediaLibrary(const std::string& sourceId, const std::string& root, int offset,
                              int limit, SmbDone done) {}
    virtual void smbDisconnect(const std::string& id) {}
    /// 生成本地 HTTP 代理播放地址（同步，不阻塞）。
    virtual std::string smbStreamUrl(const std::string& id, const std::string& path) {
        return {};
    }

    virtual bool navigateTo(const std::string& url) = 0;
    virtual bool navigateBack(int delta) = 0;
    virtual bool redirectTo(const std::string& url) = 0;
    virtual bool reLaunch(const std::string& url) = 0;

    /// wx.miniapp：启动另一个小程序 / 读取最近使用列表。
    /// title 可选，用于"最近使用"展示应用名。
    virtual bool launchMiniApp(const std::string& /*id*/,
                               const std::string& /*title*/ = "") {
        return false;
    }
    virtual JsonValue recentMiniApps() { return JsonValue::array(); }
    /// wx.miniapp.deviceId()：容器持久化的设备标识，用于服务端 UV 统计。
    virtual std::string deviceId() { return {}; }

    virtual JsonValue systemInfo() = 0;
    virtual void vibrateShort() {}

    virtual bool storageGet(const std::string& key, std::string& value) = 0;
    virtual void storageSet(const std::string& key, const std::string& value) = 0;
    virtual void storageRemove(const std::string& key) = 0;
    virtual void storageClear() = 0;
    virtual std::vector<std::string> storageKeys() { return {}; }

    virtual std::string clipboardGet() { return {}; }
    virtual void clipboardSet(const std::string&) {}

    /// wx.createVideoContext 背后的宿主能力。text 用于 addSubtitle 之类的字符串参数。
    virtual bool videoControl(const std::string& id, const std::string& action, double value,
                              const std::string& text = std::string()) {
        return false;
    }

    /// wx.getGamepadState：当前手柄按键与摇杆轴。
    virtual JsonValue gamepadState() { return JsonValue::object(); }

    /// wx.setKeepScreenOn：true 时阻止系统息屏（引用由宿主自己管）。
    virtual void setKeepScreenOn(bool /*on*/) {}
    /// 小程序私有缓存目录，downloadFile 落盘用；空表示不可用。
    virtual std::string cacheDir() { return {}; }

    /// wx.nx.motion.state：六轴体感快照（陀螺仪 / 加速度 / 角度）。
    virtual JsonValue motionState() { return JsonValue::object(); }

    /// wx.nx.rumble.play / stop：自定义 HD 震动波形。
    virtual void rumblePlay(double /*lowFreq*/, double /*highFreq*/, double /*lowAmp*/,
                            double /*highAmp*/, double /*durationMs*/) {}
    virtual void rumbleStop() {}

    /// wx.nx.ir.*：红外相机画面（image）或聚类手部检测（gesture）。
    virtual bool irStart(const std::string& /*mode*/) { return false; }
    virtual void irStop() {}
    virtual JsonValue irState() { return JsonValue::object(); }

    /// wx.nx.nfc.*：NFC / Amiibo 检测与读取。
    virtual bool nfcStart() { return false; }
    virtual void nfcStop() {}
    virtual bool nfcMount() { return false; }
    virtual bool nfcUnmount() { return false; }
    virtual bool nfcWriteAppArea(const std::string& /*hexData*/) { return false; }
    virtual JsonValue nfcState() { return JsonValue::object(); }

    /// wx.createInnerAudioContext 背后的宿主能力。
    virtual bool audioControl(const std::string& id, const std::string& action,
                              double value = 0.0,
                              const std::string& text = std::string()) {
        return false;
    }

    /// wx.nx.storage 的根目录：Switch 上是 SD 卡根，桌面版是用户主目录。
    /// 空串表示不开放外部存储访问。
    virtual std::string externalRoot() { return {}; }

    /// 当前视频的音轨列表：[{ id, lang, title, selected }]。
    virtual JsonValue videoTracks(const std::string& /*id*/) { return JsonValue::array(); }

    /// wx.canvasToTempFilePath：把画布当前内容导出为 PNG。
    /// canvasId 以 "__offscreen_" 开头时导出离屏画布，sourceWidth/Height 为其逻辑尺寸。
    /// done 的第二个参数成功时是临时文件路径，失败时是错误说明。
    virtual void exportCanvas(const std::string& /*canvasId*/, int /*sourceWidth*/,
                              int /*sourceHeight*/, int /*destWidth*/, int /*destHeight*/,
                              std::function<void(bool, const std::string&)> done) {
        if (done) done(false, "canvas export is not supported");
    }

    /// wx.clearAnimation：清掉节点的 animation 属性（id 为空时清全部）。
    virtual void clearAnimations(const std::string& /*id*/) {}
    /// wx.setBackgroundColor：设置页面背景色（下拉回弹区颜色）。
    virtual void setPageBackground(const std::string& /*color*/) {}
    /// wx.getAccountInfoSync：小程序标识与版本。
    virtual JsonValue accountInfo() {
        JsonValue info = JsonValue::object();
        info.setMember("appId", JsonValue::string(""));
        info.setMember("envVersion", JsonValue::string("release"));
        info.setMember("version", JsonValue::string(""));
        return info;
    }

    /// wx.nx.pdf：把 PDF 页面渲染成 PNG，返回临时文件路径。空串表示失败。
    virtual std::string renderPdfPage(const std::string& /*path*/, int /*pageIndex*/,
                                      int /*maxWidth*/, const std::string& /*baseDir*/) {
        return {};
    }
    /// PDF 页数；无法打开时返回 -1。
    virtual int pdfPageCount(const std::string& /*path*/) { return -1; }

    /// wx.nx.debug：隐藏调试面板。
    virtual void toggleDebugPanel() {}
    virtual void setDebugPanelVisible(bool /*visible*/) {}

    /// 音频实例当前状态；宿主不支持时返回空对象。
    virtual JsonValue audioState(const std::string& id) { return JsonValue::object(); }

    /// 页面栈快照（getCurrentPages）：每项 {route, data}，顺序与页面栈一致。
    virtual JsonValue pageStack() { return JsonValue::array(); }

    /// 小程序持久用户目录（wx.env.USER_DATA_PATH 与文件系统沙盒根）。
    virtual std::string userDataDir() { return {}; }

    /// wx.showActionSheet：items 为选项文本，selected 为预选下标（-1 表示不预选），
    /// done 回调返回下标，取消返回 -1。
    virtual void showActionSheet(const std::string& /*title*/,
                                 const std::vector<std::string>& /*items*/,
                                 int /*selected*/,
                                 std::function<void(int)> done) {
        if (done) done(-1);
    }

    /// selector query：返回匹配节点的快照数组（rect/scroll/id/dataset）。
    virtual void queryNodes(const std::string& /*selector*/, bool /*all*/,
                            std::function<void(const JsonValue&)> done) {
        if (done) done(JsonValue::array());
    }

    /// wx.pageScrollTo：滚动页面主滚动容器。
    virtual void pageScrollTo(float /*top*/, int /*durationMs*/) {}
    /// wx.setPreferredFramesPerSecond：希望容器按指定帧率驱动动画。
    virtual void setPreferredFramesPerSecond(int /*fps*/) {}
    /// wx.setNavigationBarColor：更新导航栏配色。
    virtual void setNavigationBarColor(const std::string& /*background*/,
                                       const std::string& /*frontColor*/) {}

    /// wx.previewImage：全屏图片查看器。
    virtual void previewImage(const std::vector<std::string>& /*urls*/,
                              const std::string& /*current*/) {}

    /// wx.chooseImage：返回可选图片路径（宿主受限时返回错误说明）。
    virtual void chooseImage(int /*count*/,
                             std::function<void(const std::vector<std::string>&,
                                                const std::string&)> done) {
        if (done) done({}, "chooseImage is not supported");
    }

    /// wx.getImageInfo：按本地路径/包内相对路径读取图片尺寸与类型。
    virtual JsonValue imageInfo(const std::string& /*src*/, const std::string& /*baseDir*/) {
        return JsonValue::object();
    }

    /// wx.compressImage：返回压缩后的临时文件路径，空串表示失败。
    virtual std::string compressImage(const std::string& /*src*/, int /*quality*/,
                                      const std::string& /*baseDir*/) {
        return {};
    }

    /// 电池信息：{level, isCharging}。
    virtual JsonValue batteryInfo() {
        JsonValue info = JsonValue::object();
        info.setMember("level", JsonValue::number(100));
        info.setMember("isCharging", JsonValue::boolean(true));
        return info;
    }

    /// 屏幕亮度（0..1）。没有硬件背光接口时由宿主做软件遮罩降级。
    virtual void setScreenBrightness(double /*value*/) {}
    virtual double screenBrightness() { return 1.0; }

    /// 内存告警级别（0 正常，15 最严重）。
    virtual int memoryWarningLevel() { return 0; }
    /// 用户按截图键的边沿事件（消费后清除）。
    virtual bool consumeUserCapture() { return false; }
};

/// 页面脚本运行时。
///
/// 线程模型：QuickJS 本身不是线程安全的，所有入口都用内部的递归锁串行化。
/// 约定哪个线程持锁，哪个线程就拥有这次脚本执行：
///   - 定时器 / 网络与 SMB 回调在逻辑线程执行（由宿主通过 setTaskPoster 提供队列）；
///   - 生命周期、事件、{{}} 求值在 UI 线程执行，用 try_lock 超时让帧不被脚本拖住。
class JsRuntime : public std::enable_shared_from_this<JsRuntime> {
public:
    JsRuntime(JsRuntimeHost* host, std::string packageDir, std::string pagePath,
              std::string appSource = "");
    ~JsRuntime();

    JsRuntime(const JsRuntime&) = delete;
    JsRuntime& operator=(const JsRuntime&) = delete;

    /// 逻辑线程的任务投递；为空时任务在调用线程同步执行。
    using TaskPoster = std::function<void(std::function<void()>)>;
    void setTaskPoster(TaskPoster poster);

    /// 把一段脚本调用投递到逻辑线程（持锁执行）。异步宿主回调都走这里。
    void postToScript(std::function<void()> task);

    /// 执行 app.js（如果有）和页面脚本；成功后 page 实例可用。
    bool initialize(const std::string& script, const std::string& filename,
                    std::string& error);

    /// 调用页面生命周期；不存在时返回 false。
    bool callLifecycle(const std::string& name, const JsonValue* query = nullptr);
    /// 带参数派发页面生命周期（onPageScroll / onResize / onTabItemTap 等）。
    bool dispatchLifecycle(const std::string& name, const JsonValue* arg = nullptr);
    /// 触发 App 级前后台事件：app.onShow/onHide 与 wx.onAppShow/onAppHide。
    void dispatchAppEvent(bool show);
    /// 窗口尺寸变化：派发 wx.onWindowResize。
    void dispatchWindowResize(double width, double height);

    /// 调试面板用的一条记录。
    struct DebugEntry {
        double time = 0.0;
        int level = 0;  // 0 log / 1 warn / 2 error
        int kind = 0;   // 0 console / 1 exception / 2 network / 3 system
        std::string text;
    };
    /// 记录一条调试日志（环形缓冲，最多保留 600 条）。
    void appendDebugLog(int level, int kind, const std::string& text);
    /// 取最近 maxEntries 条，按时间从旧到新。
    std::vector<DebugEntry> debugEntries(int maxEntries) const;
    void clearDebugLogs();
    bool hasHandler(const std::string& name) const;
    /// 记录 JSON 结构错误（供文件系统等复用）。
    static JsonValue parseJsonSafe(const std::string& text);

    /// 触发 bindtap/bindchange/bindinput 等事件。
    bool dispatchEvent(const std::string& handler, const std::string& type,
                       const std::map<std::string, std::string>& dataset,
                       const JsonValue& detail);

    /// 派发页面级按键事件 onKeyDown；key 为 up/down/left/right/a/b。
    /// 返回 true 表示页面注册了该事件；consumed 表示脚本返回真值，
    /// 容器应跳过默认的焦点移动 / 确认 / 返回逻辑。
    bool dispatchKey(const std::string& key, bool& consumed);

    /// 页面当前 data 的拷贝。data 由脚本线程更新，UI 线程只能拿快照。
    JsonValue dataCopy() const;
    /// 同上，但只等 timeoutMs 毫秒；脚本正忙时返回 false，调用方下一帧再取。
    bool tryDataCopy(JsonValue& out, int timeoutMs = 2) const;
    /// data 版本号：每次 setData 自增，UI 线程靠它决定要不要取快照。
    std::uint64_t dataVersion() const { return dataVersion_.load(std::memory_order_relaxed); }

    /// 渲染求值会话：把 page.data 这个 JS 对象本身当作作用域原型，
    /// 一次树构建里所有 {{...}} 共用它，不再为每个表达式重建整份 data。
    struct EvalSession {
        JSValue root = JS_UNDEFINED;
        // 会话期间持有脚本锁，由 endEvalSession 释放。
        bool ownsLock = false;
    };
    enum class SessionStatus {
        Ready,        // 拿到会话，可以求值
        Unavailable,  // 没有脚本或没有 data，走降级路径
        Busy,         // 脚本线程正忙，本轮跳过重建
    };
    SessionStatus beginEvalSession(EvalSession& session, int timeoutMs = 2);
    void endEvalSession(EvalSession& session);

    /// 在会话作用域 + locals 中求值 {{...}} 表达式。
    bool evaluate(const std::string& expression, const EvalSession& session,
                  const std::vector<EvalLocal>& locals, JsonValue& out,
                  std::string& error);

    /// 每帧驱动 setTimeout/setInterval。
    void pumpTimers(double nowMilliseconds);

    bool hasPendingTimers() const { return !timers.empty(); }

    /// wx.createCanvasContext 的绘制指令列表（retained mode，宿主每帧回放）。
    struct CanvasCommand {
        std::string kind;
        std::vector<double> nums;
        std::string text;
    };
    struct CanvasState {
        // 正在构建 / 已提交（ctx.draw() 交换）两套指令。
        std::vector<CanvasCommand> commands;
        std::vector<CanvasCommand> frame;

        // 绘制状态（颜色为 0..1 RGBA，alpha 已乘 globalAlpha）。
        float fill[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float stroke[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float lineWidth = 1.0f;
        float fontSize = 10.0f;
        int textAlign = 0;  // 0 left / 1 center / 2 right
        float globalAlpha = 1.0f;

        struct Saved {
            float fill[4];
            float stroke[4];
            float lineWidth;
            float fontSize;
            int textAlign;
            float globalAlpha;
        };
        std::vector<Saved> stack;
    };
    bool canvasSnapshot(const std::string& id, CanvasState& out) const;

private:
    friend struct RuntimeBridge;

    struct Timer {
        int id = 0;
        bool repeat = false;
        double next = 0.0;
        double interval = 0.0;
        JSValue fn = JS_UNDEFINED;
    };

    bool createContext(std::string& error);
    bool evaluateScript(const std::string& source, const std::string& filename,
                        std::string& error);
    bool finishPage(std::string& error);
    bool callJsFunction(JSValue fn, JSValue thisValue, int argc, JSValue* argv,
                        const std::string& what);
    void refreshData();
    void drainJobs();
    std::string exceptionText();
    /// 把脚本异常分发给 wx.onError / wx.onUnhandledRejection 回调。
    void reportScriptError(const std::string& message, bool rejection);
    /// QuickJS 的栈上限绑定在创建 context 的线程栈上，换线程执行前必须刷新，
    /// 否则会误报 "InternalError: stack overflow"。
    void syncStackTop();

    std::string serializeJs(JSValue value, bool* ok);
    /// 把脚本求值结果转成 JsonValue：基本类型直接读取，只有对象/数组才走 JSON 文本。
    bool jsonFromJs(JSValue value, JsonValue& out, std::string& error);
    JSValue valueFromJson(const JsonValue& value);
    JSValue valueFromJsonText(const std::string& text);
    JSValue makeEventValue(const std::string& type,
                           const std::map<std::string, std::string>& dataset,
                           const JsonValue& detail);
    void installGlobals();
    void installWx();

    /// 读取定时器数组中的函数。
    int addTimer(JSValue fn, double delay, bool repeat, double now);
    void removeTimer(int id);
    void clearTimers();
    /// requestAnimationFrame：回调在每帧 tick 时触发一次。
    int addAnimationFrame(JSValue fn);
    void cancelAnimationFrame(int id);
    void pumpAnimationFrames(double nowMilliseconds);
    /// canvas 2D 指令：kind 为操作名，参数从 argv 读取。
    void canvasOp(const std::string& id, const std::string& kind, JSContext* ctx,
                  int argc, JSValueConst* argv);

    /// WebSocket：建立连接、注册回调、发送与关闭。
    int openSocket(const std::string& url);
    void setSocketHandler(int id, const std::string& event, JSValue handler);
    void sendSocket(int id, const std::string& data);
    void closeSocket(int id);
    void pollSockets();

    /// wx.createInnerAudioContext：音频实例的创建、控制与状态回调。
    int createAudioContext();
    void audioAction(int id, const std::string& action, double value = 0.0,
                     const std::string& text = std::string());
    void setAudioHandler(int id, const std::string& event, JSValue handler);
    void pollAudio();
    double audioNumber(int id, const std::string& key) const;
    /// 定期探测网络状态并按需派发 wx.onNetworkStatusChange 回调。
    void pollNetworkStatus(double nowMilliseconds);

    JsRuntimeHost* host = nullptr;
    std::string packageDir;
    std::string pagePath;
    std::string appSource;
    std::string appJsonText;
    std::string appError;

    // 脚本锁：递归是因为 setData 会在持锁期间回调宿主（onDataChanged 等）。
    mutable std::recursive_timed_mutex mutex;
    // 逻辑线程队列；为空表示没有独立线程，任务就地执行。
    TaskPoster poster;
    std::atomic<std::uint64_t> dataVersion_{0};

    JSRuntime* runtime = nullptr;
    JSContext* context = nullptr;
    JSValue page = JS_UNDEFINED;
    JSValue app = JS_UNDEFINED;
    bool pageRegistered = false;
    bool appRegistered = false;

    JsonValue data_;
    std::unordered_map<std::string, JSValue> expressionCache;
    std::vector<Timer> timers;
    int nextTimerId = 1;

    struct AnimationFrame {
        int id = 0;
        JSValue fn = JS_UNDEFINED;
    };
    std::vector<AnimationFrame> animationFrames;
    int nextAnimationFrameId = 1;

    std::map<std::string, CanvasState> canvases;

    // WebSocket 连接与回调。WsClient 定义在 .cpp 中，线程负责网络，回调在主线程触发。
    struct WsClient;
    struct SocketHandlers {
        JSValue onOpen = JS_UNDEFINED;
        JSValue onMessage = JS_UNDEFINED;
        JSValue onError = JS_UNDEFINED;
        JSValue onClose = JS_UNDEFINED;
    };
    std::map<int, std::shared_ptr<WsClient>> sockets;
    std::map<int, SocketHandlers> socketHandlers;
    // wx.onSocketOpen 之类的全局回调：作用于「最近一次 connectSocket」。
    SocketHandlers globalSocketHandlers;
    int defaultSocketId = 0;
    int nextSocketId = 1;

    // 音频实例（wx.createInnerAudioContext）。播放由宿主负责，这里只保存参数
    // 与回调，并在每帧轮询宿主状态派发 play/pause/ended 等事件。
    struct AudioHandlers {
        JSValue onPlay = JS_UNDEFINED;
        JSValue onPause = JS_UNDEFINED;
        JSValue onStop = JS_UNDEFINED;
        JSValue onEnded = JS_UNDEFINED;
        JSValue onCanplay = JS_UNDEFINED;
        JSValue onError = JS_UNDEFINED;
        JSValue onSeeked = JS_UNDEFINED;
        JSValue onTimeUpdate = JS_UNDEFINED;
    };
    struct AudioInstance {
        std::string src;
        bool autoplay = false;
        bool loop = false;
        double volume = 1.0;
        double startTime = 0.0;
        bool destroyed = false;
        bool lastPlaying = false;
        bool lastLoaded = false;
        bool lastEnded = false;
        std::string lastError;
    };
    std::map<int, AudioInstance> audios;
    std::map<int, AudioHandlers> audioHandlers;
    int nextAudioId = 1;
    double lastAudioPoll = 0.0;
    std::vector<JSValue> networkCallbacks;
    std::string lastNetworkType;
    double lastNetworkCheck = 0.0;

    // ---- 扩展接口状态 ----
    struct RequestState {
        std::shared_ptr<std::atomic<bool>> cancelled =
            std::make_shared<std::atomic<bool>>(false);
        JSValue onHeadersReceived = JS_UNDEFINED;
        JSValue success = JS_UNDEFINED;
        JSValue fail = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
    };
    std::map<int, RequestState> requests;
    int nextRequestId = 1;

    struct DownloadState {
        std::shared_ptr<std::atomic<bool>> cancelled =
            std::make_shared<std::atomic<bool>>(false);
        JSValue onProgressUpdate = JS_UNDEFINED;
        JSValue success = JS_UNDEFINED;
        JSValue fail = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
    };
    std::map<int, DownloadState> downloads;
    int nextDownloadId = 1;

    struct UploadState {
        std::shared_ptr<std::atomic<bool>> cancelled =
            std::make_shared<std::atomic<bool>>(false);
        JSValue onProgressUpdate = JS_UNDEFINED;
        JSValue success = JS_UNDEFINED;
        JSValue fail = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
    };
    std::map<int, UploadState> uploads;
    int nextUploadId = 1;

    std::map<int, JSValue> pendingQueries;
    int nextQueryId = 1;

    struct PendingImagePick {
        JSValue success = JS_UNDEFINED;
        JSValue fail = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
    };
    std::map<int, PendingImagePick> imagePicks;
    int nextImagePickId = 1;
    int nextOffscreenId = 1;

    struct WorkerState {
        JSRuntime* runtime = nullptr;
        JSContext* context = nullptr;
        JSValue onMessage = JS_UNDEFINED;
        std::weak_ptr<JsRuntime> owner;
        int id = 0;
        ~WorkerState();
    };
    std::map<int, std::shared_ptr<WorkerState>> workers;
    std::map<int, JSValue> workerHandlers;
    int nextWorkerId = 1;

    std::vector<JSValue> errorCallbacks;
    std::vector<JSValue> rejectionCallbacks;
    std::vector<JSValue> appShowCallbacks;
    std::vector<JSValue> appHideCallbacks;
    std::vector<JSValue> windowResizeCallbacks;
    std::vector<JSValue> themeCallbacks;
    mutable std::mutex debugMutex;
    std::deque<DebugEntry> debugRing;
    std::vector<JSValue> accelCallbacks;
    std::vector<JSValue> gyroCallbacks;
    std::vector<JSValue> captureCallbacks;
    std::vector<JSValue> memoryCallbacks;
    bool accelActive = false;
    double accelInterval = 100.0;
    double lastAccelPoll = 0.0;
    bool gyroActive = false;
    double gyroInterval = 100.0;
    double lastGyroPoll = 0.0;
    double lastMemoryPoll = 0.0;
    double lastCapturePoll = 0.0;
    bool insideErrorHandler = false;
    void pollSensors(double now);

    std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

}  // namespace miniapp
