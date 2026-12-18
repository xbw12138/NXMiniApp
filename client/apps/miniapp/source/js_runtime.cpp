//
// miniapp: 长生命周期 QuickJS 运行时实现。
//

#include "miniapp/js_runtime.hpp"
#include "miniapp/http_proxy.hpp"

#include <quickjs.h>
#include <mongoose.h>
#include <zlib.h>

#include <borealis/core/application.hpp>
#include <borealis/core/logger.hpp>
#include <borealis/core/thread.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <sys/statvfs.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

namespace miniapp {

struct RuntimeBridge;

namespace {

const char* kHelperScript = R"JS(
(function (g) {
  function isPlain(v) {
    return v && typeof v === 'object' && Object.prototype.toString.call(v) === '[object Object]';
  }
  g.__nx_merge = function (target, patch) {
    if (!patch || typeof patch !== 'object') return target;
    for (var key in patch) {
      if (!Object.prototype.hasOwnProperty.call(patch, key)) continue;
      var value = patch[key];
      if (key.indexOf('.') >= 0) {
        var parts = key.split('.');
        var obj = target;
        for (var i = 0; i < parts.length - 1; i++) {
          if (!isPlain(obj[parts[i]])) obj[parts[i]] = {};
          obj = obj[parts[i]];
        }
        obj[parts[parts.length - 1]] = value;
      } else if (isPlain(value) && isPlain(target[key])) {
        g.__nx_merge(target[key], value);
      } else {
        target[key] = value;
      }
    }
    return target;
  };
  g.__nx_parse = function (text) {
    if (typeof text !== 'string' || text === '') return '';
    try { return JSON.parse(text); } catch (e) { return text; }
  };
  g.__nx_next_tick = function (fn) { if (typeof fn === 'function') setTimeout(fn, 0); };
  // wx.createInnerAudioContext 的 JS 外壳：属性/方法转发到原生 __nx_audio_*。
  g.__nx_make_audio = function (id) {
    var ctx = {
      _id: id, _paused: true, _src: '', _volume: 1,
      _autoplay: false, _loop: false, _startTime: 0
    };
    function apply(key, value) {
      try { __nx_audio_action(id, key, value); } catch (e) {}
    }
    Object.defineProperties(ctx, {
      src: {
        enumerable: true,
        get: function () { return ctx._src; },
        set: function (v) { ctx._src = v == null ? '' : String(v); apply('src', ctx._src); }
      },
      autoplay: {
        enumerable: true,
        get: function () { return ctx._autoplay; },
        set: function (v) { ctx._autoplay = !!v; apply('autoplay', ctx._autoplay ? 1 : 0); }
      },
      loop: {
        enumerable: true,
        get: function () { return ctx._loop; },
        set: function (v) { ctx._loop = !!v; apply('loop', ctx._loop ? 1 : 0); }
      },
      volume: {
        enumerable: true,
        get: function () { return ctx._volume; },
        set: function (v) { ctx._volume = typeof v === 'number' ? v : 1; apply('volume', ctx._volume); }
      },
      startTime: {
        enumerable: true,
        get: function () { return ctx._startTime; },
        set: function (v) { ctx._startTime = Number(v) || 0; }
      },
      duration: { get: function () { return __nx_audio_number(id, 'duration'); } },
      currentTime: {
        get: function () { return __nx_audio_number(id, 'currentTime'); },
        set: function (v) { apply('seek', Number(v) || 0); }
      },
      paused: { get: function () { return ctx._paused; } }
    });
    ctx.play = function () { ctx._paused = false; apply('play', ctx._startTime); };
    ctx.pause = function () { ctx._paused = true; apply('pause', 0); };
    ctx.stop = function () { ctx._paused = true; apply('stop', 0); };
    ctx.seek = function (t) { apply('seek', Number(t) || 0); };
    ctx.destroy = function () { apply('destroy', 0); };
    function listen(name) {
      return function (fn) { try { __nx_audio_on(id, name, fn); } catch (e) {} return ctx; };
    }
    function unlisten(name) {
      return function () { try { __nx_audio_on(id, name, null); } catch (e) {} return ctx; };
    }
    var events = ['play', 'pause', 'stop', 'ended', 'canplay', 'error', 'seeked', 'timeupdate'];
    for (var i = 0; i < events.length; i++) {
      var name = events[i];
      var cap = name.charAt(0).toUpperCase() + name.slice(1);
      ctx['on' + cap] = listen(name);
      ctx['off' + cap] = unlisten(name);
    }
    return ctx;
  };
  // FileSystemManager 的 Stats 对象：数值字段 + 三个判断方法。
  g.__nx_make_stats = function (isFile, isDir, isSymlink, size, mtime) {
    var stats = {
      size: Number(size) || 0,
      mode: isDir ? 16877 : 33188,
      lastAccessedTime: Number(mtime) || 0,
      lastModifiedTime: Number(mtime) || 0,
      isFile: function () { return !!isFile; },
      isDirectory: function () { return !!isDir; },
      isSymbolicLink: function () { return !!isSymlink; }
    };
    return stats;
  };
  // wx.createAnimation：纯 JS 静态动画描述，渲染层读取 animation 属性做插值。
  g.__nx_make_animation = function (opt) {
    opt = opt || {};
    var defaultDuration = opt.duration != null ? Number(opt.duration) : 400;
    var defaultTiming = opt.timingFunction || 'linear';
    var defaultDelay = opt.delay != null ? Number(opt.delay) : 0;
    var stack = [];
    var current = [];
    var api = {};
    function add(type, args) {
      current.push({ type: type, args: args });
      return api;
    }
    function method(name) {
      return function () {
        return add(name, Array.prototype.slice.call(arguments).map(Number));
      };
    }
    var names = ['opacity', 'translate', 'translateX', 'translateY', 'translateZ',
                 'translate3d', 'scale', 'scaleX', 'scaleY', 'scaleZ', 'scale3d',
                 'rotate', 'rotateX', 'rotateY', 'rotateZ', 'rotate3d',
                 'skew', 'skewX', 'skewY', 'matrix', 'matrix3d'];
    for (var i = 0; i < names.length; i++) api[names[i]] = method(names[i]);
    var colorNames = ['backgroundColor', 'color', 'borderColor'];
    for (var j = 0; j < colorNames.length; j++) {
      (function (name) {
        api[name] = function (value) { current.push({ type: name, args: [String(value)] }); return api; };
      })(colorNames[j]);
    }
    var sizeNames = ['width', 'height', 'left', 'top', 'right', 'bottom'];
    for (var k = 0; k < sizeNames.length; k++) {
      (function (name) {
        api[name] = function (value) {
          current.push({ type: name, args: [Number(value) || 0] });
          return api;
        };
      })(sizeNames[k]);
    }
    api.step = function (cfg) {
      cfg = cfg || {};
      stack.push({
        animates: current,
        option: {
          transformOrigin: cfg.transformOrigin || opt.transformOrigin || '50% 50% 0',
          transition: {
            duration: cfg.duration != null ? Number(cfg.duration) : defaultDuration,
            timingFunction: cfg.timingFunction || defaultTiming,
            delay: cfg.delay != null ? Number(cfg.delay) : defaultDelay
          }
        }
      });
      current = [];
      return api;
    };
    api.export = function () {
      if (current.length) api.step({});
      var actions = [];
      for (var s = 0; s < stack.length; s++) {
        var step = stack[s];
        var animates = [];
        for (var a = 0; a < step.animates.length; a++) {
          animates.push({ type: step.animates[a].type, args: step.animates[a].args.slice() });
        }
        actions.push({
          animates: animates,
          option: {
            transformOrigin: step.option.transformOrigin,
            transition: {
              duration: step.option.transition.duration,
              timingFunction: step.option.transition.timingFunction,
              delay: step.option.transition.delay
            }
          }
        });
      }
      return { actions: actions };
    };
    return api;
  };
  // createSelectorQuery：基于原生节点查询 __nx_query_selector 的顺序执行外壳。
  function mergeFieldNames(a, b) {
    if (!a) return b;
    if (a.indexOf(b) < 0) return a + ',' + b;
    return a;
  }
  function pickRect(src) {
    if (!src) return null;
    return {
      id: src.id || '', dataset: src.dataset || {},
      left: src.left || 0, top: src.top || 0, right: src.right || 0, bottom: src.bottom || 0,
      width: src.width || 0, height: src.height || 0
    };
  }
  function pickScroll(src) {
    if (!src) return null;
    return {
      id: src.id || '', dataset: src.dataset || {},
      scrollTop: src.scrollTop || 0, scrollLeft: src.scrollLeft || 0
    };
  }
  function pickFields(src, fields) {
    if (!src) return null;
    var out = {};
    if (!fields) return pickRect(src);
    if (fields.id) out.id = src.id || '';
    if (fields.dataset) out.dataset = src.dataset || {};
    if (fields.rect || fields.size) {
      out.left = src.left || 0; out.top = src.top || 0;
      out.right = src.right || 0; out.bottom = src.bottom || 0;
      out.width = src.width || 0; out.height = src.height || 0;
    }
    if (fields.scrollOffset) {
      out.scrollTop = src.scrollTop || 0; out.scrollLeft = src.scrollLeft || 0;
    }
    if (fields.node) out.node = out;
    if (fields.size) out.name = src.name || '';
    return out;
  }
  g.__nx_make_query = function () {
    var tasks = [];
    function makeNode(item) {
      var node = {};
      node.boundingClientRect = function (cb) {
        item.fields = mergeFieldNames(item.fields, 'rect');
        item.cbs.push({ kind: 'rect', fn: cb });
        return node;
      };
      node.scrollOffset = function (cb) {
        item.fields = mergeFieldNames(item.fields, 'scroll');
        item.cbs.push({ kind: 'scroll', fn: cb });
        return node;
      };
      node.fields = function (fields, cb) {
        item.fields = mergeFieldNames(item.fields, 'all');
        item.cbs.push({ kind: 'fields', fn: cb, fields: fields || {} });
        return node;
      };
      node.node = function (cb) {
        item.fields = mergeFieldNames(item.fields, 'all');
        item.cbs.push({ kind: 'fields', fn: cb, fields: { id: true, dataset: true, rect: true, size: true, scrollOffset: true } });
        return node;
      };
      node.context = function () { return node; };
      return node;
    }
    var query = {
      in: function () { return query; },
      select: function (selector) {
        var item = { selector: String(selector || ''), all: false, fields: '', cbs: [] };
        tasks.push(item);
        return makeNode(item);
      },
      selectAll: function (selector) {
        var item = { selector: String(selector || ''), all: true, fields: '', cbs: [] };
        tasks.push(item);
        return makeNode(item);
      },
      selectViewport: function () {
        var item = { selector: '__viewport__', all: false, fields: 'rect', cbs: [] };
        tasks.push(item);
        return makeNode(item);
      },
      exec: function (cb) {
        var index = 0;
        function next() {
          if (index >= tasks.length) {
            if (typeof cb === 'function') cb();
            return;
          }
          var item = tasks[index++];
          __nx_query_selector(item.selector, !!item.all, function (list) {
            list = list || [];
            var single = list.length ? list[0] : null;
            for (var c = 0; c < item.cbs.length; c++) {
              var entry = item.cbs[c];
              if (typeof entry.fn !== 'function') continue;
              if (item.all) {
                var arr = [];
                for (var i = 0; i < list.length; i++) {
                  if (entry.kind === 'rect') arr.push(pickRect(list[i]));
                  else if (entry.kind === 'scroll') arr.push(pickScroll(list[i]));
                  else arr.push(pickFields(list[i], entry.fields));
                }
                entry.fn.call(query, arr);
              } else {
                if (entry.kind === 'rect') entry.fn.call(query, pickRect(single));
                else if (entry.kind === 'scroll') entry.fn.call(query, pickScroll(single));
                else entry.fn.call(query, pickFields(single, entry.fields));
              }
            }
            next();
          });
        }
        next();
        return query;
      }
    };
    return query;
  };
  // wx.createIntersectionObserver：用 selector 查询轮询实现，回调字段与微信一致。
  g.__nx_make_intersection_observer = function (opt) {
    opt = opt || {};
    var thresholds = opt.thresholds == null ? [0] : opt.thresholds;
    if (!Array.isArray(thresholds)) thresholds = [Number(thresholds) || 0];
    var relative = null;
    var targets = [];
    var timer = null;
    var lastTick = 0;
    function doCheck() {
      if (typeof wx === 'undefined' || !wx.createSelectorQuery) return;
      var q = wx.createSelectorQuery();
      if (relative) q.select(relative).boundingClientRect();
      for (var i = 0; i < targets.length; i++) {
        q.select(targets[i].selector).boundingClientRect();
      }
      q.exec(function (res) {
        res = res || [];
        var base = relative ? res[0] : null;
        var offset = relative ? 1 : 0;
        if (!base && typeof wx.getWindowInfo === 'function') {
          var info = wx.getWindowInfo() || {};
          base = { left: 0, top: 0, width: info.windowWidth || 1280, height: info.windowHeight || 720 };
          if (base.width && !base.right) {
            base.right = base.width; base.bottom = base.height;
          }
        }
        if (!base) return;
        var baseRect = { id: '', dataset: {}, left: base.left || 0, top: base.top || 0,
                         right: base.right || 0, bottom: base.bottom || 0,
                         width: base.width || 0, height: base.height || 0 };
        for (var i = 0; i < targets.length; i++) {
          var target = targets[i];
          var rect = pickRect(res[i + offset]);
          var ratio = 0;
          var inter = null;
          if (rect && rect.width > 0 && rect.height > 0) {
            var left = Math.max(rect.left, baseRect.left);
            var top = Math.max(rect.top, baseRect.top);
            var right = Math.min(rect.right, baseRect.right);
            var bottom = Math.min(rect.bottom, baseRect.bottom);
            var w = Math.max(0, right - left);
            var h = Math.max(0, bottom - top);
            inter = { left: left, top: top, right: right, bottom: bottom, width: w, height: h };
            ratio = (w * h) / (rect.width * rect.height);
            if (ratio > 1) ratio = 1;
          }
          var prev = target.ratio;
          var crossed = false;
          if (prev === null) {
            crossed = true;
          } else if (Math.abs(ratio - prev) > 1e-6) {
            for (var t = 0; t < thresholds.length; t++) {
              var th = thresholds[t];
              if ((prev < th && ratio >= th) || (prev > th && ratio <= th)) {
                crossed = true;
                break;
              }
            }
          }
          if (crossed) {
            target.ratio = ratio;
            if (typeof target.fn === 'function') {
              try {
                target.fn({
                  id: rect ? rect.id : '',
                  dataset: rect ? rect.dataset : {},
                  intersectionRatio: ratio,
                  intersectionRect: inter || { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0 },
                  boundingClientRect: rect || { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0 },
                  relativeRect: baseRect,
                  time: Date.now()
                });
              } catch (e) {}
            }
          } else if (target.ratio !== null) {
            target.ratio = ratio;
          }
        }
      });
    }
    var observer = {
      relativeTo: function (selector, margins) { relative = String(selector || ''); return observer; },
      relativeToViewport: function (margins) { relative = null; return observer; },
      observe: function (selector, cb) {
        targets.push({ selector: String(selector || ''), fn: cb, ratio: null });
        if (!timer) {
          timer = setInterval(doCheck, 100);
          setTimeout(doCheck, 0);
        }
        return observer;
      },
      disconnect: function () {
        if (timer) { clearInterval(timer); timer = null; }
        targets = [];
      }
    };
    return observer;
  };
  // wx.getBackgroundAudioManager：复用内部音频上下文，全局单例。
  g.__nx_make_bgm = function () {
    if (g.__nx_bgm) return g.__nx_bgm;
    var ctx = null;
    function ensure() {
      if (!ctx) {
        ctx = (typeof wx !== 'undefined' && wx.createInnerAudioContext)
          ? wx.createInnerAudioContext()
          : null;
      }
      return ctx;
    }
    var bgm = {
      _src: '', title: '', epname: '', singer: '', coverImgUrl: '', startTime: 0, loop: false,
      protocol: 'http'
    };
    Object.defineProperty(bgm, 'src', {
      enumerable: true,
      get: function () { return bgm._src; },
      set: function (v) {
        bgm._src = v == null ? '' : String(v);
        var c = ensure();
        if (!c) return;
        c.src = bgm._src;
        if (bgm._src) { try { c.play(); } catch (e) {} }
      }
    });
    Object.defineProperty(bgm, 'duration', { get: function () { var c = ensure(); return c ? c.duration : 0; } });
    Object.defineProperty(bgm, 'currentTime', {
      get: function () { var c = ensure(); return c ? c.currentTime : 0; },
      set: function (v) { var c = ensure(); if (c) c.seek(Number(v) || 0); }
    });
    Object.defineProperty(bgm, 'paused', { get: function () { var c = ensure(); return c ? c.paused : true; } });
    bgm.play = function () { var c = ensure(); if (c) c.play(); };
    bgm.pause = function () { var c = ensure(); if (c) c.pause(); };
    bgm.stop = function () { var c = ensure(); if (c) c.stop(); };
    bgm.seek = function (t) { var c = ensure(); if (c) c.seek(Number(t) || 0); };
    var events = ['Play', 'Pause', 'Stop', 'Ended', 'Canplay', 'Error', 'Seeked', 'TimeUpdate'];
    function wrap(base) {
      bgm['on' + base] = function (fn) {
        var c = ensure();
        if (c && typeof c['on' + base] === 'function') {
          c['on' + base](function () { if (typeof fn === 'function') fn({}); });
        }
        return bgm;
      };
      bgm['off' + base] = function () {
        var c = ensure();
        if (c && typeof c['off' + base] === 'function') c['off' + base]();
        return bgm;
      };
    }
    for (var i = 0; i < events.length; i++) wrap(events[i]);
    bgm.onNext = function () { return bgm; };
    bgm.onPrev = function () { return bgm; };
    g.__nx_bgm = bgm;
    return bgm;
  };
  // wx.createMediaQueryObserver：按窗口尺寸轮询匹配媒体查询。
  g.__nx_make_media_query = function () {
    var targets = [];
    var timer = null;
    function check() {
      var info = (typeof wx !== 'undefined' && wx.getWindowInfo) ? (wx.getWindowInfo() || {}) : {};
      var w = info.windowWidth || 0;
      var h = info.windowHeight || 0;
      var key = w + 'x' + h;
      for (var i = 0; i < targets.length; i++) {
        var t = targets[i];
        if (t.last === key) continue;
        t.last = key;
        var d = t.descriptor || {};
        var matches = true;
        if (d.minWidth != null && w < d.minWidth) matches = false;
        if (d.maxWidth != null && w > d.maxWidth) matches = false;
        if (d.minHeight != null && h < d.minHeight) matches = false;
        if (d.maxHeight != null && h > d.maxHeight) matches = false;
        if (d.orientation && w && h) {
          var o = w >= h ? 'landscape' : 'portrait';
          if (d.orientation !== o) matches = false;
        }
        if (typeof t.fn === 'function') t.fn({ matches: matches });
      }
    }
    var observer = {
      observe: function (descriptor, cb) {
        targets.push({ descriptor: descriptor || {}, fn: cb, last: '' });
        if (!timer) timer = setInterval(check, 200);
        setTimeout(check, 0);
        return observer;
      },
      disconnect: function () {
        if (timer) { clearInterval(timer); timer = null; }
        targets = [];
      }
    };
    return observer;
  };
})(this);
)JS";

double nowMilliseconds() {
    using namespace std::chrono;
    return duration_cast<duration<double, std::milli>>(
               steady_clock::now().time_since_epoch())
        .count();
}

std::string toStd(JSContext* ctx, JSValueConst value) {
    const char* text = JS_ToCString(ctx, value);
    std::string result = text ? text : "";
    if (text) JS_FreeCString(ctx, text);
    return result;
}

double numberArg(JSContext* ctx, JSValueConst value, double fallback = 0.0) {
    double result = fallback;
    if (!JS_IsUndefined(value)) JS_ToFloat64(ctx, &result, value);
    return result;
}

bool boolArg(JSContext* ctx, JSValueConst value, bool fallback = false) {
    if (JS_IsUndefined(value) || JS_IsNull(value)) return fallback;
    int result = JS_ToBool(ctx, value);
    return result < 0 ? fallback : (result != 0);
}

std::string urlEncode(const std::string& text) {
    std::string out;
    for (char c : text) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(c);
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            char buffer[4];
            std::snprintf(buffer, sizeof(buffer), "%%%02X", uc);
            out += buffer;
        }
    }
    return out;
}

std::string scalarText(const JsonValue& value) {
    switch (value.type()) {
        case JsonValue::Type::String: return value.asString();
        case JsonValue::Type::Bool: return value.asBool() ? "true" : "false";
        case JsonValue::Type::Number: {
            std::ostringstream stream;
            stream.precision(15);
            stream << value.asNumber();
            return stream.str();
        }
        default: return "";
    }
}

std::string makeQuery(const JsonValue& data) {
    std::string query;
    if (!data.isObject()) return query;
    for (const auto& entry : data.asObject()) {
        const std::string part = urlEncode(entry.first) + "=" + urlEncode(scalarText(entry.second));
        if (!query.empty()) query.push_back('&');
        query += part;
    }
    return query;
}

JSValue makeStringMap(JSContext* ctx, const std::map<std::string, std::string>& values) {
    JSValue object = JS_NewObject(ctx);
    for (const auto& entry : values) {
        JS_SetPropertyStr(ctx, object, entry.first.c_str(),
                          JS_NewString(ctx, entry.second.c_str()));
    }
    return object;
}

/// 微信网络类型：wifi / ethernet / none。Switch 上以太网优先于 Wi-Fi。
std::string detectNetworkType() {
#ifdef __SWITCH__
    auto* platform = brls::Application::getPlatform();
    if (!platform) return "wifi";
    if (platform->hasEthernetConnection()) return "ethernet";
    if (platform->hasWirelessConnection()) return "wifi";
    return "none";
#else
    return "wifi";
#endif
}

}  // namespace

struct JsRuntime::WsClient {
    struct Event {
        std::string type;
        std::string data;
        std::string error;
    };

    mg_mgr manager{};
    mg_connection* connection = nullptr;
    std::thread worker;
    std::mutex mutex;
    std::deque<Event> events;
    std::deque<std::string> outgoing;
    std::atomic<bool> running{true};

    static void onEvent(mg_connection*, int event, void* eventData, void* fnData) {
        auto* self = static_cast<WsClient*>(fnData);
        if (!self) return;
        if (event == MG_EV_WS_OPEN) {
            self->push({"open", "", ""});
        } else if (event == MG_EV_WS_MSG) {
            auto* message = static_cast<mg_ws_message*>(eventData);
            self->push({"message", std::string(message->data.ptr, message->data.len), ""});
        } else if (event == MG_EV_ERROR) {
            self->push({"error", "", static_cast<const char*>(eventData)});
        } else if (event == MG_EV_CLOSE) {
            self->push({"close", "", ""});
            self->running = false;
        }
    }

    void push(Event event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(std::move(event));
    }

    void start(const std::string& url) {
        worker = std::thread([this, url]() {
            mg_mgr_init(&manager);
            connection = mg_ws_connect(&manager, url.c_str(), onEvent, this, "%s", "");
            if (!connection) push({"error", "", "连接失败"});
            while (running) {
                if (connection) {
                    std::deque<std::string> pending;
                    {
                        std::lock_guard<std::mutex> lock(mutex);
                        pending.swap(outgoing);
                    }
                    for (const auto& message : pending) {
                        mg_ws_send(connection, message.data(), message.size(), WEBSOCKET_OP_TEXT);
                    }
                }
                mg_mgr_poll(&manager, 50);
            }
            if (connection) connection = nullptr;
            mg_mgr_free(&manager);
        });
    }

    void send(const std::string& data) {
        std::lock_guard<std::mutex> lock(mutex);
        outgoing.push_back(data);
    }

    void stop() {
        running = false;
        if (worker.joinable()) worker.join();
    }

    ~WsClient() { stop(); }
};

JsRuntime::WorkerState::~WorkerState() {
    if (context) {
        if (!JS_IsUndefined(onMessage)) JS_FreeValue(context, onMessage);
        JS_FreeContext(context);
        context = nullptr;
    }
    if (runtime) {
        JS_FreeRuntime(runtime);
        runtime = nullptr;
    }
}

namespace {

struct SandboxRoots {
    std::string user;
    std::string cache;
    std::string package;
};

std::string fsNormalize(const std::string& path) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(path, ec);
    if (ec) p = std::filesystem::path(path);
    std::string text = p.lexically_normal().generic_string();
    while (text.size() > 1 && text.back() == '/') text.pop_back();
    return text;
}

bool fsWithin(const std::string& root, const std::string& path) {
    if (root.empty() || path.empty()) return false;
    if (path == root) return true;
    if (path.size() <= root.size()) return false;
    return path.compare(0, root.size(), root) == 0 && path[root.size()] == '/';
}

SandboxRoots makeSandboxRoots(JsRuntimeHost* host, const std::string& packageDir) {
    SandboxRoots roots;
    if (host) {
        roots.user = host->userDataDir();
        roots.cache = host->cacheDir();
    }
    if (!roots.user.empty()) roots.user = fsNormalize(roots.user);
    if (!roots.cache.empty()) roots.cache = fsNormalize(roots.cache);
    if (!packageDir.empty()) roots.package = fsNormalize(packageDir);
    return roots;
}

bool resolveSandboxPath(const SandboxRoots& roots, std::string raw, bool write,
                        std::string& resolved, std::string& error) {
    if (raw.empty()) {
        error = "empty path";
        return false;
    }
    if (raw.rfind("wxfile://usr", 0) == 0) {
        raw = roots.user + raw.substr(12);
    } else if (raw.rfind("wxfile://", 0) == 0) {
        std::string rest = raw.substr(9);
        while (!rest.empty() && rest.front() == '/') rest.erase(rest.begin());
        raw = (roots.cache.empty() ? roots.user : roots.cache) + "/" + rest;
    }
    std::filesystem::path p(raw);
    if (p.is_relative()) p = std::filesystem::path(roots.user) / p;
    const std::string norm = fsNormalize(p.string());
    const bool inUser = fsWithin(roots.user, norm);
    const bool inCache = fsWithin(roots.cache, norm);
    const bool inPackage = fsWithin(roots.package, norm);
    if (!inUser && !inCache && !inPackage) {
        error = "permission denied";
        return false;
    }
    if (write && inPackage) {
        error = "permission denied";
        return false;
    }
    resolved = norm;
    return true;
}

bool readFileBytes(const std::string& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

// 分片读取：position < 0 表示从文件头开始，length < 0 表示读到末尾。
// 分片上传、分段下载、大文件增量哈希都依赖它，不能一次性把整文件读进内存。
bool readFileRange(const std::string& path, long long position, long long length,
                   std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    if (position > 0) file.seekg(position, std::ios::beg);
    if (!file) return false;
    if (length >= 0) {
        out.resize(static_cast<size_t>(length));
        if (length > 0) file.read(&out[0], length);
        out.resize(static_cast<size_t>(file.gcount()));
    } else {
        out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    return true;
}

// 分片写入：position >= 0 时写到指定偏移（不截断其余内容），
// position < 0 时 append=false 覆盖整个文件、append=true 追加到末尾。
bool writeFileRange(const std::string& path, const char* data, size_t size,
                    long long position, bool append) {
    if (append) {
        std::ofstream file(path, std::ios::binary | std::ios::app);
        if (!file) return false;
        if (size) file.write(data, static_cast<std::streamsize>(size));
        return static_cast<bool>(file);
    }
    if (position >= 0) {
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            std::ofstream create(path, std::ios::binary | std::ios::trunc);
            if (!create) return false;
        }
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        if (!file) return false;
        file.seekp(position, std::ios::beg);
        if (!file) return false;
        if (size) file.write(data, static_cast<std::streamsize>(size));
        return static_cast<bool>(file);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    if (size) file.write(data, static_cast<std::streamsize>(size));
    return static_cast<bool>(file);
}

bool truncateFile(const std::string& path, long long length) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        std::ofstream create(path, std::ios::binary | std::ios::trunc);
        if (!create) return false;
    }
    std::filesystem::resize_file(path, static_cast<std::uintmax_t>(std::max(0LL, length)), ec);
    return !ec;
}

bool writeFileBytes(const std::string& path, const char* data, size_t size, bool append) {
    std::ofstream file(path, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!file) return false;
    if (size) file.write(data, static_cast<std::streamsize>(size));
    return static_cast<bool>(file);
}

double fileMtimeMs(const std::string& path) {
    std::error_code ec;
    auto ft = std::filesystem::last_write_time(path, ec);
    if (ec) return 0.0;
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ft - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
    return static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   sctp.time_since_epoch())
                                   .count());
}

std::string dirNameOf(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// ---- 解压：zip（store/deflate）与 tar（可选 gzip） ----
// 微信的 fs.unzip 只处理 zip，这里额外认 tar/tar.gz，方便网盘下载的归档直接展开。

bool inflateStream(const uint8_t* src, size_t srcSize, int windowBits, std::string& out,
                   std::string& error) {
    z_stream stream{};
    if (inflateInit2(&stream, windowBits) != Z_OK) {
        error = "inflate init failed";
        return false;
    }
    stream.next_in = const_cast<Bytef*>(src);
    stream.avail_in = static_cast<uInt>(srcSize);
    out.clear();
    std::vector<char> buffer(64 * 1024);
    int ret = Z_OK;
    while (true) {
        stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
        stream.avail_out = static_cast<uInt>(buffer.size());
        ret = inflate(&stream, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&stream);
            error = "inflate failed";
            return false;
        }
        out.append(buffer.data(), buffer.size() - stream.avail_out);
        if (ret == Z_STREAM_END) break;
        if (stream.avail_in == 0 && stream.avail_out == buffer.size()) break;
    }
    inflateEnd(&stream);
    return true;
}

uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool safeArchiveTarget(const std::string& destDir, const std::string& name, std::string& out) {
    if (name.empty()) return false;
    if (name[0] == '/' || name.find("..") != std::string::npos) return false;
    const std::string root = fsNormalize(destDir);
    out = fsNormalize(root + "/" + name);
    return out == root || fsWithin(root, out);
}

bool writeExtractedFile(const std::string& path, const void* data, size_t size) {
    const auto parent = std::filesystem::path(path).parent_path();
    std::error_code ec;
    if (!parent.empty()) std::filesystem::create_directories(parent, ec);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    if (size) file.write(static_cast<const char*>(data), size);
    return static_cast<bool>(file);
}

bool extractTarBuffer(const std::string& buffer, const std::string& destDir, std::string& error) {
    size_t offset = 0;
    size_t extracted = 0;
    while (offset + 512 <= buffer.size()) {
        const char* header = buffer.data() + offset;
        bool empty = true;
        for (int i = 0; i < 512; ++i) {
            if (header[i] != 0) {
                empty = false;
                break;
            }
        }
        if (empty) break;
        std::string name(header, strnlen(header, 100));
        const std::string prefix(header + 345, strnlen(header + 345, 155));
        if (!prefix.empty()) name = prefix + "/" + name;
        char sizeText[13] = {0};
        std::memcpy(sizeText, header + 124, 12);
        const long long size = std::strtoll(sizeText, nullptr, 8);
        const char type = header[156];
        offset += 512;
        if (offset > buffer.size()) break;

        std::string target;
        if (!safeArchiveTarget(destDir, name, target)) {
            error = "unsafe entry " + name;
            return false;
        }
        if (type == '5' || (!name.empty() && name.back() == '/')) {
            std::error_code ec;
            std::filesystem::create_directories(target, ec);
        } else if (type == '0' || type == 0) {
            const size_t available =
                offset >= buffer.size() ? 0 : std::min<size_t>(static_cast<size_t>(size),
                                                               buffer.size() - offset);
            if (!writeExtractedFile(target, buffer.data() + offset, available)) {
                error = "cannot write " + name;
                return false;
            }
            ++extracted;
        }
        offset += static_cast<size_t>(((size + 511) / 512) * 512);
    }
    if (extracted == 0 && !error.empty()) return false;
    return true;
}

bool extractZipBuffer(const std::string& buffer, const std::string& destDir,
                      std::string& error) {
    if (buffer.size() < 22) {
        error = "not a zip archive";
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(buffer.data());
    // 从尾部向前找 End of Central Directory（注释最长 64KB）。
    size_t eocd = std::string::npos;
    const size_t searchStart = buffer.size() > 65557 ? buffer.size() - 65557 : 0;
    for (size_t i = buffer.size() - 22 + 1; i-- > searchStart;) {
        if (readU32(bytes + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd == std::string::npos) {
        error = "zip end of central directory not found";
        return false;
    }
    const uint16_t entryCount = readU16(bytes + eocd + 10);
    const uint32_t centralOffset = readU32(bytes + eocd + 16);
    if (centralOffset >= buffer.size()) {
        error = "zip central directory out of range";
        return false;
    }
    size_t cursor = centralOffset;
    size_t extracted = 0;
    for (uint16_t i = 0; i < entryCount; ++i) {
        if (cursor + 46 > buffer.size()) break;
        if (readU32(bytes + cursor) != 0x02014b50) break;
        const uint16_t method = readU16(bytes + cursor + 10);
        const uint32_t compressedSize = readU32(bytes + cursor + 20);
        const uint32_t uncompressedSize = readU32(bytes + cursor + 24);
        const uint16_t nameLength = readU16(bytes + cursor + 28);
        const uint16_t extraLength = readU16(bytes + cursor + 30);
        const uint16_t commentLength = readU16(bytes + cursor + 32);
        const uint32_t localOffset = readU32(bytes + cursor + 42);
        if (cursor + 46 + nameLength > buffer.size()) break;
        const std::string name(buffer.data() + cursor + 46, nameLength);
        cursor += 46 + nameLength + extraLength + commentLength;

        std::string target;
        if (!safeArchiveTarget(destDir, name, target)) {
            error = "unsafe entry " + name;
            return false;
        }
        if (!name.empty() && name.back() == '/') {
            std::error_code ec;
            std::filesystem::create_directories(target, ec);
            continue;
        }
        if (localOffset + 30 > buffer.size()) continue;
        if (readU32(bytes + localOffset) != 0x04034b50) continue;
        const uint16_t localNameLength = readU16(bytes + localOffset + 26);
        const uint16_t localExtraLength = readU16(bytes + localOffset + 28);
        const size_t dataStart = localOffset + 30 + localNameLength + localExtraLength;
        if (dataStart > buffer.size()) continue;
        const size_t available =
            std::min<size_t>(compressedSize, buffer.size() - dataStart);

        if (method == 0) {
            if (!writeExtractedFile(target, buffer.data() + dataStart, available)) {
                error = "cannot write " + name;
                return false;
            }
        } else if (method == 8) {
            std::string inflated;
            if (!inflateStream(bytes + dataStart, available, -MAX_WBITS, inflated, error)) {
                error = name + ": " + error;
                return false;
            }
            if (!writeExtractedFile(target, inflated.data(), inflated.size())) {
                error = "cannot write " + name;
                return false;
            }
        } else {
            error = "unsupported compression method " + std::to_string(method);
            return false;
        }
        (void)uncompressedSize;
        ++extracted;
    }
    if (extracted == 0 && entryCount > 0 && !error.empty()) return false;
    return true;
}

bool extractArchiveTo(const std::string& archivePath, const std::string& destDir,
                      std::string& error) {
    std::string archive;
    if (!readFileBytes(archivePath, archive)) {
        error = "cannot read archive";
        return false;
    }
    if (archive.size() < 4) {
        error = "archive too small";
        return false;
    }
    const auto* bytes = reinterpret_cast<const uint8_t*>(archive.data());
    if (bytes[0] == 'P' && bytes[1] == 'K' && bytes[2] == 3 && bytes[3] == 4) {
        return extractZipBuffer(archive, destDir, error);
    }
    if (bytes[0] == 0x1f && bytes[1] == 0x8b) {
        std::string inflated;
        if (!inflateStream(bytes, archive.size(), 15 + 16, inflated, error)) return false;
        return extractTarBuffer(inflated, destDir, error);
    }
    return extractTarBuffer(archive, destDir, error);
}

}  // namespace

struct RuntimeBridge {
    static JsRuntime* self(JSContext* ctx) {
        return static_cast<JsRuntime*>(JS_GetContextOpaque(ctx));
    }

    static void logException(JsRuntime* runtime, const std::string& where) {
        if (!runtime || !runtime->context) return;
        const std::string text = runtime->exceptionText();
        (void)where;
        runtime->reportScriptError(text, false);
    }

    static void invoke(JsRuntime* runtime, JSValue fn, JSValue thisValue, int argc,
                       JSValue* argv) {
        if (!runtime || !runtime->context) return;
        if (!JS_IsFunction(runtime->context, fn)) return;
        JSValue result = JS_Call(runtime->context, fn, thisValue, argc, argv);
        if (JS_IsException(result)) logException(runtime, "callback");
        JS_FreeValue(runtime->context, result);
        runtime->drainJobs();
    }

    // ---------------- 全局对象 ----------------

    static JSValue jsPage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0) return JS_UNDEFINED;
        if (runtime->pageRegistered) JS_FreeValue(ctx, runtime->page);
        runtime->page = JS_DupValue(ctx, argv[0]);
        runtime->pageRegistered = true;
        return JS_UNDEFINED;
    }

    static JSValue jsApp(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0) return JS_UNDEFINED;
        if (runtime->appRegistered) JS_FreeValue(ctx, runtime->app);
        runtime->app = JS_DupValue(ctx, argv[0]);
        runtime->appRegistered = true;
        return JS_UNDEFINED;
    }

    static JSValue jsComponent(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        // 自定义组件暂不在渲染管线中实例化，保留接口避免脚本报错。
        return JS_UNDEFINED;
    }

    static JSValue jsGetApp(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->appRegistered) return JS_DupValue(ctx, runtime->app);
        return JS_NewObject(ctx);
    }

    static JSValue jsGetCurrentPages(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewArray(ctx);
        JsonValue stack = runtime->host->pageStack();
        JSValue array = JS_NewArray(ctx);
        if (!stack.isArray()) return array;
        const auto& items = stack.asArray();
        bool hasCurrent = false;
        for (size_t i = 0; i < items.size(); ++i) {
            const JsonValue& entry = items[i];
            const JsonValue* route = entry.find("route");
            const JsonValue* data = entry.find("data");
            const std::string routeText =
                route && route->isString() ? route->asString() : std::string();
            JSValue pageObj = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, pageObj, "route",
                              JS_NewString(ctx, routeText.c_str()));
            JS_SetPropertyStr(ctx, pageObj, "__route__",
                              JS_NewString(ctx, routeText.c_str()));
            JSValue dataValue = data ? runtime->valueFromJson(*data) : JS_NewObject(ctx);
            if (routeText == runtime->pagePath) {
                hasCurrent = true;
                if (i + 1 == items.size()) {
                    JS_FreeValue(ctx, dataValue);
                    dataValue = runtime->valueFromJson(runtime->dataCopy());
                }
            }
            JS_SetPropertyStr(ctx, pageObj, "data", dataValue);
            JS_SetPropertyStr(ctx, pageObj, "options", JS_NewObject(ctx));
            JS_SetPropertyUint32(ctx, array, static_cast<uint32_t>(i), pageObj);
        }
        // onLoad 阶段页面还没被宿主压栈，getCurrentPages 也需要包含当前页。
        if (!hasCurrent) {
            JSValue pageObj = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, pageObj, "route",
                              JS_NewString(ctx, runtime->pagePath.c_str()));
            JS_SetPropertyStr(ctx, pageObj, "__route__",
                              JS_NewString(ctx, runtime->pagePath.c_str()));
            JS_SetPropertyStr(ctx, pageObj, "data",
                              runtime->valueFromJson(runtime->dataCopy()));
            JS_SetPropertyStr(ctx, pageObj, "options", JS_NewObject(ctx));
            JS_SetPropertyUint32(ctx, array, static_cast<uint32_t>(items.size()), pageObj);
        }
        return array;
    }

    static JSValue jsSetData(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->pageRegistered) return JS_UNDEFINED;

        JSValue global = JS_GetGlobalObject(ctx);
        JSValue merge = JS_GetPropertyStr(ctx, global, "__nx_merge");
        JSValue pageData = JS_GetPropertyStr(ctx, runtime->page, "data");
        JSValue args[2] = {pageData, argc > 0 ? argv[0] : JS_UNDEFINED};
        JSValue merged = JS_Call(ctx, merge, JS_UNDEFINED, 2, args);
        if (JS_IsException(merged)) logException(runtime, "setData");
        JS_FreeValue(ctx, merged);
        JS_FreeValue(ctx, pageData);
        JS_FreeValue(ctx, merge);
        JS_FreeValue(ctx, global);

        runtime->refreshData();

        if (argc > 1 && JS_IsFunction(ctx, argv[1])) {
            invoke(runtime, argv[1], runtime->page, 0, nullptr);
        }
        if (runtime->host) runtime->host->onDataChanged();
        return JS_UNDEFINED;
    }

    static JSValue jsConsole(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                             int, JSValue* data) {
        std::string text;
        for (int i = 0; i < argc; ++i) {
            if (i) text += " ";
            text += toStd(ctx, argv[i]);
        }
        const int level =
            (data && JS_IsNumber(data[0])) ? static_cast<int>(numberArg(ctx, data[0], 0.0)) : 0;
        if (level >= 2) {
            brls::Logger::error("miniapp console: {}", text);
        } else if (level == 1) {
            brls::Logger::warning("miniapp console: {}", text);
        } else {
            brls::Logger::info("miniapp console: {}", text);
        }
        JsRuntime* runtime = self(ctx);
        if (runtime) runtime->appendDebugLog(level, 0, text);
        return JS_UNDEFINED;
    }

    // ---------------- 定时器 ----------------

    static JSValue jsSetTimeout(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsFunction(ctx, argv[0])) return JS_UNDEFINED;
        const double delay = argc > 1 ? numberArg(ctx, argv[1]) : 0.0;
        return JS_NewInt32(ctx, runtime->addTimer(argv[0], delay, false, nowMilliseconds()));
    }

    static JSValue jsSetInterval(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsFunction(ctx, argv[0])) return JS_UNDEFINED;
        const double delay = argc > 1 ? numberArg(ctx, argv[1]) : 0.0;
        return JS_NewInt32(ctx, runtime->addTimer(argv[0], delay, true, nowMilliseconds()));
    }

    static JSValue jsClearTimer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && argc > 0) {
            int id = 0;
            JS_ToInt32(ctx, &id, argv[0]);
            runtime->removeTimer(id);
        }
        return JS_UNDEFINED;
    }

    // ---------------- wx ----------------

    static JSValue wxShowToast(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host && argc > 0 && JS_IsObject(argv[0])) {
            JSValue title = JS_GetPropertyStr(ctx, argv[0], "title");
            JSValue icon = JS_GetPropertyStr(ctx, argv[0], "icon");
            JSValue duration = JS_GetPropertyStr(ctx, argv[0], "duration");
            runtime->host->showToast(toStd(ctx, title), toStd(ctx, icon),
                                     static_cast<int>(numberArg(ctx, duration, 1500)));
            JS_FreeValue(ctx, title);
            JS_FreeValue(ctx, icon);
            JS_FreeValue(ctx, duration);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxShowLoading(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) {
            std::string title = "加载中";
            if (argc > 0 && JS_IsObject(argv[0])) {
                JSValue value = JS_GetPropertyStr(ctx, argv[0], "title");
                title = toStd(ctx, value);
                JS_FreeValue(ctx, value);
            }
            runtime->host->showLoading(title);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxHideLoading(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->hideLoading();
        return JS_UNDEFINED;
    }

    static JSValue wxShowModal(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue title = JS_GetPropertyStr(ctx, argv[0], "title");
        JSValue content = JS_GetPropertyStr(ctx, argv[0], "content");
        JSValue showCancel = JS_GetPropertyStr(ctx, argv[0], "showCancel");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue completeDup = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                           : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->showModal(
            toStd(ctx, title), toStd(ctx, content),
            boolArg(ctx, showCancel, true),
            [runtime, weak, rtWeak, successDup, completeDup](bool confirm) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, completeDup, confirm]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (JS_IsFunction(ctx, successDup)) {
                        JSValue result = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, result, "confirm",
                                          JS_NewBool(ctx, confirm));
                        JS_SetPropertyStr(ctx, result, "cancel",
                                          JS_NewBool(ctx, !confirm));
                        invoke(runtime, successDup, runtime->page, 1, &result);
                        JS_FreeValue(ctx, result);
                    }
                    invoke(runtime, completeDup, runtime->page, 0, nullptr);
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, completeDup);
                });
            });
        JS_FreeValue(ctx, title);
        JS_FreeValue(ctx, content);
        JS_FreeValue(ctx, showCancel);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxSetNavigationBarTitle(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host && argc > 0 && JS_IsObject(argv[0])) {
            JSValue title = JS_GetPropertyStr(ctx, argv[0], "title");
            runtime->host->setNavigationBarTitle(toStd(ctx, title));
            JS_FreeValue(ctx, title);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxGetSystemInfoSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->systemInfo());
    }

    static JSValue wxGetSystemInfo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        if (runtime->host) {
            JSValue info = runtime->valueFromJson(runtime->host->systemInfo());
            invoke(runtime, success, runtime->page, 1, &info);
            invoke(runtime, complete, runtime->page, 1, &info);
            JS_FreeValue(ctx, info);
        }
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetNetworkType(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string type = detectNetworkType();
        runtime->lastNetworkType = type;
        JSValue result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "networkType", JS_NewString(ctx, type.c_str()));
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxOnNetworkStatusChange(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsFunction(ctx, argv[0])) return JS_UNDEFINED;
        runtime->networkCallbacks.push_back(JS_DupValue(ctx, argv[0]));
        // 记录基线，只有之后的状态变化才会派发（与微信一致）。
        if (runtime->lastNetworkType.empty()) runtime->lastNetworkType = detectNetworkType();
        return JS_UNDEFINED;
    }

    static JSValue wxOffNetworkStatusChange(JSContext* ctx, JSValueConst, int argc,
                                            JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        if (argc <= 0 || !JS_IsFunction(ctx, argv[0])) {
            for (JSValue fn : runtime->networkCallbacks) JS_FreeValue(ctx, fn);
            runtime->networkCallbacks.clear();
            return JS_UNDEFINED;
        }
        for (auto it = runtime->networkCallbacks.begin();
             it != runtime->networkCallbacks.end(); ++it) {
            if (JS_VALUE_GET_PTR(*it) == JS_VALUE_GET_PTR(argv[0])) {
                JS_FreeValue(ctx, *it);
                runtime->networkCallbacks.erase(it);
                break;
            }
        }
        return JS_UNDEFINED;
    }

    static JSValue wxVibrateShort(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->vibrateShort();
        return JS_UNDEFINED;
    }

    static JSValue wxVibrateLong(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->vibrateShort();
        return JS_UNDEFINED;
    }

    static JSValue wxClearAnimation(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        std::string id;
        if (argc > 0) {
            if (JS_IsString(argv[0])) {
                id = toStd(ctx, argv[0]);
            } else if (JS_IsObject(argv[0])) {
                JSValue idValue = JS_GetPropertyStr(ctx, argv[0], "id");
                id = stringArg(ctx, idValue);
                JS_FreeValue(ctx, idValue);
            }
        }
        runtime->host->clearAnimations(id);
        return JS_UNDEFINED;
    }

    static JSValue wxSetBackgroundColor(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue colorValue = JS_GetPropertyStr(ctx, argv[0], "backgroundColor");
        const std::string color = stringArg(ctx, colorValue);
        JS_FreeValue(ctx, colorValue);
        if (!color.empty()) runtime->host->setPageBackground(color);
        return JS_UNDEFINED;
    }

    static JSValue wxSetBackgroundTextStyle(JSContext* ctx, JSValueConst, int,
                                            JSValueConst*) {
        (void)ctx;
        // 页面回弹区没有文字，保持接口可用即可。
        return JS_UNDEFINED;
    }

    static JSValue wxCreateMediaQueryObserver(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return callGlobalFactory(ctx, "__nx_make_media_query", 0, nullptr);
    }

    static JSValue wxOnThemeChange(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        addEventHandler(ctx, runtime->themeCallbacks, argc, argv);
        // 容器固定浅色主题，注册时立即回调一次，方便脚本初始化。
        if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
            JSValue event = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, event, "theme", JS_NewString(ctx, "light"));
            invoke(runtime, argv[0], runtime->page, 1, &event);
            JS_FreeValue(ctx, event);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxOffThemeChange(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->themeCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxGetAccountInfoSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        JsonValue info = runtime && runtime->host ? runtime->host->accountInfo()
                                                  : JsonValue::object();
        JSValue result = JS_NewObject(ctx);
        JSValue miniProgram = runtime ? runtime->valueFromJson(info) : JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "miniProgram", miniProgram);
        JS_SetPropertyStr(ctx, result, "plugin", JS_NewObject(ctx));
        return result;
    }

    /// 需要微信账号体系、硬件或后端支持的接口：保留失败回调，让老代码不崩。
    static JSValue wxNotSupported(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                  int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        const std::string name =
            (data && JS_IsString(data[0])) ? toStd(ctx, data[0]) : std::string("api");
        if (runtime && argc > 0 && JS_IsObject(argv[0])) {
            JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
            JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
            JSValue payload = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, payload, "errMsg",
                              JS_NewString(ctx, (name + ":fail not supported").c_str()));
            invoke(runtime, fail, runtime->page, 1, &payload);
            invoke(runtime, complete, runtime->page, 1, &payload);
            JS_FreeValue(ctx, payload);
            JS_FreeValue(ctx, fail);
            JS_FreeValue(ctx, complete);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxCanIUse(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return JS_NewBool(ctx, true);
    }

    static JSValue wxNextTick(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && argc > 0 && JS_IsFunction(ctx, argv[0])) {
            runtime->addTimer(argv[0], 0.0, false, nowMilliseconds());
        }
        return JS_UNDEFINED;
    }

    // ---- 存储 ----

    static JSValue wxSetStorageSync(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc < 2) return JS_UNDEFINED;
        const std::string key = toStd(ctx, argv[0]);
        bool ok = false;
        std::string text = runtime->serializeJs(argv[1], &ok);
        if (!ok) text = "null";
        runtime->host->storageSet(key, text);
        return JS_UNDEFINED;
    }

    static JSValue wxGetStorageSync(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc < 1) return JS_UNDEFINED;
        std::string raw;
        if (!runtime->host->storageGet(toStd(ctx, argv[0]), raw) || raw.empty()) {
            return JS_NewString(ctx, "");
        }
        JSValue parsed = JS_ParseJSON(ctx, raw.c_str(), raw.size(), "<storage>");
        if (JS_IsException(parsed)) {
            JSValue exception = JS_GetException(ctx);
            JS_FreeValue(ctx, exception);
            return JS_NewString(ctx, raw.c_str());
        }
        return parsed;
    }

    static JSValue wxRemoveStorageSync(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host && argc > 0) {
            runtime->host->storageRemove(toStd(ctx, argv[0]));
        }
        return JS_UNDEFINED;
    }

    static JSValue wxClearStorageSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->storageClear();
        return JS_UNDEFINED;
    }

    static JSValue wxGetStorage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue key = JS_GetPropertyStr(ctx, argv[0], "key");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        std::string raw;
        const bool found = runtime->host &&
                           runtime->host->storageGet(toStd(ctx, key), raw);
        JSValue value = found && !raw.empty() ? JS_ParseJSON(ctx, raw.c_str(), raw.size(),
                                                             "<storage>")
                                              : JS_NewString(ctx, "");
        if (JS_IsException(value)) {
            JSValue exception = JS_GetException(ctx);
            JS_FreeValue(ctx, exception);
            value = JS_NewString(ctx, raw.c_str());
        }
        JSValue result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "data", JS_DupValue(ctx, value));
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, value);
        JS_FreeValue(ctx, key);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxSetStorage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue key = JS_GetPropertyStr(ctx, argv[0], "key");
        JSValue dataValue = JS_GetPropertyStr(ctx, argv[0], "data");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        bool ok = false;
        std::string text = runtime->serializeJs(dataValue, &ok);
        if (ok && runtime->host) runtime->host->storageSet(toStd(ctx, key), text);
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, key);
        JS_FreeValue(ctx, dataValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxRemoveStorage(JSContext* ctx, JSValueConst, int argc,
                                   JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && argc > 0 && JS_IsObject(argv[0]) && runtime->host) {
            JSValue key = JS_GetPropertyStr(ctx, argv[0], "key");
            runtime->host->storageRemove(toStd(ctx, key));
            JS_FreeValue(ctx, key);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxClearStorage(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->storageClear();
        return JS_UNDEFINED;
    }

    static JSValue buildStorageInfo(JSContext* ctx, JsRuntime* runtime) {
        JSValue info = JS_NewObject(ctx);
        JSValue keys = JS_NewArray(ctx);
        double size = 0.0;
        if (runtime && runtime->host) {
            auto names = runtime->host->storageKeys();
            for (size_t i = 0; i < names.size(); ++i) {
                JS_SetPropertyUint32(ctx, keys, static_cast<uint32_t>(i),
                                     JS_NewString(ctx, names[i].c_str()));
                std::string value;
                if (runtime->host->storageGet(names[i], value)) {
                    size += static_cast<double>(value.size());
                }
            }
        }
        JS_SetPropertyStr(ctx, info, "keys", keys);
        JS_SetPropertyStr(ctx, info, "currentSize", JS_NewFloat64(ctx, size));
        JS_SetPropertyStr(ctx, info, "limitSize", JS_NewFloat64(ctx, 10.0 * 1024.0 * 1024.0));
        return info;
    }

    static JSValue wxGetStorageInfoSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return buildStorageInfo(ctx, self(ctx));
    }

    static JSValue wxGetStorageInfo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        JSValue info = buildStorageInfo(ctx, runtime);
        invoke(runtime, success, runtime->page, 1, &info);
        invoke(runtime, complete, runtime->page, 1, &info);
        JS_FreeValue(ctx, info);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxSetClipboardData(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue data = JS_GetPropertyStr(ctx, argv[0], "data");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        std::string text = toStd(ctx, data);
        if (runtime->host) runtime->host->clipboardSet(text);
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, data);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetClipboardData(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        std::string text = runtime->host ? runtime->host->clipboardGet() : std::string();
        JSValue result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "data", JS_NewString(ctx, text.c_str()));
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetLaunchOptionsSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        JSValue options = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, options, "path",
                          JS_NewString(ctx, runtime ? runtime->pagePath.c_str() : ""));
        JS_SetPropertyStr(ctx, options, "query", JS_NewObject(ctx));
        JS_SetPropertyStr(ctx, options, "scene", JS_NewInt32(ctx, 1001));
        return options;
    }

    static JSValue wxGetMenuButtonBoundingClientRect(JSContext* ctx, JSValueConst, int,
                                                     JSValueConst*) {
        JSValue rect = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, rect, "width", JS_NewFloat64(ctx, 0.0));
        JS_SetPropertyStr(ctx, rect, "height", JS_NewFloat64(ctx, 0.0));
        JS_SetPropertyStr(ctx, rect, "top", JS_NewFloat64(ctx, 0.0));
        JS_SetPropertyStr(ctx, rect, "right", JS_NewFloat64(ctx, 1280.0));
        JS_SetPropertyStr(ctx, rect, "bottom", JS_NewFloat64(ctx, 0.0));
        JS_SetPropertyStr(ctx, rect, "left", JS_NewFloat64(ctx, 1280.0));
        return rect;
    }

    /// 把 systemInfo 拆分成微信新版的 windowInfo / deviceInfo / appBaseInfo。
    static JSValue systemInfoSubset(JSContext* ctx, JsRuntime* runtime, const char* kind) {
        JSValue info = JS_NewObject(ctx);
        if (!runtime || !runtime->host) return info;
        JsonValue source = runtime->host->systemInfo();
        auto copy = [&](const char* key, const char* alias = nullptr) {
            const JsonValue* value = source.find(key);
            if (!value) return;
            JS_SetPropertyStr(ctx, info, alias ? alias : key, runtime->valueFromJson(*value));
        };
        std::string which = kind ? kind : "";
        if (which == "window") {
            copy("pixelRatio");
            copy("screenWidth");
            copy("screenHeight");
            copy("windowWidth");
            copy("windowHeight");
            copy("statusBarHeight");
            copy("safeArea");
        } else if (which == "device") {
            copy("brand");
            copy("model");
            copy("system");
            copy("platform");
            copy("memorySize");
            copy("abi");
        } else {
            copy("language");
            copy("version");
            copy("theme");
            copy("SDKVersion");
            copy("platform");
        }
        return info;
    }

    static JSValue wxGetWindowInfo(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return systemInfoSubset(ctx, self(ctx), "window");
    }

    static JSValue wxGetDeviceInfo(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return systemInfoSubset(ctx, self(ctx), "device");
    }

    static JSValue wxGetAppBaseInfo(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return systemInfoSubset(ctx, self(ctx), "app");
    }

    static JSValue wxGetUpdateManager(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JSValue manager = JS_NewObject(ctx);
        JSValue noop = JS_NewCFunction(ctx, [](JSContext*, JSValueConst, int, JSValueConst*) {
            return JS_UNDEFINED;
        }, "noop", 1);
        JS_SetPropertyStr(ctx, manager, "onCheckForUpdate", JS_DupValue(ctx, noop));
        JS_SetPropertyStr(ctx, manager, "onUpdateReady", JS_DupValue(ctx, noop));
        JS_SetPropertyStr(ctx, manager, "onUpdateFailed", JS_DupValue(ctx, noop));
        JS_SetPropertyStr(ctx, manager, "applyUpdate", JS_DupValue(ctx, noop));
        JS_FreeValue(ctx, noop);
        return manager;
    }

    /// 宿主暂不支持、但脚本常调用的接口：提供空实现避免中断。
    static JSValue wxNoop(JSContext*, JSValueConst, int, JSValueConst*) {
        return JS_UNDEFINED;
    }

    // ---- video ----

    static JSValue wxVideoControlData(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv, int magic, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string id = toStd(ctx, data[0]);
        const std::string action = toStd(ctx, data[1]);
        double value = (argc > 0) ? numberArg(ctx, argv[0], 0.0) : 0.0;
        std::string text;
        if (argc > 0 && JS_IsString(argv[0])) text = toStd(ctx, argv[0]);
        runtime->host->videoControl(id, action, value, text);
        (void)magic;
        return JS_UNDEFINED;
    }

    static JSValue wxVideoTracks(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                 int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewArray(ctx);
        std::string id;
        if (data && JS_IsString(data[0])) id = toStd(ctx, data[0]);
        return runtime->valueFromJson(runtime->host->videoTracks(id));
    }

    static JSValue wxCreateVideoContext(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
        JSValue context = JS_NewObject(ctx);
        JSValue id = JS_NewString(ctx, argc > 0 ? toStd(ctx, argv[0]).c_str() : "");
        JS_SetPropertyStr(ctx, context, "id", JS_DupValue(ctx, id));

        struct Entry {
            const char* name;
            const char* action;
            int length;
        };
        static const Entry entries[] = {
            {"play", "play", 0},
            {"pause", "pause", 0},
            {"stop", "stop", 0},
            {"seek", "seek", 1},
            {"requestFullScreen", "requestFullScreen", 0},
            {"exitFullScreen", "exitFullScreen", 0},
            {"setPlaybackRate", "setPlaybackRate", 1},
            {"setVolume", "setVolume", 1},
            {"addSubtitle", "addSubtitle", 1},
            // 微信没有音轨切换，播放器类应用需要，按同样方式接到原生。
            {"switchAudioTrack", "setAudioTrack", 1},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {id, JS_NewString(ctx, entry.action)};
            JSValue fn = JS_NewCFunctionData(ctx, wxVideoControlData, entry.length, 0, 2, data);
            JS_FreeValue(ctx, data[1]);
            JS_SetPropertyStr(ctx, context, entry.name, fn);
        }
        JSValue tracksData[1] = {JS_DupValue(ctx, id)};
        JS_SetPropertyStr(ctx, context, "getAudioTracks",
                          JS_NewCFunctionData(ctx, wxVideoTracks, 0, 0, 1, tracksData));
        JS_FreeValue(ctx, tracksData[0]);
        JS_FreeValue(ctx, id);
        return context;
    }

    // ---- 网络 ----

    static JSValue wxRequest(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }

        JSValue urlValue = JS_GetPropertyStr(ctx, argv[0], "url");
        JSValue methodValue = JS_GetPropertyStr(ctx, argv[0], "method");
        JSValue dataValue = JS_GetPropertyStr(ctx, argv[0], "data");
        JSValue headerValue = JS_GetPropertyStr(ctx, argv[0], "header");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        JSValue timeoutValue = JS_GetPropertyStr(ctx, argv[0], "timeout");
        JSValue responseTypeValue = JS_GetPropertyStr(ctx, argv[0], "responseType");

        std::string method =
            (JS_IsUndefined(methodValue) || JS_IsNull(methodValue)) ? std::string() : toStd(ctx, methodValue);
        if (method.empty()) method = "GET";
        for (char& c : method) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        std::string url = toStd(ctx, urlValue);
        std::string body;
        std::map<std::string, std::string> headers;
        // 微信默认 60s；0/未设置走宿主的默认值。
        int timeoutMs = static_cast<int>(numberArg(ctx, timeoutValue, 60000.0));
        std::string responseType = toStd(ctx, responseTypeValue);

        bool ok = false;
        if (!JS_IsUndefined(dataValue) && !JS_IsNull(dataValue)) {
            if (method == "GET" || method == "HEAD") {
                std::string text = runtime->serializeJs(dataValue, &ok);
                if (ok) {
                    JsonValue dataJson = parseJson(text);
                    std::string query = makeQuery(dataJson);
                    if (!query.empty()) {
                        url += (url.find('?') == std::string::npos ? "?" : "&") + query;
                    }
                }
            } else if (JS_IsString(dataValue)) {
                // data 直接给字符串时原样发送，不做 JSON 引号包裹。
                body = toStd(ctx, dataValue);
            } else {
                std::string text = runtime->serializeJs(dataValue, &ok);
                if (ok) body = text;
            }
        }

        if (!JS_IsUndefined(headerValue) && !JS_IsNull(headerValue)) {
            std::string headerText = runtime->serializeJs(headerValue, &ok);
            if (ok) {
                JsonValue headerJson = parseJson(headerText);
                for (const auto& entry : headerJson.asObject()) {
                    headers[entry.first] = scalarText(entry.second);
                }
            }
        }
        if (!body.empty() && headers.find("Content-Type") == headers.end() &&
            headers.find("content-type") == headers.end()) {
            headers["Content-Type"] = "application/json";
        }

        const int requestId = runtime->nextRequestId++;
        JsRuntime::RequestState state;
        state.success = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success) : JS_UNDEFINED;
        state.fail = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        state.complete = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                      : JS_UNDEFINED;
        auto cancelled = state.cancelled;
        runtime->requests[requestId] = std::move(state);

        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->httpRequest(
            method, url, headers, body, timeoutMs,
            [runtime, weak, rtWeak, requestId, responseType, method, url](
                bool transportOk, int status, const std::string& responseBody,
                const std::map<std::string, std::string>& responseHeaders,
                const std::map<std::string, std::string>& responseCookies,
                const std::string& responseError) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                // 调试面板的网络页需要看到每次请求的结果。
                if (rt->host) {
                    std::string line = method + " " + url + " -> " +
                                       (transportOk ? std::to_string(status) : std::string("ERR")) +
                                       " " + std::to_string(responseBody.size()) + "B";
                    if (!responseError.empty()) line += " " + responseError;
                    rt->appendDebugLog(transportOk && status > 0 && status < 400 ? 0 : 2, 2, line);
                }
                rt->postToScript([runtime, weak, requestId, transportOk,
                            status, responseBody, responseHeaders, responseCookies,
                            responseError, responseType]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    auto it = runtime->requests.find(requestId);
                    if (it == runtime->requests.end()) return;
                    JsRuntime::RequestState st = it->second;
                    runtime->requests.erase(it);
                    JSContext* ctx = runtime->context;
                    if (st.cancelled->load()) {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, "request:fail abort"));
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        invoke(runtime, st.complete, runtime->page, 0, nullptr);
                        JS_FreeValue(ctx, failed);
                        JS_FreeValue(ctx, st.onHeadersReceived);
                        JS_FreeValue(ctx, st.success);
                        JS_FreeValue(ctx, st.fail);
                        JS_FreeValue(ctx, st.complete);
                        return;
                    }
                    JSValue result = JS_NewObject(ctx);
                    JS_SetPropertyStr(ctx, result, "statusCode", JS_NewInt32(ctx, status));
                    JSValue responseData = JS_UNDEFINED;
                    if (responseType == "arraybuffer") {
                        responseData = JS_NewArrayBufferCopy(
                            ctx, reinterpret_cast<const uint8_t*>(responseBody.data()),
                            responseBody.size());
                    } else {
                        responseData = JS_NewString(ctx, responseBody.c_str());
                        if (!responseBody.empty()) {
                            JSValue parsed = JS_ParseJSON(ctx, responseBody.c_str(),
                                                          responseBody.size(), "<response>");
                            if (JS_IsException(parsed)) {
                                JSValue exception = JS_GetException(ctx);
                                JS_FreeValue(ctx, exception);
                            } else {
                                JS_FreeValue(ctx, responseData);
                                responseData = parsed;
                            }
                        }
                    }
                    JS_SetPropertyStr(ctx, result, "data", responseData);
                    JS_SetPropertyStr(ctx, result, "header",
                                      makeStringMap(ctx, responseHeaders));
                    JS_SetPropertyStr(ctx, result, "cookies",
                                      makeStringMap(ctx, responseCookies));
                    if (JS_IsFunction(ctx, st.onHeadersReceived)) {
                        JSValue headers = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, headers, "header",
                                          makeStringMap(ctx, responseHeaders));
                        JS_SetPropertyStr(ctx, headers, "statusCode",
                                          JS_NewInt32(ctx, status));
                        invoke(runtime, st.onHeadersReceived, runtime->page, 1, &headers);
                        JS_FreeValue(ctx, headers);
                    }
                    // 微信语义：只要拿到了 HTTP 响应（含 4xx/5xx）就走 success，
                    // 脚本按 statusCode 自行判断；fail 只在网络层失败时触发。
                    if (transportOk) {
                        invoke(runtime, st.success, runtime->page, 1, &result);
                    } else {
                        std::string errMsg = "request:fail";
                        if (!responseError.empty()) errMsg += " " + responseError;
                        JSValue failed = JS_NewObject(ctx);
                        // fail 也带上 statusCode/data/header，便于脚本做兜底提示。
                        JSValue failData = JS_GetPropertyStr(ctx, result, "data");
                        JSValue failHeader = JS_GetPropertyStr(ctx, result, "header");
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, errMsg.c_str()));
                        JS_SetPropertyStr(ctx, failed, "statusCode", JS_NewInt32(ctx, status));
                        JS_SetPropertyStr(ctx, failed, "data", failData);
                        JS_SetPropertyStr(ctx, failed, "header", failHeader);
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    invoke(runtime, st.complete, runtime->page, 1, &result);
                    JS_FreeValue(ctx, result);
                    JS_FreeValue(ctx, st.onHeadersReceived);
                    JS_FreeValue(ctx, st.success);
                    JS_FreeValue(ctx, st.fail);
                    JS_FreeValue(ctx, st.complete);
                });
            });
        (void)cancelled;

        JSValue task = JS_NewObject(ctx);
        JSValue idValue = JS_NewInt32(ctx, requestId);
        struct Entry {
            const char* name;
            const char* action;
            int length;
        };
        static const Entry entries[] = {
            {"abort", "abort", 0},
            {"onHeadersReceived", "onHeaders", 1},
            {"offHeadersReceived", "offHeaders", 0},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {idValue, JS_NewString(ctx, entry.action)};
            JS_SetPropertyStr(
                ctx, task, entry.name,
                JS_NewCFunctionData(ctx, wxRequestTaskAction, entry.length, 0, 2, data));
            JS_FreeValue(ctx, data[1]);
        }
        JS_FreeValue(ctx, idValue);

        JS_FreeValue(ctx, urlValue);
        JS_FreeValue(ctx, methodValue);
        JS_FreeValue(ctx, dataValue);
        JS_FreeValue(ctx, headerValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        JS_FreeValue(ctx, timeoutValue);
        JS_FreeValue(ctx, responseTypeValue);
        return task;
    }

    static JSValue wxRequestTaskAction(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv, int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        const std::string action = toStd(ctx, data[1]);
        auto it = runtime->requests.find(id);
        if (it == runtime->requests.end()) return JS_UNDEFINED;
        auto& state = it->second;
        if (action == "abort") {
            state.cancelled->store(true);
            JsRuntime::RequestState st = state;
            runtime->requests.erase(it);
            JSValue failed = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, failed, "errMsg", JS_NewString(ctx, "request:fail abort"));
            invoke(runtime, st.fail, runtime->page, 1, &failed);
            invoke(runtime, st.complete, runtime->page, 0, nullptr);
            JS_FreeValue(ctx, failed);
            JS_FreeValue(ctx, st.onHeadersReceived);
            JS_FreeValue(ctx, st.success);
            JS_FreeValue(ctx, st.fail);
            JS_FreeValue(ctx, st.complete);
        } else if (action == "onHeaders") {
            if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
                JS_FreeValue(ctx, state.onHeadersReceived);
                state.onHeadersReceived = JS_DupValue(ctx, argv[0]);
            }
        } else if (action == "offHeaders") {
            JS_FreeValue(ctx, state.onHeadersReceived);
            state.onHeadersReceived = JS_UNDEFINED;
        }
        return JS_UNDEFINED;
    }

    // ---- 导航 ----

    static JSValue navigate(JSContext* ctx, JSValueConst, JSValueConst options,
                            const char* kind) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || !JS_IsObject(options)) return JS_UNDEFINED;
        JSValue urlValue = JS_GetPropertyStr(ctx, options, "url");
        JSValue deltaValue = JS_GetPropertyStr(ctx, options, "delta");
        JSValue success = JS_GetPropertyStr(ctx, options, "success");
        JSValue fail = JS_GetPropertyStr(ctx, options, "fail");
        JSValue complete = JS_GetPropertyStr(ctx, options, "complete");

        std::string url = toStd(ctx, urlValue);
        int delta = static_cast<int>(numberArg(ctx, deltaValue, 1));
        bool ok = false;
        if (std::string(kind) == "back") {
            ok = runtime->host->navigateBack(delta);
        } else if (std::string(kind) == "redirect") {
            ok = runtime->host->redirectTo(url);
        } else if (std::string(kind) == "relaunch") {
            ok = runtime->host->reLaunch(url);
        } else {
            ok = runtime->host->navigateTo(url);
        }
        if (ok) {
            invoke(runtime, success, runtime->page, 0, nullptr);
        } else {
            JSValue failed = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, failed, "errMsg",
                              JS_NewString(ctx, "navigate:fail"));
            invoke(runtime, fail, runtime->page, 1, &failed);
            JS_FreeValue(ctx, failed);
        }
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, urlValue);
        JS_FreeValue(ctx, deltaValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxNavigateTo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        return navigate(ctx, JS_UNDEFINED, argc > 0 ? argv[0] : JS_UNDEFINED, "to");
    }

    static JSValue wxNavigateBack(JSContext* ctx, JSValueConst, int argc,
                                  JSValueConst* argv) {
        return navigate(ctx, JS_UNDEFINED, argc > 0 ? argv[0] : JS_UNDEFINED, "back");
    }

    static JSValue wxRedirectTo(JSContext* ctx, JSValueConst, int argc,
                                JSValueConst* argv) {
        return navigate(ctx, JS_UNDEFINED, argc > 0 ? argv[0] : JS_UNDEFINED, "redirect");
    }

    static JSValue wxReLaunch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        return navigate(ctx, JS_UNDEFINED, argc > 0 ? argv[0] : JS_UNDEFINED, "relaunch");
    }

    // ---- 小程序互跳与最近使用 ----

    static JSValue wxMiniAppLaunch(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0) return JS_UNDEFINED;

        std::string id;
        std::string title;
        if (JS_IsString(argv[0])) {
            id = toStd(ctx, argv[0]);
            if (argc > 1 && JS_IsString(argv[1])) title = toStd(ctx, argv[1]);
        } else if (JS_IsObject(argv[0])) {
            id = toStd(ctx, JS_GetPropertyStr(ctx, argv[0], "id"));
            title = toStd(ctx, JS_GetPropertyStr(ctx, argv[0], "title"));
        }
        if (id.empty()) return JS_UNDEFINED;

        bool ok = runtime->host->launchMiniApp(id, title);
        return JS_NewBool(ctx, ok);
    }

    static JSValue wxMiniAppListRecent(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewArray(ctx);
        return runtime->valueFromJson(runtime->host->recentMiniApps());
    }

    static JSValue wxMiniAppDeviceId(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewString(ctx, "");
        return JS_NewString(ctx, runtime->host->deviceId().c_str());
    }

    // ---- SMB 数据源 ----

    // 原生调用里任何 C++ 异常都不能穿过 QuickJS 的 C 栈帧：一旦逃逸到 C 边界，
    // libstdc++ 会走 __terminate 直接 abort 整个容器（真机上表现为播放时整机退出）。
    // 统一用这个守卫包一层，把异常转成 JS 异常交还给小程序。
    template <JSValue (*Impl)(JSContext*, JSValueConst, int, JSValueConst*)>
    static JSValue guardNative(JSContext* ctx, JSValueConst thisVal, int argc,
                               JSValueConst* argv) {
        try {
            return Impl(ctx, thisVal, argc, argv);
        } catch (const std::exception& error) {
            return JS_ThrowInternalError(ctx, "native exception: %s", error.what());
        } catch (...) {
            return JS_ThrowInternalError(ctx, "native exception");
        }
    }

    static JSValue wxSmbConnect(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;

        JSValue serverV = JS_GetPropertyStr(ctx, argv[0], "server");
        JSValue shareV = JS_GetPropertyStr(ctx, argv[0], "share");
        JSValue userV = JS_GetPropertyStr(ctx, argv[0], "user");
        JSValue passwordV = JS_GetPropertyStr(ctx, argv[0], "password");
        JSValue domainV = JS_GetPropertyStr(ctx, argv[0], "domain");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");

        std::string server = toStd(ctx, serverV);
        std::string share = toStd(ctx, shareV);
        std::string user = toStd(ctx, userV);
        std::string password = toStd(ctx, passwordV);
        std::string domain = toStd(ctx, domainV);

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->smbConnect(server, share, user, password, domain,
            [runtime, weak, rtWeak, successDup, failDup](bool ok, const std::string& result,
                                                 const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, ok, result, error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (ok) {
                        JSValue res = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, res, "id", JS_NewString(ctx, result.c_str()));
                        invoke(runtime, successDup, runtime->page, 1, &res);
                        JS_FreeValue(ctx, res);
                    } else {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("smb.connect:fail " + error).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                });
            });

        JS_FreeValue(ctx, serverV);
        JS_FreeValue(ctx, shareV);
        JS_FreeValue(ctx, userV);
        JS_FreeValue(ctx, passwordV);
        JS_FreeValue(ctx, domainV);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        return JS_UNDEFINED;
    }

    static JSValue wxSmbListFiles(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;

        JSValue idV = JS_GetPropertyStr(ctx, argv[0], "id");
        JSValue pathV = JS_GetPropertyStr(ctx, argv[0], "path");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");

        std::string id = toStd(ctx, idV);
        std::string path = toStd(ctx, pathV);

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->smbListFiles(id, path,
            [runtime, weak, rtWeak, successDup, failDup](bool ok, const std::string& result,
                                                 const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, ok, result, error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (ok) {
                        JSValue parsed = JS_ParseJSON(ctx, result.c_str(), result.size(),
                                                     "<smb-list>");
                        if (JS_IsException(parsed)) {
                            JSValue exc = JS_GetException(ctx);
                            JS_FreeValue(ctx, exc);
                            parsed = JS_NewArray(ctx);
                        }
                        invoke(runtime, successDup, runtime->page, 1, &parsed);
                        JS_FreeValue(ctx, parsed);
                    } else {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("smb.listFiles:fail " + error).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                });
            });

        JS_FreeValue(ctx, idV);
        JS_FreeValue(ctx, pathV);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        return JS_UNDEFINED;
    }

    static JSValue wxSmbScan(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;

        JSValue idV = JS_GetPropertyStr(ctx, argv[0], "id");
        JSValue pathV = JS_GetPropertyStr(ctx, argv[0], "path");
        JSValue depthV = JS_GetPropertyStr(ctx, argv[0], "maxDepth");
        JSValue entriesV = JS_GetPropertyStr(ctx, argv[0], "maxEntries");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue progress = JS_GetPropertyStr(ctx, argv[0], "progress");

        std::string id = toStd(ctx, idV);
        std::string path = toStd(ctx, pathV);
        int32_t maxDepth = 4;
        int32_t maxEntries = 200;
        JS_ToInt32(ctx, &maxDepth, depthV);
        JS_ToInt32(ctx, &maxEntries, entriesV);

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        JSValue progressDup = JS_IsFunction(ctx, progress) ? JS_DupValue(ctx, progress)
                                                           : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->smbScan(id, path, maxDepth, maxEntries,
            [runtime, weak, rtWeak, successDup, failDup,
             progressDup](bool ok, const std::string& result,
                         const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, progressDup, ok, result,
                            error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (ok) {
                        JSValue parsed = JS_ParseJSON(ctx, result.c_str(), result.size(),
                                                     "<smb-scan>");
                        if (JS_IsException(parsed)) {
                            JSValue exc = JS_GetException(ctx);
                            JS_FreeValue(ctx, exc);
                            parsed = JS_NewArray(ctx);
                        }
                        invoke(runtime, successDup, runtime->page, 1, &parsed);
                        JS_FreeValue(ctx, parsed);
                    } else {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("smb.scan:fail " + error).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                    JS_FreeValue(ctx, progressDup);
                });
            },
            [runtime, weak, rtWeak, progressDup](int dirs, int files) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, progressDup, dirs, files]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    JSValue detail = JS_NewObject(ctx);
                    JS_SetPropertyStr(ctx, detail, "dirs", JS_NewInt32(ctx, dirs));
                    JS_SetPropertyStr(ctx, detail, "files", JS_NewInt32(ctx, files));
                    invoke(runtime, progressDup, runtime->page, 1, &detail);
                    JS_FreeValue(ctx, detail);
                });
            });

        JS_FreeValue(ctx, idV);
        JS_FreeValue(ctx, pathV);
        JS_FreeValue(ctx, depthV);
        JS_FreeValue(ctx, entriesV);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, progress);
        return JS_UNDEFINED;
    }

    static JSValue wxSmbCancelScan(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->smbCancelScan();
        return JS_UNDEFINED;
    }

    static JSValue wxMediaScan(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;

        JSValue sourceIdV = JS_GetPropertyStr(ctx, argv[0], "sourceId");
        JSValue smbIdV = JS_GetPropertyStr(ctx, argv[0], "id");
        JSValue rootV = JS_GetPropertyStr(ctx, argv[0], "root");
        JSValue depthV = JS_GetPropertyStr(ctx, argv[0], "maxDepth");
        JSValue filesV = JS_GetPropertyStr(ctx, argv[0], "maxFiles");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");

        std::string sourceId = toStd(ctx, sourceIdV);
        std::string smbId = toStd(ctx, smbIdV);
        std::string root = toStd(ctx, rootV);
        int32_t maxDepth = 4;
        int32_t maxFiles = 2000;
        JS_ToInt32(ctx, &maxDepth, depthV);
        JS_ToInt32(ctx, &maxFiles, filesV);

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->mediaScan(sourceId, smbId, root, maxDepth, maxFiles,
            [runtime, weak, rtWeak, successDup, failDup](bool ok, const std::string& result,
                                                 const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, ok, result, error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (ok) {
                        JSValue parsed = JS_ParseJSON(ctx, result.c_str(), result.size(),
                                                     "<media-scan>");
                        if (JS_IsException(parsed)) {
                            JSValue exc = JS_GetException(ctx);
                            JS_FreeValue(ctx, exc);
                            parsed = JS_NewObject(ctx);
                        }
                        invoke(runtime, successDup, runtime->page, 1, &parsed);
                        JS_FreeValue(ctx, parsed);
                    } else {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("media.scan:fail " + error).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                });
            });

        JS_FreeValue(ctx, sourceIdV);
        JS_FreeValue(ctx, smbIdV);
        JS_FreeValue(ctx, rootV);
        JS_FreeValue(ctx, depthV);
        JS_FreeValue(ctx, filesV);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        return JS_UNDEFINED;
    }

    static JSValue wxMediaLibrary(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;

        JSValue sourceIdV = JS_GetPropertyStr(ctx, argv[0], "sourceId");
        JSValue rootV = JS_GetPropertyStr(ctx, argv[0], "root");
        JSValue offsetV = JS_GetPropertyStr(ctx, argv[0], "offset");
        JSValue limitV = JS_GetPropertyStr(ctx, argv[0], "limit");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");

        std::string sourceId = toStd(ctx, sourceIdV);
        std::string root = toStd(ctx, rootV);
        int32_t offset = 0;
        int32_t limit = 0;
        JS_ToInt32(ctx, &offset, offsetV);
        JS_ToInt32(ctx, &limit, limitV);

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        // 回调可能晚于页面销毁才返回，投递前用 weak_ptr 确认 runtime 还在。
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->mediaLibrary(sourceId, root, offset, limit,
            [runtime, weak, rtWeak, successDup, failDup](bool ok, const std::string& result,
                                                 const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, ok, result, error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    if (ok) {
                        JSValue parsed = JS_ParseJSON(ctx, result.c_str(), result.size(),
                                                     "<media-library>");
                        if (JS_IsException(parsed)) {
                            JSValue exc = JS_GetException(ctx);
                            JS_FreeValue(ctx, exc);
                            parsed = JS_NewObject(ctx);
                        }
                        invoke(runtime, successDup, runtime->page, 1, &parsed);
                        JS_FreeValue(ctx, parsed);
                    } else {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("media.library:fail " + error).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    }
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                });
            });

        JS_FreeValue(ctx, sourceIdV);
        JS_FreeValue(ctx, rootV);
        JS_FreeValue(ctx, offsetV);
        JS_FreeValue(ctx, limitV);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        return JS_UNDEFINED;
    }

    static JSValue wxSmbDisconnect(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
        JSValue idV = JS_GetPropertyStr(ctx, argv[0], "id");
        std::string id = toStd(ctx, idV);
        JS_FreeValue(ctx, idV);
        if (!id.empty()) runtime->host->smbDisconnect(id);
        return JS_UNDEFINED;
    }

    static JSValue wxSmbStreamUrl(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) return JS_NewString(ctx, "");
        JSValue idV = JS_GetPropertyStr(ctx, argv[0], "id");
        JSValue pathV = JS_GetPropertyStr(ctx, argv[0], "path");
        std::string id = toStd(ctx, idV);
        std::string path = toStd(ctx, pathV);
        JS_FreeValue(ctx, idV);
        JS_FreeValue(ctx, pathV);
        std::string url = runtime->host->smbStreamUrl(id, path);
        return JS_NewString(ctx, url.c_str());
    }

    // ---- 动画帧 ----

    static JSValue jsRequestAnimationFrame(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsFunction(ctx, argv[0])) return JS_NewInt32(ctx, 0);
        return JS_NewInt32(ctx, runtime->addAnimationFrame(argv[0]));
    }

    static JSValue jsCancelAnimationFrame(JSContext* ctx, JSValueConst, int argc,
                                          JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime && argc > 0) {
            int id = 0;
            JS_ToInt32(ctx, &id, argv[0]);
            runtime->cancelAnimationFrame(id);
        }
        return JS_UNDEFINED;
    }

    // ---- 手柄 ----

    static JSValue wxGetGamepadState(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->gamepadState());
    }

    // ---- 屏幕常亮 ----

    static JSValue wxSetKeepScreenOn(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        bool on = false;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue value = JS_GetPropertyStr(ctx, argv[0], "keepScreenOn");
            on = JS_ToBool(ctx, value) > 0;
            JS_FreeValue(ctx, value);
        }
        runtime->host->setKeepScreenOn(on);
        return JS_UNDEFINED;
    }

    // ---- 下载 ----

    static JSValue wxDownloadFile(JSContext* ctx, JSValueConst, int argc,
                                  JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }

        JSValue urlValue = JS_GetPropertyStr(ctx, argv[0], "url");
        JSValue headerValue = JS_GetPropertyStr(ctx, argv[0], "header");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string url = toStd(ctx, urlValue);

        std::map<std::string, std::string> headers;
        bool ok = false;
        if (!JS_IsUndefined(headerValue) && !JS_IsNull(headerValue)) {
            std::string headerText = runtime->serializeJs(headerValue, &ok);
            if (ok) {
                JsonValue headerJson = parseJson(headerText);
                for (const auto& entry : headerJson.asObject()) {
                    headers[entry.first] = scalarText(entry.second);
                }
            }
        }

        const int downloadId = runtime->nextDownloadId++;
        JsRuntime::DownloadState state;
        state.success = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success) : JS_UNDEFINED;
        state.fail = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        state.complete = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                      : JS_UNDEFINED;
        runtime->downloads[downloadId] = std::move(state);

        // 落盘文件名：URL 最后一段 + 全量地址的哈希，避免不同站点同名文件互撞。
        std::string name = url;
        const size_t query = name.find_first_of("?#");
        if (query != std::string::npos) name = name.substr(0, query);
        const size_t slash = name.find_last_of('/');
        if (slash != std::string::npos) name = name.substr(slash + 1);
        if (name.empty() || name.size() > 64) name = "file";
        const std::string dir = runtime->host->cacheDir();
        const std::string path =
            dir.empty() ? std::string()
                        : dir + "/" +
                              std::to_string(static_cast<unsigned long long>(
                                  std::hash<std::string>{}(url))) +
                              "-" + name;

        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();

        runtime->host->httpRequest(
            "GET", url, headers, "", 60000,
            [runtime, weak, rtWeak, path, downloadId](
                bool transportOk, int status, const std::string& body,
                const std::map<std::string, std::string>&,
                const std::map<std::string, std::string>&,
                const std::string& error) {
                // 文件写入在 worker 线程完成，回调再回主线程。
                std::string failure;
                if (!transportOk) {
                    failure = "downloadFile:fail";
                    if (!error.empty()) failure += " " + error;
                } else if (status < 200 || status >= 300) {
                    failure = "downloadFile:fail http " + std::to_string(status);
                } else if (path.empty()) {
                    failure = "downloadFile:fail no cache dir";
                } else {
                    std::ofstream out(path, std::ios::binary | std::ios::trunc);
                    if (out) {
                        out.write(body.data(), static_cast<std::streamsize>(body.size()));
                    }
                    if (!out) failure = "downloadFile:fail cannot write " + path;
                }
                const double totalBytes = static_cast<double>(body.size());

                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, path, status, failure, downloadId,
                                  totalBytes]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    auto it = runtime->downloads.find(downloadId);
                    if (it == runtime->downloads.end()) return;
                    JsRuntime::DownloadState st = it->second;
                    runtime->downloads.erase(it);
                    JSContext* ctx = runtime->context;
                    if (st.cancelled->load()) {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, "downloadFile:fail abort"));
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        invoke(runtime, st.complete, runtime->page, 0, nullptr);
                        JS_FreeValue(ctx, failed);
                        JS_FreeValue(ctx, st.onProgressUpdate);
                        JS_FreeValue(ctx, st.success);
                        JS_FreeValue(ctx, st.fail);
                        JS_FreeValue(ctx, st.complete);
                        return;
                    }
                    if (!failure.empty()) {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, failure.c_str()));
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        invoke(runtime, st.complete, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    } else {
                        if (JS_IsFunction(ctx, st.onProgressUpdate)) {
                            JSValue progress = JS_NewObject(ctx);
                            JS_SetPropertyStr(ctx, progress, "progress",
                                              JS_NewFloat64(ctx, 100.0));
                            JS_SetPropertyStr(ctx, progress, "totalBytesWritten",
                                              JS_NewFloat64(ctx, totalBytes));
                            JS_SetPropertyStr(ctx, progress, "totalBytesExpectedToWrite",
                                              JS_NewFloat64(ctx, totalBytes));
                            invoke(runtime, st.onProgressUpdate, runtime->page, 1, &progress);
                            JS_FreeValue(ctx, progress);
                        }
                        JSValue result = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, result, "tempFilePath",
                                          JS_NewString(ctx, path.c_str()));
                        JS_SetPropertyStr(ctx, result, "statusCode",
                                          JS_NewInt32(ctx, status));
                        invoke(runtime, st.success, runtime->page, 1, &result);
                        invoke(runtime, st.complete, runtime->page, 1, &result);
                        JS_FreeValue(ctx, result);
                    }
                    JS_FreeValue(ctx, st.onProgressUpdate);
                    JS_FreeValue(ctx, st.success);
                    JS_FreeValue(ctx, st.fail);
                    JS_FreeValue(ctx, st.complete);
                });
            });

        JSValue task = JS_NewObject(ctx);
        JSValue idValue = JS_NewInt32(ctx, downloadId);
        struct Entry {
            const char* name;
            const char* action;
            int length;
        };
        static const Entry entries[] = {
            {"abort", "abort", 0},
            {"onProgressUpdate", "onProgress", 1},
            {"offProgressUpdate", "offProgress", 0},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {idValue, JS_NewString(ctx, entry.action)};
            JS_SetPropertyStr(
                ctx, task, entry.name,
                JS_NewCFunctionData(ctx, wxDownloadTaskAction, entry.length, 0, 2, data));
            JS_FreeValue(ctx, data[1]);
        }
        JS_FreeValue(ctx, idValue);
        JS_FreeValue(ctx, urlValue);
        JS_FreeValue(ctx, headerValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return task;
    }

    static JSValue wxDownloadTaskAction(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv, int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        const std::string action = toStd(ctx, data[1]);
        auto it = runtime->downloads.find(id);
        if (it == runtime->downloads.end()) return JS_UNDEFINED;
        auto& state = it->second;
        if (action == "abort") {
            state.cancelled->store(true);
            JsRuntime::DownloadState st = state;
            runtime->downloads.erase(it);
            JSValue failed = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, failed, "errMsg",
                              JS_NewString(ctx, "downloadFile:fail abort"));
            invoke(runtime, st.fail, runtime->page, 1, &failed);
            invoke(runtime, st.complete, runtime->page, 0, nullptr);
            JS_FreeValue(ctx, failed);
            JS_FreeValue(ctx, st.onProgressUpdate);
            JS_FreeValue(ctx, st.success);
            JS_FreeValue(ctx, st.fail);
            JS_FreeValue(ctx, st.complete);
        } else if (action == "onProgress") {
            if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
                JS_FreeValue(ctx, state.onProgressUpdate);
                state.onProgressUpdate = JS_DupValue(ctx, argv[0]);
            }
        } else if (action == "offProgress") {
            JS_FreeValue(ctx, state.onProgressUpdate);
            state.onProgressUpdate = JS_UNDEFINED;
        }
        return JS_UNDEFINED;
    }

    // ---- wx.nx.storage：SD 卡 / 主目录直读，不经过小程序沙盒 ----
    // AnyCloud 这类应用需要浏览整张 SD 卡上传、把下载写到用户指定目录，
    // 沙盒内的 fs 做不到，所以单独开一个显式命名空间。

    static bool storageResolve(JsRuntime* runtime, const std::string& raw,
                               std::string& resolved) {
        if (!runtime || !runtime->host || raw.empty()) return false;
        const std::string root = runtime->host->externalRoot();
        if (root.empty()) return false;
        std::filesystem::path path(raw);
        if (path.is_relative()) path = std::filesystem::path(root) / path;
        resolved = fsNormalize(path.string());
        // 规范化之后仍然要落在根目录内，避免 .. 逃逸到系统分区之外。
        const std::string normRoot = fsNormalize(root);
        return fsWithin(normRoot, resolved) || normRoot == "/";
    }

    static JSValue wxStorageCall(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                 int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string op = toStd(ctx, data[0]);
        if (op == "root") {
            return JS_NewString(ctx, runtime->host->externalRoot().c_str());
        }

        std::string resolved;
        const std::string raw = argc > 0 ? stringArg(ctx, argv[0]) : std::string();
        if (!storageResolve(runtime, raw, resolved)) {
            return JS_ThrowInternalError(ctx, "storage.%s:fail permission denied", op.c_str());
        }
        std::error_code ec;

        if (op == "exists") {
            return JS_NewBool(ctx, std::filesystem::exists(resolved, ec));
        }
        if (op == "list") {
            if (!std::filesystem::is_directory(resolved, ec)) {
                return JS_ThrowInternalError(ctx, "storage.list:fail not a directory");
            }
            JSValue array = JS_NewArray(ctx);
            uint32_t index = 0;
            for (const auto& entry : std::filesystem::directory_iterator(resolved, ec)) {
                if (ec) break;
                if (index >= 20000) break;
                std::error_code entryError;
                const bool isDir = entry.is_directory(entryError);
                const auto size = isDir ? 0 : entry.file_size(entryError);
                JSValue item = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, item, "name",
                                  JS_NewString(ctx, entry.path().filename().string().c_str()));
                JS_SetPropertyStr(ctx, item, "path",
                                  JS_NewString(ctx, entry.path().generic_string().c_str()));
                JS_SetPropertyStr(ctx, item, "isDir", JS_NewBool(ctx, isDir));
                JS_SetPropertyStr(ctx, item, "size",
                                  JS_NewFloat64(ctx, static_cast<double>(size)));
                JS_SetPropertyStr(ctx, item, "mtime",
                                  JS_NewFloat64(ctx, fileMtimeMs(entry.path().string())));
                JS_SetPropertyUint32(ctx, array, index++, item);
            }
            return array;
        }
        if (op == "stat") {
            const auto status = std::filesystem::symlink_status(resolved, ec);
            if (ec || status.type() == std::filesystem::file_type::not_found) {
                return JS_ThrowInternalError(ctx, "storage.stat:fail no such file or directory");
            }
            const bool isDir = std::filesystem::is_directory(status);
            const bool isFile = std::filesystem::is_regular_file(status);
            const auto size = isFile ? std::filesystem::file_size(resolved, ec) : 0;
            return makeStats(ctx, isFile, isDir, std::filesystem::is_symlink(status),
                             static_cast<double>(size), fileMtimeMs(resolved));
        }
        if (op == "mkdir") {
            const bool recursive = argc > 1 && boolArg(ctx, argv[1], true);
            if (recursive) std::filesystem::create_directories(resolved, ec);
            else std::filesystem::create_directory(resolved, ec);
            if (ec) return JS_ThrowInternalError(ctx, "storage.mkdir:fail %s", ec.message().c_str());
            return JS_NewBool(ctx, true);
        }
        if (op == "readFile") {
            const long long position =
                argc > 1 ? static_cast<long long>(numberArg(ctx, argv[1], 0.0)) : 0;
            const long long length =
                argc > 2 ? static_cast<long long>(numberArg(ctx, argv[2], -1.0)) : -1;
            std::string bytes;
            if (!readFileRange(resolved, position, length, bytes)) {
                return JS_ThrowInternalError(ctx, "storage.readFile:fail no such file");
            }
            return JS_NewArrayBufferCopy(ctx,
                                         reinterpret_cast<const uint8_t*>(bytes.data()),
                                         bytes.size());
        }
        if (op == "writeFile") {
            std::string bytes;
            if (argc > 1) readDataArg(ctx, argv[1], bytes);
            const long long position =
                argc > 2 ? static_cast<long long>(numberArg(ctx, argv[2], -1.0)) : -1;
            const bool append = argc > 3 && boolArg(ctx, argv[3], false);
            if (!writeFileRange(resolved, bytes.data(), bytes.size(), position, append)) {
                return JS_ThrowInternalError(ctx, "storage.writeFile:fail write failed");
            }
            return JS_NewBool(ctx, true);
        }
        if (op == "unlink") {
            if (!std::filesystem::remove(resolved, ec)) {
                return JS_ThrowInternalError(ctx, "storage.unlink:fail no such file");
            }
            return JS_NewBool(ctx, true);
        }
        if (op == "rename" || op == "copyFile") {
            std::string other;
            const std::string rawOther = argc > 1 ? stringArg(ctx, argv[1]) : std::string();
            if (!storageResolve(runtime, rawOther, other)) {
                return JS_ThrowInternalError(ctx, "storage.%s:fail permission denied", op.c_str());
            }
            const auto parent = std::filesystem::path(other).parent_path();
            if (!parent.empty()) std::filesystem::create_directories(parent, ec);
            ec.clear();
            if (op == "rename") {
                std::filesystem::rename(resolved, other, ec);
            } else {
                std::filesystem::copy_file(resolved, other,
                                           std::filesystem::copy_options::overwrite_existing, ec);
            }
            if (ec) return JS_ThrowInternalError(ctx, "storage.%s:fail %s", op.c_str(),
                                                 ec.message().c_str());
            return JS_NewBool(ctx, true);
        }
        if (op == "unzip") {
            std::string target;
            const std::string rawTarget = argc > 1 ? stringArg(ctx, argv[1]) : std::string();
            if (!storageResolve(runtime, rawTarget, target)) {
                return JS_ThrowInternalError(ctx, "storage.unzip:fail permission denied");
            }
            std::filesystem::create_directories(target, ec);
            std::string archiveError;
            if (!extractArchiveTo(resolved, target, archiveError)) {
                return JS_ThrowInternalError(ctx, "storage.unzip:fail %s", archiveError.c_str());
            }
            return JS_NewBool(ctx, true);
        }
        if (op == "space") {
            JSValue result = JS_NewObject(ctx);
            double freeBytes = -1.0;
            double totalBytes = -1.0;
            struct statvfs info;
            if (statvfs(resolved.c_str(), &info) == 0 && info.f_blocks > 0) {
                totalBytes = static_cast<double>(info.f_blocks) *
                             static_cast<double>(info.f_frsize);
                freeBytes = static_cast<double>(info.f_bavail) *
                            static_cast<double>(info.f_frsize);
            }
            JS_SetPropertyStr(ctx, result, "free", JS_NewFloat64(ctx, freeBytes));
            JS_SetPropertyStr(ctx, result, "total", JS_NewFloat64(ctx, totalBytes));
            return result;
        }
        return JS_UNDEFINED;
    }

    static JSValue wxPdfCall(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                             int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string op = toStd(ctx, data[0]);
        const std::string path = argc > 0 ? stringArg(ctx, argv[0]) : std::string();
        const std::string baseDir = runtime->packageDir + "/" + dirNameOf(runtime->pagePath);
        if (op == "pageCount") {
            return JS_NewInt32(ctx, runtime->host->pdfPageCount(path));
        }
        if (op == "renderPage") {
            const int pageIndex = argc > 1 ? static_cast<int>(numberArg(ctx, argv[1], 0.0)) : 0;
            const int maxWidth = argc > 2 ? static_cast<int>(numberArg(ctx, argv[2], 0.0)) : 0;
            const std::string output =
                runtime->host->renderPdfPage(path, pageIndex, maxWidth, baseDir);
            return JS_NewString(ctx, output.c_str());
        }
        return JS_UNDEFINED;
    }

    static void parseHeaderObject(JSContext* ctx, JSValueConst value,
                                  std::map<std::string, std::string>& out) {
        if (!JS_IsObject(value)) return;
        JSPropertyEnum* props = nullptr;
        uint32_t count = 0;
        if (JS_GetOwnPropertyNames(ctx, &props, &count, value,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) != 0) {
            return;
        }
        for (uint32_t i = 0; i < count; ++i) {
            JSValue propValue = JS_GetProperty(ctx, value, props[i].atom);
            if (JS_IsString(propValue)) {
                JSValue name = JS_AtomToString(ctx, props[i].atom);
                out[toStd(ctx, name)] = toStd(ctx, propValue);
                JS_FreeValue(ctx, name);
            }
            JS_FreeValue(ctx, propValue);
            JS_FreeAtom(ctx, props[i].atom);
        }
        js_free(ctx, props);
    }

    static JSValue wxProxyCall(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                               int, JSValue* data) {
        const std::string op = toStd(ctx, data[0]);
        auto& proxy = HttpProxy::instance();
        if (op == "start") {
            int port = 0;
            if (argc > 0) {
                if (JS_IsNumber(argv[0])) {
                    port = static_cast<int>(numberArg(ctx, argv[0], 0.0));
                } else if (JS_IsObject(argv[0])) {
                    JSValue portValue = JS_GetPropertyStr(ctx, argv[0], "port");
                    port = static_cast<int>(numberArg(ctx, portValue, 0.0));
                    JS_FreeValue(ctx, portValue);
                }
            }
            return JS_NewInt32(ctx, proxy.start(port));
        }
        if (op == "stop") {
            proxy.stop();
            return JS_UNDEFINED;
        }
        if (op == "port") {
            return JS_NewInt32(ctx, proxy.port());
        }
        if (op == "setHeaders") {
            std::map<std::string, std::string> headers;
            parseHeaderObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, headers);
            proxy.setHeaders(headers);
            return JS_UNDEFINED;
        }
        if (op == "url") {
            const std::string target = argc > 0 ? stringArg(ctx, argv[0]) : std::string();
            std::map<std::string, std::string> headers;
            parseHeaderObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, headers);
            return JS_NewString(ctx, proxy.proxyUrl(target, headers).c_str());
        }
        return JS_UNDEFINED;
    }

    static JSValue wxDebugCall(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                               int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string op = toStd(ctx, data[0]);
        if (op == "toggle") {
            runtime->host->toggleDebugPanel();
        } else if (op == "show") {
            runtime->host->setDebugPanelVisible(true);
        } else if (op == "hide") {
            runtime->host->setDebugPanelVisible(false);
        } else if (op == "clear") {
            runtime->clearDebugLogs();
        } else if (op == "log") {
            std::string text;
            for (int i = 1; i < argc; ++i) {
                if (i > 1) text += " ";
                text += toStd(ctx, argv[i]);
            }
            runtime->appendDebugLog(0, 3, text);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxGetFileSystemManager(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue fm = JS_GetPropertyStr(ctx, global, "__nx_fsm");
        JS_FreeValue(ctx, global);
        if (JS_IsUndefined(fm)) {
            JS_FreeValue(ctx, fm);
            return JS_NewObject(ctx);
        }
        return fm;
    }

    // ---- 通用参数辅助 ----

    static std::string stringArg(JSContext* ctx, JSValueConst value) {
        return JS_IsString(value) ? toStd(ctx, value) : std::string();
    }

    static bool readDataArg(JSContext* ctx, JSValueConst value, std::string& out) {
        if (JS_IsString(value)) {
            out = toStd(ctx, value);
            return true;
        }
        size_t len = 0;
        const uint8_t* buffer = JS_GetArrayBuffer(ctx, &len, value);
        if (buffer) {
            out.assign(reinterpret_cast<const char*>(buffer), len);
            return true;
        }
        if (JS_IsObject(value)) {
            size_t offset = 0;
            size_t length = 0;
            size_t bytesPerElement = 0;
            JSValue arrayBuffer = JS_GetTypedArrayBuffer(ctx, value, &offset, &length,
                                                          &bytesPerElement);
            if (!JS_IsException(arrayBuffer)) {
                const uint8_t* data = JS_GetArrayBuffer(ctx, &len, arrayBuffer);
                if (data && offset <= len) {
                    size_t available = std::min(length * (bytesPerElement ? bytesPerElement : 1),
                                                len - offset);
                    out.assign(reinterpret_cast<const char*>(data + offset), available);
                    JS_FreeValue(ctx, arrayBuffer);
                    return true;
                }
                JS_FreeValue(ctx, arrayBuffer);
            } else {
                JSValue exception = JS_GetException(ctx);
                JS_FreeValue(ctx, exception);
            }
        }
        return false;
    }

    static JSValue makeStats(JSContext* ctx, bool isFile, bool isDir, bool isSymlink,
                             double size, double mtime) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue factory = JS_GetPropertyStr(ctx, global, "__nx_make_stats");
        JSValue args[5] = {
            JS_NewBool(ctx, isFile), JS_NewBool(ctx, isDir), JS_NewBool(ctx, isSymlink),
            JS_NewFloat64(ctx, size), JS_NewFloat64(ctx, mtime)};
        JSValue result = JS_Call(ctx, factory, JS_UNDEFINED, 5, args);
        for (auto& arg : args) JS_FreeValue(ctx, arg);
        JS_FreeValue(ctx, factory);
        JS_FreeValue(ctx, global);
        if (JS_IsException(result)) {
            JSValue exception = JS_GetException(ctx);
            JS_FreeValue(ctx, exception);
            return JS_NewObject(ctx);
        }
        return result;
    }

    // ---- ActionSheet ----

    static JSValue wxShowActionSheet(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue listValue = JS_GetPropertyStr(ctx, argv[0], "itemList");
        JSValue alertValue = JS_GetPropertyStr(ctx, argv[0], "alertText");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");

        std::vector<std::string> items;
        if (JS_IsArray(ctx, listValue)) {
            JSValue lengthValue = JS_GetPropertyStr(ctx, listValue, "length");
            int32_t length = 0;
            JS_ToInt32(ctx, &length, lengthValue);
            JS_FreeValue(ctx, lengthValue);
            for (int32_t i = 0; i < length && i < 6; ++i) {
                JSValue item = JS_GetPropertyUint32(ctx, listValue, static_cast<uint32_t>(i));
                items.push_back(toStd(ctx, item));
                JS_FreeValue(ctx, item);
            }
        }
        const std::string alertText = stringArg(ctx, alertValue);
        // 非标准扩展：selected 指定预选项（原版下拉框会打勾），-1 表示不预选
        int32_t selectedIndex = -1;
        JSValue selectedValue = JS_GetPropertyStr(ctx, argv[0], "selected");
        if (!JS_IsUndefined(selectedValue) && !JS_IsNull(selectedValue)) {
            double selectedNumber = 0;
            if (JS_ToFloat64(ctx, &selectedNumber, selectedValue) == 0) {
                selectedIndex = static_cast<int32_t>(selectedNumber);
            }
        }
        JS_FreeValue(ctx, selectedValue);
        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        JSValue completeDup = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                           : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->showActionSheet(
            alertText, items, selectedIndex,
            [runtime, weak, rtWeak, successDup, failDup, completeDup](int index) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, successDup, failDup, completeDup, index]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    JSValue result = JS_NewObject(ctx);
                    if (index >= 0) {
                        JS_SetPropertyStr(ctx, result, "tapIndex", JS_NewInt32(ctx, index));
                        invoke(runtime, successDup, runtime->page, 1, &result);
                    } else {
                        JS_SetPropertyStr(ctx, result, "errMsg",
                                          JS_NewString(ctx, "showActionSheet:fail cancel"));
                        invoke(runtime, failDup, runtime->page, 1, &result);
                    }
                    invoke(runtime, completeDup, runtime->page, 1, &result);
                    JS_FreeValue(ctx, result);
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                    JS_FreeValue(ctx, completeDup);
                });
            });
        JS_FreeValue(ctx, listValue);
        JS_FreeValue(ctx, alertValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- 上传 ----

    static JSValue wxUploadFile(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue urlValue = JS_GetPropertyStr(ctx, argv[0], "url");
        JSValue pathValue = JS_GetPropertyStr(ctx, argv[0], "filePath");
        JSValue nameValue = JS_GetPropertyStr(ctx, argv[0], "name");
        JSValue headerValue = JS_GetPropertyStr(ctx, argv[0], "header");
        JSValue formValue = JS_GetPropertyStr(ctx, argv[0], "formData");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");

        const std::string url = stringArg(ctx, urlValue);
        const std::string filePath = stringArg(ctx, pathValue);
        std::string fieldName = stringArg(ctx, nameValue);
        if (fieldName.empty()) fieldName = "file";

        const int uploadId = runtime->nextUploadId++;
        JsRuntime::UploadState state;
        state.success = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success) : JS_UNDEFINED;
        state.fail = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        state.complete = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                      : JS_UNDEFINED;
        runtime->uploads[uploadId] = std::move(state);

        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);
        std::string resolved, error;
        std::string fileBytes;
        if (!resolveSandboxPath(roots, filePath, false, resolved, error) ||
            !readFileBytes(resolved, fileBytes)) {
            auto rt = runtime->weak_from_this().lock();
            if (rt) {
                rt->postToScript([runtime, uploadId, error = error.empty() ? "cannot read file"
                                                                         : error]() {
                    auto it = runtime->uploads.find(uploadId);
                    if (it == runtime->uploads.end() || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    JsRuntime::UploadState st = it->second;
                    runtime->uploads.erase(it);
                    JSValue failed = JS_NewObject(ctx);
                    JS_SetPropertyStr(ctx, failed, "errMsg",
                                      JS_NewString(ctx, ("uploadFile:fail " + error).c_str()));
                    invoke(runtime, st.fail, runtime->page, 1, &failed);
                    invoke(runtime, st.complete, runtime->page, 1, &failed);
                    JS_FreeValue(ctx, failed);
                    JS_FreeValue(ctx, st.onProgressUpdate);
                    JS_FreeValue(ctx, st.success);
                    JS_FreeValue(ctx, st.fail);
                    JS_FreeValue(ctx, st.complete);
                });
            }
            JS_FreeValue(ctx, urlValue);
            JS_FreeValue(ctx, pathValue);
            JS_FreeValue(ctx, nameValue);
            JS_FreeValue(ctx, headerValue);
            JS_FreeValue(ctx, formValue);
            JS_FreeValue(ctx, success);
            JS_FreeValue(ctx, fail);
            JS_FreeValue(ctx, complete);
            return JS_UNDEFINED;
        }

        std::map<std::string, std::string> headers;
        bool ok = false;
        if (!JS_IsUndefined(headerValue) && !JS_IsNull(headerValue)) {
            std::string headerText = runtime->serializeJs(headerValue, &ok);
            if (ok) {
                JsonValue headerJson = parseJson(headerText);
                for (const auto& entry : headerJson.asObject()) {
                    headers[entry.first] = scalarText(entry.second);
                }
            }
        }
        const std::string boundary =
            "----NXMiniAppBoundary" +
            std::to_string(static_cast<unsigned long long>(nowMilliseconds()));
        std::string body;
        if (!JS_IsUndefined(formValue) && !JS_IsNull(formValue)) {
            std::string formText = runtime->serializeJs(formValue, &ok);
            if (ok) {
                JsonValue formJson = parseJson(formText);
                for (const auto& entry : formJson.asObject()) {
                    body += "--" + boundary + "\r\n";
                    body += "Content-Disposition: form-data; name=\"" + entry.first + "\"\r\n\r\n";
                    body += scalarText(entry.second) + "\r\n";
                }
            }
        }
        std::string fileName = filePath;
        const size_t slash = fileName.find_last_of('/');
        if (slash != std::string::npos) fileName = fileName.substr(slash + 1);
        if (fileName.empty()) fileName = "file";
        body += "--" + boundary + "\r\n";
        body += "Content-Disposition: form-data; name=\"" + fieldName + "\"; filename=\"" +
                fileName + "\"\r\n";
        body += "Content-Type: application/octet-stream\r\n\r\n";
        body += fileBytes;
        body += "\r\n--" + boundary + "--\r\n";
        headers["Content-Type"] = "multipart/form-data; boundary=" + boundary;

        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->httpRequest(
            "POST", url, headers, body, 60000,
            [runtime, weak, rtWeak, uploadId, totalBytes = body.size()](
                bool transportOk, int status, const std::string& responseBody,
                const std::map<std::string, std::string>&,
                const std::map<std::string, std::string>&,
                const std::string& responseError) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, uploadId, transportOk, status, responseBody,
                                  responseError, totalBytes]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    auto it = runtime->uploads.find(uploadId);
                    if (it == runtime->uploads.end()) return;
                    JsRuntime::UploadState st = it->second;
                    runtime->uploads.erase(it);
                    JSContext* ctx = runtime->context;
                    if (st.cancelled->load()) {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, "uploadFile:fail abort"));
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        invoke(runtime, st.complete, runtime->page, 0, nullptr);
                        JS_FreeValue(ctx, failed);
                        JS_FreeValue(ctx, st.onProgressUpdate);
                        JS_FreeValue(ctx, st.success);
                        JS_FreeValue(ctx, st.fail);
                        JS_FreeValue(ctx, st.complete);
                        return;
                    }
                    if (JS_IsFunction(ctx, st.onProgressUpdate)) {
                        JSValue progress = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, progress, "progress", JS_NewFloat64(ctx, 100.0));
                        JS_SetPropertyStr(ctx, progress, "totalBytesSent",
                                          JS_NewFloat64(ctx, static_cast<double>(totalBytes)));
                        JS_SetPropertyStr(ctx, progress, "totalBytesExpectedToSend",
                                          JS_NewFloat64(ctx, static_cast<double>(totalBytes)));
                        invoke(runtime, st.onProgressUpdate, runtime->page, 1, &progress);
                        JS_FreeValue(ctx, progress);
                    }
                    JSValue result = JS_NewObject(ctx);
                    if (transportOk && status >= 200 && status < 300) {
                        JS_SetPropertyStr(ctx, result, "data",
                                          JS_NewString(ctx, responseBody.c_str()));
                        JS_SetPropertyStr(ctx, result, "statusCode",
                                          JS_NewInt32(ctx, status));
                        invoke(runtime, st.success, runtime->page, 1, &result);
                    } else {
                        std::string errMsg = "uploadFile:fail";
                        if (!transportOk) {
                            if (!responseError.empty()) errMsg += " " + responseError;
                        } else {
                            errMsg += " http " + std::to_string(status);
                        }
                        JS_SetPropertyStr(ctx, result, "errMsg",
                                          JS_NewString(ctx, errMsg.c_str()));
                        JS_SetPropertyStr(ctx, result, "statusCode",
                                          JS_NewInt32(ctx, status));
                        invoke(runtime, st.fail, runtime->page, 1, &result);
                    }
                    invoke(runtime, st.complete, runtime->page, 1, &result);
                    JS_FreeValue(ctx, result);
                    JS_FreeValue(ctx, st.onProgressUpdate);
                    JS_FreeValue(ctx, st.success);
                    JS_FreeValue(ctx, st.fail);
                    JS_FreeValue(ctx, st.complete);
                });
            });

        JSValue task = JS_NewObject(ctx);
        JSValue idValue = JS_NewInt32(ctx, uploadId);
        struct Entry {
            const char* name;
            const char* action;
            int length;
        };
        static const Entry entries[] = {
            {"abort", "abort", 0},
            {"onProgressUpdate", "onProgress", 1},
            {"offProgressUpdate", "offProgress", 0},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {idValue, JS_NewString(ctx, entry.action)};
            JS_SetPropertyStr(
                ctx, task, entry.name,
                JS_NewCFunctionData(ctx, wxUploadTaskAction, entry.length, 0, 2, data));
            JS_FreeValue(ctx, data[1]);
        }
        JS_FreeValue(ctx, idValue);
        JS_FreeValue(ctx, urlValue);
        JS_FreeValue(ctx, pathValue);
        JS_FreeValue(ctx, nameValue);
        JS_FreeValue(ctx, headerValue);
        JS_FreeValue(ctx, formValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return task;
    }

    static JSValue wxUploadTaskAction(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv, int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        const std::string action = toStd(ctx, data[1]);
        auto it = runtime->uploads.find(id);
        if (it == runtime->uploads.end()) return JS_UNDEFINED;
        auto& state = it->second;
        if (action == "abort") {
            state.cancelled->store(true);
            JsRuntime::UploadState st = state;
            runtime->uploads.erase(it);
            JSValue failed = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, failed, "errMsg",
                              JS_NewString(ctx, "uploadFile:fail abort"));
            invoke(runtime, st.fail, runtime->page, 1, &failed);
            invoke(runtime, st.complete, runtime->page, 0, nullptr);
            JS_FreeValue(ctx, failed);
            JS_FreeValue(ctx, st.onProgressUpdate);
            JS_FreeValue(ctx, st.success);
            JS_FreeValue(ctx, st.fail);
            JS_FreeValue(ctx, st.complete);
        } else if (action == "onProgress") {
            if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
                JS_FreeValue(ctx, state.onProgressUpdate);
                state.onProgressUpdate = JS_DupValue(ctx, argv[0]);
            }
        } else if (action == "offProgress") {
            JS_FreeValue(ctx, state.onProgressUpdate);
            state.onProgressUpdate = JS_UNDEFINED;
        }
        return JS_UNDEFINED;
    }

    // ---- 文件系统 ----

    static JSValue wxFsCall(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                            int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string op = toStd(ctx, data[0]);
        const bool sync = toStd(ctx, data[1]) == "sync";
        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);

        std::string rawPath, otherPath, encoding, dataBytes;
        bool recursive = false;
        bool isBinaryData = false;
        long long position = -1;
        long long length = -1;
        JSValue success = JS_UNDEFINED, fail = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (sync) {
            if (argc > 0) rawPath = stringArg(ctx, argv[0]);
            if (op == "writeFile" || op == "appendFile") {
                if (argc > 1) isBinaryData = readDataArg(ctx, argv[1], dataBytes);
                if (argc > 2) encoding = stringArg(ctx, argv[2]);
                // writeFileSync(filePath, data, encoding, position)
                if (argc > 3) position = static_cast<long long>(numberArg(ctx, argv[3], -1.0));
            } else if (op == "readFile") {
                if (argc > 1) encoding = stringArg(ctx, argv[1]);
                // readFileSync(filePath, encoding, position, length)
                if (argc > 2) position = static_cast<long long>(numberArg(ctx, argv[2], -1.0));
                if (argc > 3) length = static_cast<long long>(numberArg(ctx, argv[3], -1.0));
            } else if (op == "truncate") {
                if (argc > 1) length = static_cast<long long>(numberArg(ctx, argv[1], 0.0));
            } else if (op == "mkdir" || op == "rmdir") {
                if (argc > 1) recursive = boolArg(ctx, argv[1], false);
            } else if (op == "copyFile" || op == "rename") {
                if (argc > 1) otherPath = stringArg(ctx, argv[1]);
            } else if (op == "unzip") {
                if (argc > 1) otherPath = stringArg(ctx, argv[1]);
            }
        } else if (argc > 0 && JS_IsObject(argv[0])) {
            auto getStr = [&](const char* key) {
                JSValue value = JS_GetPropertyStr(ctx, argv[0], key);
                std::string text = stringArg(ctx, value);
                JS_FreeValue(ctx, value);
                return text;
            };
            if (op == "copyFile") {
                rawPath = getStr("srcPath");
                otherPath = getStr("destPath");
            } else if (op == "unzip") {
                rawPath = getStr("zipFilePath");
                otherPath = getStr("targetPath");
            } else if (op == "rename") {
                rawPath = getStr("oldPath");
                otherPath = getStr("newPath");
            } else if (op == "mkdir" || op == "readdir" || op == "rmdir") {
                rawPath = getStr("dirPath");
                if (rawPath.empty()) rawPath = getStr("filePath");
            } else {
                rawPath = getStr("filePath");
                if (rawPath.empty()) rawPath = getStr("path");
            }
            encoding = getStr("encoding");
            JSValue dataValue = JS_GetPropertyStr(ctx, argv[0], "data");
            if (!JS_IsUndefined(dataValue) && !JS_IsNull(dataValue)) {
                isBinaryData = readDataArg(ctx, dataValue, dataBytes);
            }
            JS_FreeValue(ctx, dataValue);
            JSValue recursiveValue = JS_GetPropertyStr(ctx, argv[0], "recursive");
            recursive = boolArg(ctx, recursiveValue, false);
            JS_FreeValue(ctx, recursiveValue);
            JSValue positionValue = JS_GetPropertyStr(ctx, argv[0], "position");
            if (!JS_IsUndefined(positionValue) && !JS_IsNull(positionValue)) {
                position = static_cast<long long>(numberArg(ctx, positionValue, -1.0));
            }
            JS_FreeValue(ctx, positionValue);
            JSValue lengthValue = JS_GetPropertyStr(ctx, argv[0], "length");
            if (!JS_IsUndefined(lengthValue) && !JS_IsNull(lengthValue)) {
                length = static_cast<long long>(numberArg(ctx, lengthValue, -1.0));
            }
            JS_FreeValue(ctx, lengthValue);
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            fail = JS_GetPropertyStr(ctx, argv[0], "fail");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }

        auto finish = [&](bool ok, const std::string& error, JSValue result) -> JSValue {
            if (sync) {
                if (!ok) {
                    if (!JS_IsUndefined(result)) JS_FreeValue(ctx, result);
                    return JS_ThrowInternalError(ctx, "%s:fail %s", op.c_str(), error.c_str());
                }
                return result;
            }
            JSValue failed = JS_NewObject(ctx);
            if (!ok) {
                JS_SetPropertyStr(ctx, failed, "errMsg",
                                  JS_NewString(ctx,
                                               (op + ":fail " + error).c_str()));
            }
            if (ok) {
                if (JS_IsUndefined(result)) {
                    JSValue arg = JS_NewObject(ctx);
                    invoke(runtime, success, runtime->page, 1, &arg);
                    invoke(runtime, complete, runtime->page, 1, &arg);
                    JS_FreeValue(ctx, arg);
                } else {
                    invoke(runtime, success, runtime->page, 1, &result);
                    invoke(runtime, complete, runtime->page, 1, &result);
                }
            } else {
                invoke(runtime, fail, runtime->page, 1, &failed);
                invoke(runtime, complete, runtime->page, 1, &failed);
            }
            JS_FreeValue(ctx, failed);
            if (!JS_IsUndefined(result)) JS_FreeValue(ctx, result);
            JS_FreeValue(ctx, success);
            JS_FreeValue(ctx, fail);
            JS_FreeValue(ctx, complete);
            return JS_UNDEFINED;
        };

        if (rawPath.empty()) return finish(false, "empty path", JS_UNDEFINED);
        bool needOther = op == "copyFile" || op == "rename" || op == "unzip";
        bool writeOp = op == "writeFile" || op == "appendFile" || op == "mkdir" ||
                       op == "unlink" || op == "rmdir" || op == "truncate" ||
                       op == "copyFile" || op == "rename";
        std::string resolved, error;
        bool readFromPackageAllowed = true;
        (void)readFromPackageAllowed;
        if (!resolveSandboxPath(roots, rawPath, writeOp && !needOther, resolved, error)) {
            return finish(false, error, JS_UNDEFINED);
        }
        if (op == "rename") {
            // 重命名需要同时删除源文件，不能只读。
            if (!resolveSandboxPath(roots, rawPath, true, resolved, error)) {
                return finish(false, error, JS_UNDEFINED);
            }
        }
        std::string resolvedOther;
        if (needOther) {
            if (!resolveSandboxPath(roots, otherPath, true, resolvedOther, error)) {
                return finish(false, error, JS_UNDEFINED);
            }
        }

        std::error_code ec;
        if (op == "readFile") {
            std::string bytes;
            if (!readFileRange(resolved, position, length, bytes)) {
                return finish(false, "no such file or directory", JS_UNDEFINED);
            }
            JSValue dataValue = JS_UNDEFINED;
            if (sync) {
                if (encoding.empty() || encoding == "binary") {
                    dataValue = JS_NewArrayBufferCopy(
                        ctx, reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
                } else {
                    dataValue = JS_NewStringLen(ctx, bytes.data(), bytes.size());
                }
                return finish(true, error, dataValue);
            }
            dataValue = (encoding.empty() || encoding == "binary")
                            ? JS_NewArrayBufferCopy(
                                  ctx, reinterpret_cast<const uint8_t*>(bytes.data()),
                                  bytes.size())
                            : JS_NewStringLen(ctx, bytes.data(), bytes.size());
            JSValue result = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, result, "data", dataValue);
            return finish(true, error, result);
        }
        if (op == "writeFile" || op == "appendFile") {
            if (!isBinaryData) {
                return finish(false, "invalid data", JS_UNDEFINED);
            }
            if (!writeFileRange(resolved, dataBytes.data(), dataBytes.size(), position,
                                op == "appendFile")) {
                return finish(false, "write failed", JS_UNDEFINED);
            }
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "truncate") {
            if (!truncateFile(resolved, length)) {
                return finish(false, "truncate failed", JS_UNDEFINED);
            }
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "mkdir") {
            if (std::filesystem::exists(resolved, ec)) {
                if (recursive) return finish(true, error, JS_UNDEFINED);
                return finish(false, "file already exists", JS_UNDEFINED);
            }
            if (recursive) {
                std::filesystem::create_directories(resolved, ec);
            } else {
                std::filesystem::create_directory(resolved, ec);
            }
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "readdir") {
            if (!std::filesystem::is_directory(resolved, ec)) {
                return finish(false, "not a directory", JS_UNDEFINED);
            }
            std::vector<std::string> names;
            for (const auto& entry : std::filesystem::directory_iterator(resolved, ec)) {
                if (ec) break;
                names.push_back(entry.path().filename().string());
            }
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            if (sync) {
                JSValue array = JS_NewArray(ctx);
                for (size_t i = 0; i < names.size(); ++i) {
                    JS_SetPropertyUint32(ctx, array, static_cast<uint32_t>(i),
                                         JS_NewString(ctx, names[i].c_str()));
                }
                return finish(true, error, array);
            }
            JSValue files = JS_NewArray(ctx);
            for (size_t i = 0; i < names.size(); ++i) {
                JS_SetPropertyUint32(ctx, files, static_cast<uint32_t>(i),
                                     JS_NewString(ctx, names[i].c_str()));
            }
            JSValue result = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, result, "files", files);
            return finish(true, error, result);
        }
        if (op == "unlink") {
            if (!std::filesystem::is_regular_file(resolved, ec) &&
                !std::filesystem::is_symlink(resolved, ec)) {
                return finish(false, "no such file", JS_UNDEFINED);
            }
            std::filesystem::remove(resolved, ec);
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "rmdir") {
            if (!std::filesystem::is_directory(resolved, ec)) {
                return finish(false, "not a directory", JS_UNDEFINED);
            }
            if (recursive) {
                std::filesystem::remove_all(resolved, ec);
            } else {
                std::filesystem::remove(resolved, ec);
            }
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "stat") {
            auto status = std::filesystem::symlink_status(resolved, ec);
            if (ec || status.type() == std::filesystem::file_type::not_found) {
                return finish(false, "no such file or directory", JS_UNDEFINED);
            }
            const bool isDir = std::filesystem::is_directory(status);
            const bool isFile = std::filesystem::is_regular_file(status);
            const bool isSymlink = std::filesystem::is_symlink(status);
            std::uintmax_t size = isFile ? std::filesystem::file_size(resolved, ec) : 0;
            const double mtime = fileMtimeMs(resolved);
            JSValue stats = makeStats(ctx, isFile, isDir, isSymlink,
                                      static_cast<double>(size), mtime);
            if (sync) return finish(true, error, stats);
            JSValue result = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, result, "stats", stats);
            return finish(true, error, result);
        }
        if (op == "unzip") {
            std::error_code ec;
            std::filesystem::create_directories(resolvedOther, ec);
            std::string archiveError;
            if (!extractArchiveTo(resolved, resolvedOther, archiveError)) {
                return finish(false, archiveError, JS_UNDEFINED);
            }
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "access") {
            if (!std::filesystem::exists(resolved, ec)) {
                return finish(false, "no such file or directory", JS_UNDEFINED);
            }
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "copyFile") {
            if (!std::filesystem::exists(resolved, ec)) {
                return finish(false, "no such file or directory", JS_UNDEFINED);
            }
            const auto parent = std::filesystem::path(resolvedOther).parent_path();
            if (!parent.empty()) std::filesystem::create_directories(parent, ec);
            ec.clear();
            std::filesystem::copy_file(resolved, resolvedOther,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            return finish(true, error, JS_UNDEFINED);
        }
        if (op == "rename") {
            if (!std::filesystem::exists(resolved, ec)) {
                return finish(false, "no such file or directory", JS_UNDEFINED);
            }
            const auto parent = std::filesystem::path(resolvedOther).parent_path();
            if (!parent.empty()) std::filesystem::create_directories(parent, ec);
            ec.clear();
            std::filesystem::rename(resolved, resolvedOther, ec);
            if (ec) return finish(false, ec.message(), JS_UNDEFINED);
            return finish(true, error, JS_UNDEFINED);
        }
        return finish(false, "unsupported operation", JS_UNDEFINED);
    }

    // ---- 顶层文件接口：saveFile / getSavedFileList / removeSavedFile / getFileInfo ----

    static std::string savedFilesDir(JsRuntime* runtime) {
        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);
        if (roots.user.empty()) return {};
        std::string dir = roots.user + "/saved";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        return dir;
    }

    static JSValue wxSaveFile(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue pathValue = JS_GetPropertyStr(ctx, argv[0], "tempFilePath");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string tempPath = stringArg(ctx, pathValue);
        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);
        std::string resolved, error;
        std::string savedPath, failure;
        if (!resolveSandboxPath(roots, tempPath, false, resolved, error)) {
            failure = "saveFile:fail " + error;
        } else if (!std::filesystem::exists(resolved)) {
            failure = "saveFile:fail no such file or directory";
        } else {
            const std::string dir = savedFilesDir(runtime);
            if (dir.empty()) {
                failure = "saveFile:fail no user data dir";
            } else {
                std::string base = std::filesystem::path(resolved).filename().string();
                if (base.empty()) base = "file";
                char hash[32];
                std::snprintf(hash, sizeof(hash), "%016llx",
                              static_cast<unsigned long long>(
                                  std::hash<std::string>{}(resolved + tempPath)));
                savedPath = dir + "/" + hash + "-" + base;
                std::error_code ec;
                std::filesystem::copy_file(resolved, savedPath,
                                           std::filesystem::copy_options::overwrite_existing, ec);
                if (ec) failure = "saveFile:fail " + ec.message();
            }
        }
        JSValue result = JS_NewObject(ctx);
        if (failure.empty()) {
            JS_SetPropertyStr(ctx, result, "savedFilePath",
                              JS_NewString(ctx, savedPath.c_str()));
            invoke(runtime, success, runtime->page, 1, &result);
        } else {
            JS_SetPropertyStr(ctx, result, "errMsg", JS_NewString(ctx, failure.c_str()));
            invoke(runtime, fail, runtime->page, 1, &result);
        }
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, pathValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetSavedFileList(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED, fail = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            fail = JS_GetPropertyStr(ctx, argv[0], "fail");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        JSValue list = JS_NewArray(ctx);
        const std::string dir = savedFilesDir(runtime);
        if (!dir.empty()) {
            std::error_code ec;
            uint32_t index = 0;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (ec || !entry.is_regular_file()) continue;
                const std::string path = entry.path().generic_string();
                std::error_code sizeError;
                const auto size = entry.file_size(sizeError);
                JSValue item = JS_NewObject(ctx);
                JS_SetPropertyStr(ctx, item, "filePath",
                                  JS_NewString(ctx, path.c_str()));
                JS_SetPropertyStr(ctx, item, "size",
                                  JS_NewFloat64(ctx, static_cast<double>(size)));
                JS_SetPropertyStr(ctx, item, "createTime",
                                  JS_NewFloat64(ctx, fileMtimeMs(path) / 1000.0));
                JS_SetPropertyUint32(ctx, list, index++, item);
            }
        }
        JSValue result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "fileList", list);
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxRemoveSavedFile(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue pathValue = JS_GetPropertyStr(ctx, argv[0], "filePath");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string filePath = stringArg(ctx, pathValue);
        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);
        const std::string savedDir = fsWithin(roots.user, roots.user) && !roots.user.empty()
                                         ? roots.user + "/saved"
                                         : std::string();
        std::string resolved, error;
        std::string failure;
        if (!resolveSandboxPath(roots, filePath, true, resolved, error)) {
            failure = "removeSavedFile:fail " + error;
        } else if (!savedDir.empty() && !fsWithin(fsNormalize(savedDir), resolved)) {
            failure = "removeSavedFile:fail not a saved file";
        } else {
            std::error_code ec;
            if (!std::filesystem::remove(resolved, ec)) {
                failure = "removeSavedFile:fail no such file";
            }
        }
        JSValue result = JS_NewObject(ctx);
        if (failure.empty()) {
            invoke(runtime, success, runtime->page, 1, &result);
        } else {
            JS_SetPropertyStr(ctx, result, "errMsg", JS_NewString(ctx, failure.c_str()));
            invoke(runtime, fail, runtime->page, 1, &result);
        }
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, pathValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetFileInfo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue pathValue = JS_GetPropertyStr(ctx, argv[0], "filePath");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string filePath = stringArg(ctx, pathValue);
        SandboxRoots roots = makeSandboxRoots(runtime->host, runtime->packageDir);
        std::string resolved, error;
        std::string failure;
        std::uintmax_t size = 0;
        if (!resolveSandboxPath(roots, filePath, false, resolved, error)) {
            failure = "getFileInfo:fail " + error;
        } else {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(resolved, ec)) {
                failure = "getFileInfo:fail no such file";
            } else {
                size = std::filesystem::file_size(resolved, ec);
                if (ec) failure = "getFileInfo:fail " + ec.message();
            }
        }
        JSValue result = JS_NewObject(ctx);
        if (failure.empty()) {
            JS_SetPropertyStr(ctx, result, "size",
                              JS_NewFloat64(ctx, static_cast<double>(size)));
            invoke(runtime, success, runtime->page, 1, &result);
        } else {
            JS_SetPropertyStr(ctx, result, "errMsg", JS_NewString(ctx, failure.c_str()));
            invoke(runtime, fail, runtime->page, 1, &result);
        }
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, pathValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- 通用 JS 工厂与事件回调 ----

    static JSValue callGlobalFactory(JSContext* ctx, const char* name, int argc,
                                     JSValueConst* argv) {
        JSValue global = JS_GetGlobalObject(ctx);
        JSValue factory = JS_GetPropertyStr(ctx, global, name);
        JSValue result = JS_UNDEFINED;
        if (JS_IsFunction(ctx, factory)) {
            result = JS_Call(ctx, factory, JS_UNDEFINED, argc, argv);
            if (JS_IsException(result)) {
                JSValue exception = JS_GetException(ctx);
                JS_FreeValue(ctx, exception);
                result = JS_UNDEFINED;
            }
        }
        JS_FreeValue(ctx, factory);
        JS_FreeValue(ctx, global);
        return result;
    }

    static void addEventHandler(JSContext* ctx, std::vector<JSValue>& list, int argc,
                                JSValueConst* argv) {
        if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
            list.push_back(JS_DupValue(ctx, argv[0]));
        }
    }

    static void removeEventHandler(JSContext* ctx, std::vector<JSValue>& list, int argc,
                                   JSValueConst* argv) {
        if (argc <= 0 || !JS_IsFunction(ctx, argv[0])) {
            for (JSValue fn : list) JS_FreeValue(ctx, fn);
            list.clear();
            return;
        }
        for (auto it = list.begin(); it != list.end(); ++it) {
            if (JS_VALUE_GET_PTR(*it) == JS_VALUE_GET_PTR(argv[0])) {
                JS_FreeValue(ctx, *it);
                list.erase(it);
                break;
            }
        }
    }

    // ---- 选择器查询 ----

    static JSValue wxCreateSelectorQuery(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        return callGlobalFactory(ctx, "__nx_make_query", 0, nullptr);
    }

    static JSValue wxQuerySelectorNative(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        const std::string selector = argc > 0 ? stringArg(ctx, argv[0]) : std::string();
        const bool all = argc > 1 && boolArg(ctx, argv[1], false);
        JSValue callback = JS_UNDEFINED;
        if (argc > 2 && JS_IsFunction(ctx, argv[2])) {
            callback = JS_DupValue(ctx, argv[2]);
        }
        const int queryId = runtime->nextQueryId++;
        if (!JS_IsUndefined(callback)) runtime->pendingQueries[queryId] = callback;
        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->queryNodes(
            selector, all,
            [runtime, weak, rtWeak, queryId](const JsonValue& result) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, queryId, result]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    auto it = runtime->pendingQueries.find(queryId);
                    if (it == runtime->pendingQueries.end()) return;
                    JSValue cb = it->second;
                    runtime->pendingQueries.erase(it);
                    JSContext* ctx = runtime->context;
                    JSValue value = runtime->valueFromJson(
                        result.isArray() ? result : JsonValue::array());
                    invoke(runtime, cb, runtime->page, 1, &value);
                    JS_FreeValue(ctx, value);
                    JS_FreeValue(ctx, cb);
                });
            });
        return JS_UNDEFINED;
    }

    // ---- 动画与交叉观察器 ----

    static JSValue wxCreateAnimation(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        return callGlobalFactory(ctx, "__nx_make_animation", argc, argv);
    }

    static JSValue wxCreateIntersectionObserver(JSContext* ctx, JSValueConst, int argc,
                                                JSValueConst* argv) {
        return callGlobalFactory(ctx, "__nx_make_intersection_observer", argc, argv);
    }

    // ---- 页面滚动 / 帧率 / 导航栏配色 ----

    static JSValue wxPageScrollTo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue topValue = JS_GetPropertyStr(ctx, argv[0], "scrollTop");
        JSValue durationValue = JS_GetPropertyStr(ctx, argv[0], "duration");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const double top = numberArg(ctx, topValue, 0.0);
        const int duration = static_cast<int>(numberArg(ctx, durationValue, 300.0));
        runtime->host->pageScrollTo(static_cast<float>(top), duration);
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, topValue);
        JS_FreeValue(ctx, durationValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxStopPullDownRefresh(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxSetPreferredFramesPerSecond(JSContext* ctx, JSValueConst, int argc,
                                                  JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        int fps = 60;
        if (argc > 0) JS_ToInt32(ctx, &fps, argv[0]);
        runtime->host->setPreferredFramesPerSecond(fps);
        return JS_UNDEFINED;
    }

    static JSValue wxSetNavigationBarColor(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue background = JS_GetPropertyStr(ctx, argv[0], "backgroundColor");
        JSValue front = JS_GetPropertyStr(ctx, argv[0], "frontColor");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        runtime->host->setNavigationBarColor(stringArg(ctx, background),
                                             stringArg(ctx, front));
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, background);
        JS_FreeValue(ctx, front);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- 图片 ----

    static JSValue wxPreviewImage(JSContext* ctx, JSValueConst, int argc,
                                  JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue urlsValue = JS_GetPropertyStr(ctx, argv[0], "urls");
        JSValue currentValue = JS_GetPropertyStr(ctx, argv[0], "current");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        std::vector<std::string> urls;
        if (JS_IsArray(ctx, urlsValue)) {
            JSValue lengthValue = JS_GetPropertyStr(ctx, urlsValue, "length");
            int32_t length = 0;
            JS_ToInt32(ctx, &length, lengthValue);
            JS_FreeValue(ctx, lengthValue);
            for (int32_t i = 0; i < length && i < 64; ++i) {
                JSValue item = JS_GetPropertyUint32(ctx, urlsValue, static_cast<uint32_t>(i));
                if (JS_IsString(item)) urls.push_back(toStd(ctx, item));
                JS_FreeValue(ctx, item);
            }
        }
        const std::string current = stringArg(ctx, currentValue);
        if (!urls.empty()) runtime->host->previewImage(urls, current);
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, urlsValue);
        JS_FreeValue(ctx, currentValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxChooseImage(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        int count = 9;
        JSValue success = JS_UNDEFINED, fail = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue countValue = JS_GetPropertyStr(ctx, argv[0], "count");
            if (!JS_IsUndefined(countValue)) JS_ToInt32(ctx, &count, countValue);
            JS_FreeValue(ctx, countValue);
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            fail = JS_GetPropertyStr(ctx, argv[0], "fail");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        if (count <= 0 || count > 9) count = 9;
        const int pickId = runtime->nextImagePickId++;
        JsRuntime::PendingImagePick state;
        state.success = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success) : JS_UNDEFINED;
        state.fail = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        state.complete = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                      : JS_UNDEFINED;
        runtime->imagePicks[pickId] = state;
        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->chooseImage(
            count,
            [runtime, weak, rtWeak, pickId](const std::vector<std::string>& paths,
                                            const std::string& error) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, pickId, paths, error]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    auto it = runtime->imagePicks.find(pickId);
                    if (it == runtime->imagePicks.end()) return;
                    JsRuntime::PendingImagePick st = it->second;
                    runtime->imagePicks.erase(it);
                    JSContext* ctx = runtime->context;
                    if (!error.empty()) {
                        JSValue failed = JS_NewObject(ctx);
                        JS_SetPropertyStr(ctx, failed, "errMsg",
                                          JS_NewString(ctx, ("chooseImage:fail " + error).c_str()));
                        invoke(runtime, st.fail, runtime->page, 1, &failed);
                        invoke(runtime, st.complete, runtime->page, 1, &failed);
                        JS_FreeValue(ctx, failed);
                    } else {
                        JSValue result = JS_NewObject(ctx);
                        JSValue tempPaths = JS_NewArray(ctx);
                        JSValue tempFiles = JS_NewArray(ctx);
                        for (size_t i = 0; i < paths.size(); ++i) {
                            JS_SetPropertyUint32(ctx, tempPaths, static_cast<uint32_t>(i),
                                                 JS_NewString(ctx, paths[i].c_str()));
                            JSValue file = JS_NewObject(ctx);
                            JS_SetPropertyStr(ctx, file, "path",
                                              JS_NewString(ctx, paths[i].c_str()));
                            JS_SetPropertyStr(ctx, file, "size", JS_NewFloat64(ctx, 0.0));
                            JS_SetPropertyUint32(ctx, tempFiles, static_cast<uint32_t>(i), file);
                        }
                        JS_SetPropertyStr(ctx, result, "tempFilePaths", tempPaths);
                        JS_SetPropertyStr(ctx, result, "tempFiles", tempFiles);
                        invoke(runtime, st.success, runtime->page, 1, &result);
                        invoke(runtime, st.complete, runtime->page, 1, &result);
                        JS_FreeValue(ctx, result);
                    }
                    JS_FreeValue(ctx, st.success);
                    JS_FreeValue(ctx, st.fail);
                    JS_FreeValue(ctx, st.complete);
                });
            });
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetImageInfo(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue srcValue = JS_GetPropertyStr(ctx, argv[0], "src");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string src = stringArg(ctx, srcValue);
        const std::string baseDir = runtime->packageDir + "/" + dirNameOf(runtime->pagePath);
        JsonValue info = runtime->host->imageInfo(src, baseDir);
        const JsonValue* width = info.find("width");
        const bool ok = width && width->isNumber() && width->asNumber() > 0.0;
        JSValue value = runtime->valueFromJson(info);
        if (ok) {
            invoke(runtime, success, runtime->page, 1, &value);
        } else {
            JSValue failed = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, failed, "errMsg",
                              JS_NewString(ctx, "getImageInfo:fail cannot load image"));
            invoke(runtime, fail, runtime->page, 1, &failed);
            JS_FreeValue(ctx, failed);
        }
        invoke(runtime, complete, runtime->page, 1, &value);
        JS_FreeValue(ctx, value);
        JS_FreeValue(ctx, srcValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxCompressImage(JSContext* ctx, JSValueConst, int argc,
                                   JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue srcValue = JS_GetPropertyStr(ctx, argv[0], "src");
        JSValue qualityValue = JS_GetPropertyStr(ctx, argv[0], "quality");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        const std::string src = stringArg(ctx, srcValue);
        const int quality = static_cast<int>(numberArg(ctx, qualityValue, 80.0));
        const std::string baseDir = runtime->packageDir + "/" + dirNameOf(runtime->pagePath);
        const std::string output = runtime->host->compressImage(src, quality, baseDir);
        JSValue result = JS_NewObject(ctx);
        if (!output.empty()) {
            JS_SetPropertyStr(ctx, result, "tempFilePath",
                              JS_NewString(ctx, output.c_str()));
            invoke(runtime, success, runtime->page, 1, &result);
        } else {
            JS_SetPropertyStr(ctx, result, "errMsg",
                              JS_NewString(ctx, "compressImage:fail"));
            invoke(runtime, fail, runtime->page, 1, &result);
        }
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, srcValue);
        JS_FreeValue(ctx, qualityValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- 后台音频 ----

    static JSValue wxGetBackgroundAudioManager(JSContext* ctx, JSValueConst, int,
                                                JSValueConst*) {
        return callGlobalFactory(ctx, "__nx_make_bgm", 0, nullptr);
    }

    // ---- 传感器与设备 ----

    static JSValue wxStartAccelerometer(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue intervalValue = JS_GetPropertyStr(ctx, argv[0], "interval");
            if (JS_IsString(intervalValue)) {
                const std::string name = toStd(ctx, intervalValue);
                if (name == "game") runtime->accelInterval = 20.0;
                else if (name == "ui") runtime->accelInterval = 60.0;
                else runtime->accelInterval = 200.0;
            } else if (!JS_IsUndefined(intervalValue)) {
                const double ms = numberArg(ctx, intervalValue, 100.0);
                if (ms > 0.0) runtime->accelInterval = ms;
            }
            JS_FreeValue(ctx, intervalValue);
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        runtime->accelActive = true;
        runtime->lastAccelPoll = 0.0;
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxStopAccelerometer(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) runtime->accelActive = false;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (runtime && argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
            invoke(runtime, success, runtime->page, 0, nullptr);
            invoke(runtime, complete, runtime->page, 0, nullptr);
            JS_FreeValue(ctx, success);
            JS_FreeValue(ctx, complete);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxOnAccelerometerChange(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->accelCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffAccelerometerChange(JSContext* ctx, JSValueConst, int argc,
                                            JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->accelCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxStartGyroscope(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue intervalValue = JS_GetPropertyStr(ctx, argv[0], "interval");
            if (JS_IsString(intervalValue)) {
                const std::string name = toStd(ctx, intervalValue);
                if (name == "game") runtime->gyroInterval = 20.0;
                else if (name == "ui") runtime->gyroInterval = 60.0;
                else runtime->gyroInterval = 200.0;
            } else if (!JS_IsUndefined(intervalValue)) {
                const double ms = numberArg(ctx, intervalValue, 100.0);
                if (ms > 0.0) runtime->gyroInterval = ms;
            }
            JS_FreeValue(ctx, intervalValue);
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        runtime->gyroActive = true;
        runtime->lastGyroPoll = 0.0;
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxStopGyroscope(JSContext* ctx, JSValueConst, int argc,
                                   JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) runtime->gyroActive = false;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (runtime && argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
            invoke(runtime, success, runtime->page, 0, nullptr);
            invoke(runtime, complete, runtime->page, 0, nullptr);
            JS_FreeValue(ctx, success);
            JS_FreeValue(ctx, complete);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxOnGyroscopeChange(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->gyroCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffGyroscopeChange(JSContext* ctx, JSValueConst, int argc,
                                        JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->gyroCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxSetScreenBrightness(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        double value = 1.0;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue valueProp = JS_GetPropertyStr(ctx, argv[0], "value");
            value = numberArg(ctx, valueProp, 1.0);
            JS_FreeValue(ctx, valueProp);
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        value = std::max(0.0, std::min(1.0, value));
        runtime->host->setScreenBrightness(value);
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxGetScreenBrightness(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        JSValue result = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, result, "value",
                          JS_NewFloat64(ctx, runtime->host->screenBrightness()));
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    static JSValue wxOnUserCaptureScreen(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->captureCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffUserCaptureScreen(JSContext* ctx, JSValueConst, int argc,
                                          JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->captureCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOnMemoryWarning(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->memoryCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffMemoryWarning(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->memoryCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxGetBatteryInfoSync(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->batteryInfo());
    }

    static JSValue wxGetBatteryInfo(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED, complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        JSValue result = runtime->valueFromJson(runtime->host->batteryInfo());
        invoke(runtime, success, runtime->page, 1, &result);
        invoke(runtime, complete, runtime->page, 1, &result);
        JS_FreeValue(ctx, result);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- 错误与前后台事件 ----

    static JSValue wxOnError(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->errorCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffError(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->errorCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOnUnhandledRejection(JSContext* ctx, JSValueConst, int argc,
                                          JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->rejectionCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffUnhandledRejection(JSContext* ctx, JSValueConst, int argc,
                                           JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->rejectionCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOnAppShow(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->appShowCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOnWindowResize(JSContext* ctx, JSValueConst, int argc,
                                    JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->windowResizeCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffWindowResize(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->windowResizeCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffAppShow(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->appShowCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOnAppHide(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) addEventHandler(ctx, runtime->appHideCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    static JSValue wxOffAppHide(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (runtime) removeEventHandler(ctx, runtime->appHideCallbacks, argc, argv);
        return JS_UNDEFINED;
    }

    // ---- Worker（同线程独立 QuickJS 上下文） ----

    static std::string workerExceptionText(JSContext* ctx) {
        JSValue exception = JS_GetException(ctx);
        const char* text = JS_ToCString(ctx, exception);
        std::string result = text ? text : "worker script error";
        if (text) JS_FreeCString(ctx, text);
        JS_FreeValue(ctx, exception);
        return result;
    }

    static JSValue workerConsoleFn(JSContext* ctx, JSValueConst, int argc,
                                   JSValueConst* argv) {
        std::string text;
        for (int i = 0; i < argc; ++i) {
            if (i) text += " ";
            text += toStd(ctx, argv[i]);
        }
        brls::Logger::info("miniapp worker console: {}", text);
        return JS_UNDEFINED;
    }

    static JSValue workerPostMessageFn(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv) {
        auto* ws = static_cast<JsRuntime::WorkerState*>(JS_GetContextOpaque(ctx));
        if (!ws) return JS_UNDEFINED;
        std::string text = "null";
        if (argc > 0) {
            JSValue json = JS_JSONStringify(ctx, argv[0], JS_UNDEFINED, JS_UNDEFINED);
            if (JS_IsException(json)) {
                JSValue exception = JS_GetException(ctx);
                JS_FreeValue(ctx, exception);
            } else if (!JS_IsUndefined(json)) {
                const char* raw = JS_ToCString(ctx, json);
                if (raw) {
                    text = raw;
                    JS_FreeCString(ctx, raw);
                }
            }
            JS_FreeValue(ctx, json);
        }
        auto owner = ws->owner.lock();
        if (!owner) return JS_UNDEFINED;
        const int id = ws->id;
        std::weak_ptr<JsRuntime> weak = owner;
        owner->postToScript([weak, id, text]() {
            auto rt = weak.lock();
            if (!rt || !rt->context) return;
            auto it = rt->workerHandlers.find(id);
            if (it == rt->workerHandlers.end() || !JS_IsFunction(rt->context, it->second)) {
                return;
            }
            JSValue arg = rt->valueFromJsonText(text);
            invoke(rt.get(), it->second, rt->page, 1, &arg);
            JS_FreeValue(rt->context, arg);
        });
        return JS_UNDEFINED;
    }

    static JSValue workerOnMessageFn(JSContext* ctx, JSValueConst, int argc,
                                     JSValueConst* argv) {
        auto* ws = static_cast<JsRuntime::WorkerState*>(JS_GetContextOpaque(ctx));
        if (!ws) return JS_UNDEFINED;
        if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
            if (!JS_IsUndefined(ws->onMessage)) JS_FreeValue(ctx, ws->onMessage);
            ws->onMessage = JS_DupValue(ctx, argv[0]);
        }
        return JS_UNDEFINED;
    }

    static void deliverWorkerMessage(const std::shared_ptr<JsRuntime::WorkerState>& ws,
                                     const std::string& text) {
        if (!ws || !ws->context) return;
        JSContext* wctx = ws->context;
        JS_UpdateStackTop(JS_GetRuntime(wctx));
        JSValue arg = JS_ParseJSON(wctx, text.c_str(), text.size(), "<worker>");
        if (JS_IsException(arg)) {
            JSValue exception = JS_GetException(wctx);
            JS_FreeValue(wctx, exception);
            arg = JS_NewString(wctx, text.c_str());
        }
        if (JS_IsFunction(wctx, ws->onMessage)) {
            JSValue result = JS_Call(wctx, ws->onMessage, JS_UNDEFINED, 1, &arg);
            if (JS_IsException(result)) {
                brls::Logger::error("miniapp worker [{}]: {}", ws->id,
                                    workerExceptionText(wctx));
            }
            JS_FreeValue(wctx, result);
        }
        JS_FreeValue(wctx, arg);
        JSContext* jobContext = nullptr;
        JSValue job = JS_UNDEFINED;
        while (JS_ExecutePendingJob(JS_GetRuntime(wctx), &jobContext) > 0) {
            if (JS_IsException(job)) {
                brls::Logger::error("miniapp worker job: {}", workerExceptionText(wctx));
            }
            JS_FreeValue(jobContext ? jobContext : wctx, job);
        }
    }

    static JSValue wxWorkerAction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                  int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        const std::string action = toStd(ctx, data[1]);
        auto it = runtime->workers.find(id);
        if (it == runtime->workers.end()) return JS_UNDEFINED;
        if (action == "post") {
            std::string text = "null";
            if (argc > 0) {
                bool ok = false;
                text = runtime->serializeJs(argv[0], &ok);
                if (!ok) text = "null";
            }
            deliverWorkerMessage(it->second, text);
        } else if (action == "onMessage") {
            if (argc > 0 && JS_IsFunction(ctx, argv[0])) {
                auto handler = runtime->workerHandlers.find(id);
                if (handler != runtime->workerHandlers.end()) {
                    JS_FreeValue(ctx, handler->second);
                    handler->second = JS_DupValue(ctx, argv[0]);
                } else {
                    runtime->workerHandlers[id] = JS_DupValue(ctx, argv[0]);
                }
            }
        } else if (action == "onKilled") {
            // 容器不会主动杀 worker，保留空回调。
        } else if (action == "terminate") {
            runtime->workers.erase(it);
            auto handler = runtime->workerHandlers.find(id);
            if (handler != runtime->workerHandlers.end()) {
                JS_FreeValue(ctx, handler->second);
                runtime->workerHandlers.erase(handler);
            }
        }
        return JS_UNDEFINED;
    }

    static JSValue wxCreateWorker(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsString(argv[0])) return JS_UNDEFINED;
        const std::string file = toStd(ctx, argv[0]);
        std::string path = runtime->packageDir + "/" + file;
        std::string source;
        if (!readFileBytes(path, source)) {
            path = runtime->packageDir + "/" + dirNameOf(runtime->pagePath) + "/" + file;
            if (!readFileBytes(path, source)) {
                brls::Logger::warning("miniapp worker: cannot open {}", file);
                return JS_UNDEFINED;
            }
        }
        auto ws = std::make_shared<JsRuntime::WorkerState>();
        ws->owner = runtime->weak_from_this();
        ws->id = runtime->nextWorkerId++;
        ws->runtime = JS_NewRuntime();
        if (!ws->runtime) return JS_UNDEFINED;
        JS_SetMaxStackSize(ws->runtime, 2 * 1024 * 1024);
        ws->context = JS_NewContext(ws->runtime);
        if (!ws->context) return JS_UNDEFINED;
        JS_SetContextOpaque(ws->context, ws.get());
        JSContext* wctx = ws->context;
        JSValue wg = JS_GetGlobalObject(wctx);
        JSValue console = JS_NewObject(wctx);
        JSValue logFn = JS_NewCFunction(wctx, workerConsoleFn, "log", 1);
        JS_SetPropertyStr(wctx, console, "log", JS_DupValue(wctx, logFn));
        JS_SetPropertyStr(wctx, console, "info", JS_DupValue(wctx, logFn));
        JS_SetPropertyStr(wctx, console, "warn", JS_DupValue(wctx, logFn));
        JS_SetPropertyStr(wctx, console, "error", JS_DupValue(wctx, logFn));
        JS_FreeValue(wctx, logFn);
        JS_SetPropertyStr(wctx, wg, "console", console);
        JS_SetPropertyStr(wctx, wg, "postMessage",
                          JS_NewCFunction(wctx, workerPostMessageFn, "postMessage", 1));
        JSValue workerObj = JS_NewObject(wctx);
        JS_SetPropertyStr(wctx, workerObj, "postMessage",
                          JS_NewCFunction(wctx, workerPostMessageFn, "postMessage", 1));
        JS_SetPropertyStr(wctx, workerObj, "onMessage",
                          JS_NewCFunction(wctx, workerOnMessageFn, "onMessage", 1));
        JS_SetPropertyStr(wctx, wg, "worker", workerObj);
        JSValue evaluated = JS_Eval(wctx, source.c_str(), source.size(), file.c_str(),
                                    JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(evaluated)) {
            brls::Logger::error("miniapp worker {} error: {}", file,
                                workerExceptionText(wctx));
        }
        JS_FreeValue(wctx, evaluated);
        // 兼容浏览器风格：onmessage = function(e) {}
        JSValue browserHandler = JS_GetPropertyStr(wctx, wg, "onmessage");
        if (JS_IsFunction(wctx, browserHandler)) {
            if (!JS_IsUndefined(ws->onMessage)) JS_FreeValue(wctx, ws->onMessage);
            ws->onMessage = JS_DupValue(wctx, browserHandler);
        }
        JS_FreeValue(wctx, browserHandler);
        JS_FreeValue(wctx, wg);

        runtime->workers[ws->id] = ws;
        JSValue parentWorker = JS_NewObject(ctx);
        JSValue idValue = JS_NewInt32(ctx, ws->id);
        struct Entry {
            const char* name;
            const char* action;
            int length;
        };
        static const Entry entries[] = {
            {"postMessage", "post", 1},
            {"onMessage", "onMessage", 1},
            {"onProcessKilled", "onKilled", 1},
            {"terminate", "terminate", 0},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {idValue, JS_NewString(ctx, entry.action)};
            JS_SetPropertyStr(
                ctx, parentWorker, entry.name,
                JS_NewCFunctionData(ctx, wxWorkerAction, entry.length, 0, 2, data));
            JS_FreeValue(ctx, data[1]);
        }
        JS_FreeValue(ctx, idValue);
        return parentWorker;
    }

    // ---- wx.nx：Switch 硬件能力（六轴 / HD 震动 / 红外 / NFC） ----

    static double numberField(JSContext* ctx, JSValueConst object, const char* key,
                              double fallback) {
        JSValue value = JS_GetPropertyStr(ctx, object, key);
        double result = fallback;
        if (!JS_IsUndefined(value) && !JS_IsNull(value)) {
            if (JS_ToFloat64(ctx, &result, value) != 0) result = fallback;
        }
        JS_FreeValue(ctx, value);
        return result;
    }

    static JSValue wxNxMotionState(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->motionState());
    }

    static JSValue wxNxRumblePlay(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_NewBool(ctx, false);
        }
        const double lowFreq = numberField(ctx, argv[0], "lowFreq", 160.0);
        const double highFreq = numberField(ctx, argv[0], "highFreq", 320.0);
        const double lowAmp = numberField(ctx, argv[0], "lowAmp", 1.0);
        const double highAmp = numberField(ctx, argv[0], "highAmp", 1.0);
        const double duration = numberField(ctx, argv[0], "duration", 0.0);
        runtime->host->rumblePlay(lowFreq, highFreq, lowAmp, highAmp, duration);
        return JS_NewBool(ctx, true);
    }

    static JSValue wxNxRumbleStop(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->rumbleStop();
        return JS_UNDEFINED;
    }

    static JSValue wxNxIrStart(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewBool(ctx, false);
        std::string mode = "image";
        if (argc > 0) {
            if (JS_IsString(argv[0])) {
                mode = toStd(ctx, argv[0]);
            } else if (JS_IsObject(argv[0])) {
                JSValue value = JS_GetPropertyStr(ctx, argv[0], "mode");
                if (JS_IsString(value)) mode = toStd(ctx, value);
                JS_FreeValue(ctx, value);
            }
        }
        return JS_NewBool(ctx, runtime->host->irStart(mode));
    }

    static JSValue wxNxIrStop(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->irStop();
        return JS_UNDEFINED;
    }

    static JSValue wxNxIrState(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->irState());
    }

    static JSValue wxNxNfcStart(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewBool(ctx, false);
        return JS_NewBool(ctx, runtime->host->nfcStart());
    }

    static JSValue wxNxNfcStop(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (runtime && runtime->host) runtime->host->nfcStop();
        return JS_UNDEFINED;
    }

    static JSValue wxNxNfcMount(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewBool(ctx, false);
        return JS_NewBool(ctx, runtime->host->nfcMount());
    }

    static JSValue wxNxNfcUnmount(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewBool(ctx, false);
        return JS_NewBool(ctx, runtime->host->nfcUnmount());
    }

    static JSValue wxNxNfcWrite(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsString(argv[0])) {
            return JS_NewBool(ctx, false);
        }
        return JS_NewBool(ctx, runtime->host->nfcWriteAppArea(toStd(ctx, argv[0])));
    }

    static JSValue wxNxNfcState(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host) return JS_NewObject(ctx);
        return runtime->valueFromJson(runtime->host->nfcState());
    }

    // ---- canvas 2D ----

    static JSValue wxCanvasOp(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                              int magic, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (runtime) {
            runtime->canvasOp(toStd(ctx, data[0]), toStd(ctx, data[1]), ctx, argc, argv);
        }
        (void)magic;
        return JS_UNDEFINED;
    }

    static JSValue wxCreateCanvasContext(JSContext* ctx, JSValueConst, int argc,
                                         JSValueConst* argv) {
        JSValue context = JS_NewObject(ctx);
        JSValue id = JS_NewString(ctx, argc > 0 ? toStd(ctx, argv[0]).c_str() : "");
        JS_SetPropertyStr(ctx, context, "id", JS_DupValue(ctx, id));

        struct Entry {
            const char* name;
            const char* kind;
            int length;
        };
        static const Entry entries[] = {
            {"draw", "draw", 0},
            {"setFillStyle", "setFillStyle", 1},
            {"setStrokeStyle", "setStrokeStyle", 1},
            {"setLineWidth", "setLineWidth", 1},
            {"setFontSize", "setFontSize", 1},
            {"setTextAlign", "setTextAlign", 1},
            {"setTextBaseline", "noop", 1},
            {"setGlobalAlpha", "setGlobalAlpha", 1},
            {"setLineCap", "noop", 1},
            {"setLineJoin", "noop", 1},
            {"setMiterLimit", "noop", 1},
            {"setShadow", "noop", 4},
            {"fillRect", "fillRect", 4},
            {"strokeRect", "strokeRect", 4},
            {"clearRect", "clearRect", 4},
            {"beginPath", "beginPath", 0},
            {"closePath", "closePath", 0},
            {"moveTo", "moveTo", 2},
            {"lineTo", "lineTo", 2},
            {"arc", "arc", 5},
            {"rect", "rect", 4},
            {"fill", "fill", 0},
            {"stroke", "stroke", 0},
            {"fillText", "fillText", 3},
            {"drawImage", "drawImage", 5},
            {"drawIrCamera", "drawIrCamera", 4},
            {"save", "save", 0},
            {"restore", "restore", 0},
            {"translate", "translate", 2},
            {"scale", "scale", 2},
            {"rotate", "rotate", 1},
        };
        for (const auto& entry : entries) {
            JSValue data[2] = {id, JS_NewString(ctx, entry.kind)};
            JSValue fn = JS_NewCFunctionData(ctx, wxCanvasOp, entry.length, 0, 2, data);
            JS_FreeValue(ctx, data[1]);
            JS_SetPropertyStr(ctx, context, entry.name, fn);
        }
        JS_FreeValue(ctx, id);
        return context;
    }

    // ---- 离屏画布与画布导出 ----

    static JSValue wxOffscreenGetContext(JSContext* ctx, JSValueConst, int, JSValueConst*,
                                         int, JSValue* data) {
        JSValue idValue = (data && JS_IsString(data[0])) ? JS_DupValue(ctx, data[0])
                                                         : JS_NewString(ctx, "");
        // 复用屏幕画布的绘制指令构造，id 用 "__offscreen_N" 与屏幕节点区分开。
        JSValue context = wxCreateCanvasContext(ctx, JS_UNDEFINED, 1, &idValue);
        JS_FreeValue(ctx, idValue);
        return context;
    }

    static JSValue wxCreateOffscreenCanvas(JSContext* ctx, JSValueConst, int argc,
                                            JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int width = 300;
        int height = 150;
        if (argc > 0 && JS_IsObject(argv[0])) {
            JSValue widthValue = JS_GetPropertyStr(ctx, argv[0], "width");
            JSValue heightValue = JS_GetPropertyStr(ctx, argv[0], "height");
            width = static_cast<int>(numberArg(ctx, widthValue, 300.0));
            height = static_cast<int>(numberArg(ctx, heightValue, 150.0));
            JS_FreeValue(ctx, widthValue);
            JS_FreeValue(ctx, heightValue);
        }
        const std::string id = "__offscreen_" + std::to_string(runtime->nextOffscreenId++);
        JSValue canvas = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, canvas, "_canvasId", JS_NewString(ctx, id.c_str()));
        JS_SetPropertyStr(ctx, canvas, "width", JS_NewInt32(ctx, width));
        JS_SetPropertyStr(ctx, canvas, "height", JS_NewInt32(ctx, height));
        JSValue data[1] = {JS_NewString(ctx, id.c_str())};
        JS_SetPropertyStr(ctx, canvas, "getContext",
                          JS_NewCFunctionData(ctx, wxOffscreenGetContext, 1, 0, 1, data));
        JS_FreeValue(ctx, data[0]);
        return canvas;
    }

    static JSValue wxCanvasToTempFilePath(JSContext* ctx, JSValueConst, int argc,
                                          JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || !runtime->host || argc <= 0 || !JS_IsObject(argv[0])) {
            return JS_UNDEFINED;
        }
        JSValue canvasIdValue = JS_GetPropertyStr(ctx, argv[0], "canvasId");
        JSValue canvasValue = JS_GetPropertyStr(ctx, argv[0], "canvas");
        JSValue destWidthValue = JS_GetPropertyStr(ctx, argv[0], "destWidth");
        JSValue destHeightValue = JS_GetPropertyStr(ctx, argv[0], "destHeight");
        JSValue success = JS_GetPropertyStr(ctx, argv[0], "success");
        JSValue fail = JS_GetPropertyStr(ctx, argv[0], "fail");
        JSValue complete = JS_GetPropertyStr(ctx, argv[0], "complete");

        std::string canvasId = stringArg(ctx, canvasIdValue);
        if (canvasId.empty() && JS_IsObject(canvasValue)) {
            JSValue innerId = JS_GetPropertyStr(ctx, canvasValue, "_canvasId");
            canvasId = stringArg(ctx, innerId);
            JS_FreeValue(ctx, innerId);
        }
        const int destWidth = static_cast<int>(numberArg(ctx, destWidthValue, 0.0));
        const int destHeight = static_cast<int>(numberArg(ctx, destHeightValue, 0.0));
        // 离屏画布的逻辑尺寸在 canvas 对象上，屏幕画布由宿主按节点尺寸处理。
        int sourceWidth = 0;
        int sourceHeight = 0;
        if (JS_IsObject(canvasValue)) {
            JSValue widthValue = JS_GetPropertyStr(ctx, canvasValue, "width");
            JSValue heightValue = JS_GetPropertyStr(ctx, canvasValue, "height");
            sourceWidth = static_cast<int>(numberArg(ctx, widthValue, 0.0));
            sourceHeight = static_cast<int>(numberArg(ctx, heightValue, 0.0));
            JS_FreeValue(ctx, widthValue);
            JS_FreeValue(ctx, heightValue);
        }

        JSValue successDup = JS_IsFunction(ctx, success) ? JS_DupValue(ctx, success)
                                                         : JS_UNDEFINED;
        JSValue failDup = JS_IsFunction(ctx, fail) ? JS_DupValue(ctx, fail) : JS_UNDEFINED;
        JSValue completeDup = JS_IsFunction(ctx, complete) ? JS_DupValue(ctx, complete)
                                                           : JS_UNDEFINED;
        std::weak_ptr<bool> weak = runtime->alive;
        std::weak_ptr<JsRuntime> rtWeak = runtime->weak_from_this();
        runtime->host->exportCanvas(
            canvasId, sourceWidth, sourceHeight, destWidth, destHeight,
            [runtime, weak, rtWeak, successDup, failDup, completeDup](bool ok,
                                                                     const std::string& result) {
                auto rt = rtWeak.lock();
                if (!rt) return;
                rt->postToScript([runtime, weak, ok, result, successDup, failDup,
                                  completeDup]() {
                    auto token = weak.lock();
                    if (!token || !*token || !runtime->context) return;
                    JSContext* ctx = runtime->context;
                    JSValue payload = JS_NewObject(ctx);
                    if (ok) {
                        JS_SetPropertyStr(ctx, payload, "tempFilePath",
                                          JS_NewString(ctx, result.c_str()));
                        invoke(runtime, successDup, runtime->page, 1, &payload);
                    } else {
                        JS_SetPropertyStr(
                            ctx, payload, "errMsg",
                            JS_NewString(ctx,
                                         ("canvasToTempFilePath:fail " + result).c_str()));
                        invoke(runtime, failDup, runtime->page, 1, &payload);
                    }
                    invoke(runtime, completeDup, runtime->page, 1, &payload);
                    JS_FreeValue(ctx, payload);
                    JS_FreeValue(ctx, successDup);
                    JS_FreeValue(ctx, failDup);
                    JS_FreeValue(ctx, completeDup);
                });
            });
        JS_FreeValue(ctx, canvasIdValue);
        JS_FreeValue(ctx, canvasValue);
        JS_FreeValue(ctx, destWidthValue);
        JS_FreeValue(ctx, destHeightValue);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, fail);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- WebSocket 全局接口（作用于最近一次 connectSocket） ----

    static JSValue wxGlobalSocketOn(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                    int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc <= 0 || !JS_IsFunction(ctx, argv[0])) return JS_UNDEFINED;
        const std::string event = toStd(ctx, data[0]);
        JSValue* target = nullptr;
        if (event == "open") target = &runtime->globalSocketHandlers.onOpen;
        else if (event == "message") target = &runtime->globalSocketHandlers.onMessage;
        else if (event == "error") target = &runtime->globalSocketHandlers.onError;
        else if (event == "close") target = &runtime->globalSocketHandlers.onClose;
        if (!target) return JS_UNDEFINED;
        JS_FreeValue(ctx, *target);
        *target = JS_DupValue(ctx, argv[0]);
        return JS_UNDEFINED;
    }

    static JSValue wxGlobalSocketSend(JSContext* ctx, JSValueConst, int argc,
                                      JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || runtime->defaultSocketId == 0 || argc <= 0) return JS_UNDEFINED;
        std::string payload;
        if (JS_IsString(argv[0])) {
            payload = toStd(ctx, argv[0]);
        } else if (JS_IsObject(argv[0])) {
            JSValue dataValue = JS_GetPropertyStr(ctx, argv[0], "data");
            if (JS_IsString(dataValue)) {
                payload = toStd(ctx, dataValue);
            } else if (!JS_IsUndefined(dataValue)) {
                bool ok = false;
                payload = runtime->serializeJs(dataValue, &ok);
            }
            JS_FreeValue(ctx, dataValue);
        }
        runtime->sendSocket(runtime->defaultSocketId, payload);
        return JS_UNDEFINED;
    }

    static JSValue wxGlobalSocketClose(JSContext* ctx, JSValueConst, int argc,
                                       JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        JSValue success = JS_UNDEFINED;
        JSValue complete = JS_UNDEFINED;
        if (argc > 0 && JS_IsObject(argv[0])) {
            success = JS_GetPropertyStr(ctx, argv[0], "success");
            complete = JS_GetPropertyStr(ctx, argv[0], "complete");
        }
        if (runtime->defaultSocketId != 0) {
            runtime->closeSocket(runtime->defaultSocketId);
            runtime->defaultSocketId = 0;
        }
        invoke(runtime, success, runtime->page, 0, nullptr);
        invoke(runtime, complete, runtime->page, 0, nullptr);
        JS_FreeValue(ctx, success);
        JS_FreeValue(ctx, complete);
        return JS_UNDEFINED;
    }

    // ---- WebSocket ----

    static JSValue wxSocketOn(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                              int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        if (runtime && argc > 0 && JS_IsFunction(ctx, argv[0])) {
            runtime->setSocketHandler(id, toStd(ctx, data[1]), argv[0]);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxSocketAction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv,
                                  int, JSValue* data) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, data[0]);
        const std::string action = toStd(ctx, data[1]);
        if (action == "send") {
            std::string payload;
            if (argc > 0) {
                if (JS_IsString(argv[0])) {
                    payload = toStd(ctx, argv[0]);
                } else {
                    JSValue dataValue = JS_GetPropertyStr(ctx, argv[0], "data");
                    payload = toStd(ctx, dataValue);
                    if (!JS_IsString(dataValue)) {
                        bool ok = false;
                        payload = runtime->serializeJs(dataValue, &ok);
                    }
                    JS_FreeValue(ctx, dataValue);
                }
            }
            runtime->sendSocket(id, payload);
        } else if (action == "close") {
            runtime->closeSocket(id);
        }
        return JS_UNDEFINED;
    }

    static JSValue wxConnectSocket(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        JSValue task = JS_NewObject(ctx);
        if (!runtime || argc <= 0 || !JS_IsObject(argv[0])) return task;

        JSValue urlValue = JS_GetPropertyStr(ctx, argv[0], "url");
        const std::string url = toStd(ctx, urlValue);
        JS_FreeValue(ctx, urlValue);
        if (url.empty()) return task;

        const int id = runtime->openSocket(url);
        runtime->defaultSocketId = id;
        JSValue idValue = JS_NewInt32(ctx, id);
        JS_SetPropertyStr(ctx, task, "socketId", JS_DupValue(ctx, idValue));

        struct Binding {
            const char* name;
            const char* event;
        };
        static const Binding kEvents[] = {
            {"onOpen", "open"},
            {"onMessage", "message"},
            {"onError", "error"},
            {"onClose", "close"},
        };
        for (const auto& binding : kEvents) {
            JSValue data[2] = {idValue, JS_NewString(ctx, binding.event)};
            JS_SetPropertyStr(ctx, task, binding.name,
                              JS_NewCFunctionData(ctx, wxSocketOn, 1, 0, 2, data));
            JS_FreeValue(ctx, data[1]);
        }
        struct Action {
            const char* name;
            const char* action;
            int length;
        };
        static const Action kActions[] = {
            {"send", "send", 1},
            {"close", "close", 0},
        };
        for (const auto& binding : kActions) {
            JSValue data[2] = {idValue, JS_NewString(ctx, binding.action)};
            JS_SetPropertyStr(ctx, task, binding.name,
                              JS_NewCFunctionData(ctx, wxSocketAction, binding.length, 0, 2,
                                                  data));
            JS_FreeValue(ctx, data[1]);
        }
        JS_FreeValue(ctx, idValue);
        return task;
    }

    // ---- 音频（wx.createInnerAudioContext） ----

    static JSValue wxAudioCreate(JSContext* ctx, JSValueConst, int, JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_NewInt32(ctx, 0);
        return JS_NewInt32(ctx, runtime->createAudioContext());
    }

    static JSValue wxAudioAction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc < 2) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, argv[0]);
        const std::string action = toStd(ctx, argv[1]);
        double value = 0.0;
        std::string text;
        if (argc > 2) {
            if (JS_IsString(argv[2])) {
                text = toStd(ctx, argv[2]);
            } else {
                value = numberArg(ctx, argv[2]);
            }
        }
        if (argc > 3) text = toStd(ctx, argv[3]);
        runtime->audioAction(id, action, value, text);
        return JS_UNDEFINED;
    }

    static JSValue wxAudioOn(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc < 2) return JS_UNDEFINED;
        int id = 0;
        JS_ToInt32(ctx, &id, argv[0]);
        runtime->setAudioHandler(id, toStd(ctx, argv[1]), argc > 2 ? argv[2] : JS_UNDEFINED);
        return JS_UNDEFINED;
    }

    static JSValue wxAudioNumber(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
        JsRuntime* runtime = self(ctx);
        if (!runtime || argc < 2) return JS_NewFloat64(ctx, 0.0);
        int id = 0;
        JS_ToInt32(ctx, &id, argv[0]);
        return JS_NewFloat64(ctx, runtime->audioNumber(id, toStd(ctx, argv[1])));
    }

    static JSValue wxCreateInnerAudioContext(JSContext* ctx, JSValueConst, int,
                                             JSValueConst*) {
        JsRuntime* runtime = self(ctx);
        if (!runtime) return JS_NewObject(ctx);
        const int id = runtime->createAudioContext();

        JSValue global = JS_GetGlobalObject(ctx);
        JSValue factory = JS_GetPropertyStr(ctx, global, "__nx_make_audio");
        JSValue arg = JS_NewInt32(ctx, id);
        JSValue result = JS_Call(ctx, factory, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);
        if (JS_IsException(result)) {
            logException(runtime, "createInnerAudioContext");
            JS_FreeValue(ctx, result);
            result = JS_NewObject(ctx);
        }
        JS_FreeValue(ctx, factory);
        JS_FreeValue(ctx, global);
        return result;
    }
};

JsRuntime::JsRuntime(JsRuntimeHost* host, std::string packageDir, std::string pagePath,
                     std::string appSource)
    : host(host),
      packageDir(std::move(packageDir)),
      pagePath(std::move(pagePath)),
      appSource(std::move(appSource)) {}

void JsRuntime::setTaskPoster(TaskPoster value) { poster = std::move(value); }

void JsRuntime::postToScript(std::function<void()> task) {
    if (!task) return;
    std::weak_ptr<JsRuntime> weak = weak_from_this();
    auto runner = [weak, task = std::move(task)]() mutable {
        auto runtime = weak.lock();
        if (!runtime) return;
        std::lock_guard<std::recursive_timed_mutex> lock(runtime->mutex);
        if (!runtime->context) return;
        runtime->syncStackTop();
        task();
    };
    if (poster) {
        poster(std::move(runner));
    } else {
        runner();
    }
}

JsRuntime::~JsRuntime() {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    if (alive) *alive = false;
    if (context) {
        clearTimers();
        for (JSValue fn : networkCallbacks) JS_FreeValue(context, fn);
        networkCallbacks.clear();
        auto freeList = [&](std::vector<JSValue>& list) {
            for (JSValue fn : list) JS_FreeValue(context, fn);
            list.clear();
        };
        freeList(errorCallbacks);
        freeList(rejectionCallbacks);
        freeList(appShowCallbacks);
        freeList(appHideCallbacks);
        freeList(windowResizeCallbacks);
        freeList(themeCallbacks);
        JS_FreeValue(context, globalSocketHandlers.onOpen);
        JS_FreeValue(context, globalSocketHandlers.onMessage);
        JS_FreeValue(context, globalSocketHandlers.onError);
        JS_FreeValue(context, globalSocketHandlers.onClose);
        freeList(accelCallbacks);
        freeList(gyroCallbacks);
        freeList(captureCallbacks);
        freeList(memoryCallbacks);
        for (auto& entry : requests) {
            JS_FreeValue(context, entry.second.onHeadersReceived);
            JS_FreeValue(context, entry.second.success);
            JS_FreeValue(context, entry.second.fail);
            JS_FreeValue(context, entry.second.complete);
        }
        requests.clear();
        for (auto& entry : downloads) {
            JS_FreeValue(context, entry.second.onProgressUpdate);
            JS_FreeValue(context, entry.second.success);
            JS_FreeValue(context, entry.second.fail);
            JS_FreeValue(context, entry.second.complete);
        }
        downloads.clear();
        for (auto& entry : uploads) {
            JS_FreeValue(context, entry.second.onProgressUpdate);
            JS_FreeValue(context, entry.second.success);
            JS_FreeValue(context, entry.second.fail);
            JS_FreeValue(context, entry.second.complete);
        }
        uploads.clear();
        for (auto& entry : pendingQueries) JS_FreeValue(context, entry.second);
        pendingQueries.clear();
        for (auto& entry : imagePicks) {
            JS_FreeValue(context, entry.second.success);
            JS_FreeValue(context, entry.second.fail);
            JS_FreeValue(context, entry.second.complete);
        }
        imagePicks.clear();
        workers.clear();
        for (auto& entry : workerHandlers) JS_FreeValue(context, entry.second);
        workerHandlers.clear();
        for (auto& entry : audioHandlers) {
            AudioHandlers& handlers = entry.second;
            for (JSValue* slot : {&handlers.onPlay, &handlers.onPause, &handlers.onStop,
                                  &handlers.onEnded, &handlers.onCanplay, &handlers.onError,
                                  &handlers.onSeeked, &handlers.onTimeUpdate}) {
                JS_FreeValue(context, *slot);
            }
        }
        audioHandlers.clear();
        for (const auto& entry : audios) {
            if (host) host->audioControl(std::to_string(entry.first), "destroy");
        }
        audios.clear();
        for (auto& entry : expressionCache) {
            JS_FreeValue(context, entry.second);
        }
        expressionCache.clear();
        if (pageRegistered) JS_FreeValue(context, page);
        if (appRegistered) JS_FreeValue(context, app);
        page = JS_UNDEFINED;
        app = JS_UNDEFINED;
        JS_FreeContext(context);
        context = nullptr;
    }
    if (runtime) {
        JS_FreeRuntime(runtime);
        runtime = nullptr;
    }
}

bool JsRuntime::createContext(std::string& error) {
    runtime = JS_NewRuntime();
    if (!runtime) {
        error = "failed to create QuickJS runtime";
        return false;
    }
    JS_SetMaxStackSize(runtime, 2 * 1024 * 1024);

    context = JS_NewContext(runtime);
    if (!context) {
        error = "failed to create QuickJS context";
        return false;
    }
    JS_SetContextOpaque(context, this);
    installGlobals();
    installWx();
    return true;
}

bool JsRuntime::initialize(const std::string& script, const std::string& filename,
                           std::string& error) {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    if (!createContext(error)) return false;
    syncStackTop();

    if (!appSource.empty()) {
        std::string appMessage;
        if (!evaluateScript(appSource, "app.js", appMessage)) {
            // app.js 出错不应阻塞页面加载。
            brls::Logger::warning("miniapp: app.js error: {}", appMessage);
        }
    }
    brls::Logger::info("miniapp: page '{}' app.js evaluated", filename);

    if (!evaluateScript(script, filename, error)) return false;
    brls::Logger::info("miniapp: page '{}' script evaluated", filename);
    if (!finishPage(error)) return false;
    brls::Logger::info("miniapp: page '{}' runtime ready", filename);
    return true;
}

bool JsRuntime::evaluateScript(const std::string& source, const std::string& filename,
                               std::string& error) {
    JSValue result = JS_Eval(context, source.c_str(), source.size(), filename.c_str(),
                             JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(result)) {
        error = "script error: " + exceptionText();
        JS_FreeValue(context, result);
        return false;
    }
    JS_FreeValue(context, result);
    drainJobs();
    return true;
}

bool JsRuntime::finishPage(std::string& error) {
    if (!pageRegistered) {
        error = "index.js did not call Page()";
        return false;
    }

    JSValue pageData = JS_GetPropertyStr(context, page, "data");
    if (!JS_IsObject(pageData)) {
        JS_FreeValue(context, pageData);
        pageData = JS_NewObject(context);
        JS_SetPropertyStr(context, page, "data", JS_DupValue(context, pageData));
    }
    JS_FreeValue(context, pageData);

    JS_SetPropertyStr(context, page, "setData",
                      JS_NewCFunction(context, RuntimeBridge::jsSetData, "setData", 2));
    JS_SetPropertyStr(context, page, "route",
                      JS_NewString(context, pagePath.c_str()));

    refreshData();
    // app.onLaunch 在每份运行时初始化时触发一次，和页面 onLoad 顺序一致。
    if (appRegistered) {
        JSValue launch = JS_GetPropertyStr(context, app, "onLaunch");
        if (JS_IsFunction(context, launch)) {
            JSValue options = JS_NewObject(context);
            JS_SetPropertyStr(context, options, "path",
                              JS_NewString(context, pagePath.c_str()));
            JS_SetPropertyStr(context, options, "query", JS_NewObject(context));
            JS_SetPropertyStr(context, options, "scene", JS_NewInt32(context, 1001));
            callJsFunction(launch, app, 1, &options, "onLaunch");
            JS_FreeValue(context, options);
        }
        JS_FreeValue(context, launch);
    }
    return true;
}

bool JsRuntime::hasHandler(const std::string& name) const {
    if (!context || !pageRegistered || name.empty()) return false;
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    JSValue value = JS_GetPropertyStr(context, page, name.c_str());
    bool result = JS_IsFunction(context, value);
    JS_FreeValue(context, value);
    return result;
}

bool JsRuntime::callLifecycle(const std::string& name, const JsonValue* query) {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    syncStackTop();
    if (!context || !pageRegistered) return false;
    JSValue fn = JS_GetPropertyStr(context, page, name.c_str());
    if (!JS_IsFunction(context, fn)) {
        JS_FreeValue(context, fn);
        return false;
    }
    bool ok = true;
    if (query && (name == "onLoad" || name == "onShow")) {
        JSValue arg = valueFromJson(*query);
        ok = callJsFunction(fn, page, 1, &arg, name);
        JS_FreeValue(context, arg);
    } else {
        ok = callJsFunction(fn, page, 0, nullptr, name);
    }
    JS_FreeValue(context, fn);
    return ok;
}

bool JsRuntime::dispatchEvent(const std::string& handler, const std::string& type,
                              const std::map<std::string, std::string>& dataset,
                              const JsonValue& detail) {
    // 事件在 UI 线程派发：最多等 8ms 拿脚本锁，拿不到就丢弃这次事件，
    // 不把输入卡在脚本线程上（8ms 仍在人眼可接受的一帧内）。
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(8))) {
        brls::Logger::debug("miniapp: dispatch {} skipped, script busy", handler);
        return false;
    }
    syncStackTop();
    if (!context || !pageRegistered || handler.empty()) return false;
    JSValue fn = JS_GetPropertyStr(context, page, handler.c_str());
    if (!JS_IsFunction(context, fn)) {
        JS_FreeValue(context, fn);
        return false;
    }
    JSValue event = makeEventValue(type, dataset, detail);
    bool ok = callJsFunction(fn, page, 1, &event, handler);
    JS_FreeValue(context, event);
    JS_FreeValue(context, fn);
    return ok;
}

bool JsRuntime::dispatchKey(const std::string& key, bool& consumed) {
    consumed = false;
    // 按键在 UI 线程派发：脚本线程正忙时按「未消费」处理，让焦点导航继续可用。
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(8))) return false;
    syncStackTop();
    if (!context || !pageRegistered || key.empty()) return false;
    JSValue fn = JS_GetPropertyStr(context, page, "onKeyDown");
    if (!JS_IsFunction(context, fn)) {
        JS_FreeValue(context, fn);
        return false;
    }
    JSValue event = JS_NewObject(context);
    JS_SetPropertyStr(context, event, "type", JS_NewString(context, "keydown"));
    JS_SetPropertyStr(context, event, "timeStamp",
                      JS_NewFloat64(context, nowMilliseconds()));
    JS_SetPropertyStr(context, event, "key", JS_NewString(context, key.c_str()));
    JSValue result = JS_Call(context, fn, page, 1, &event);
    if (JS_IsException(result)) {
        reportScriptError(exceptionText(), false);
        JS_FreeValue(context, result);
        JS_FreeValue(context, event);
        JS_FreeValue(context, fn);
        drainJobs();
        return true;
    }
    int truthy = JS_ToBool(context, result);
    consumed = truthy > 0;
    JS_FreeValue(context, result);
    JS_FreeValue(context, event);
    JS_FreeValue(context, fn);
    drainJobs();
    return true;
}

bool JsRuntime::callJsFunction(JSValue fn, JSValue thisValue, int argc, JSValue* argv,
                               const std::string& what) {
    if (!context || !JS_IsFunction(context, fn)) return false;
    (void)what;
    JSValue result = JS_Call(context, fn, thisValue, argc, argv);
    if (JS_IsException(result)) {
        reportScriptError(exceptionText(), false);
        JS_FreeValue(context, result);
        drainJobs();
        return false;
    }
    JS_FreeValue(context, result);
    drainJobs();
    return true;
}

void JsRuntime::refreshData() {
    if (!context || !pageRegistered) return;
    JSValue pageData = JS_GetPropertyStr(context, page, "data");
    bool ok = false;
    std::string text = serializeJs(pageData, &ok);
    JS_FreeValue(context, pageData);
    if (!ok) return;
    std::string parseError;
    JsonValue parsed = parseJson(text, &parseError);
    if (parseError.empty()) {
        data_ = std::move(parsed);
        // UI 线程靠版本号判断要不要重新取一份 data 快照。
        dataVersion_.fetch_add(1, std::memory_order_relaxed);
    }
}

JsonValue JsRuntime::dataCopy() const {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    return data_;
}

bool JsRuntime::tryDataCopy(JsonValue& out, int timeoutMs) const {
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(timeoutMs))) return false;
    out = data_;
    return true;
}

void JsRuntime::drainJobs() {
    if (!runtime || !context) return;
    JSContext* jobContext = nullptr;
    JSValue job = JS_UNDEFINED;
    while (JS_ExecutePendingJob(runtime, &jobContext) > 0) {
        if (JS_IsException(job)) {
            reportScriptError(exceptionText(), true);
        }
        JS_FreeValue(jobContext ? jobContext : context, job);
    }
}

void JsRuntime::reportScriptError(const std::string& message, bool rejection) {
    brls::Logger::error("miniapp js [{}]: {}", rejection ? "unhandledRejection" : "error", message);
    // 调试面板的 JS 日志页也保留异常，真机上不用连 nxlink 就能看到。
    appendDebugLog(2, 1, std::string(rejection ? "[未处理拒绝] " : "[异常] ") + message);
    if (!context || insideErrorHandler) return;
    const auto& list = rejection ? rejectionCallbacks : errorCallbacks;
    if (list.empty()) return;
    insideErrorHandler = true;
    JSValue arg = JS_NewString(context, message.c_str());
    const std::vector<JSValue> snapshot = list;
    for (JSValue fn : snapshot) {
        JSValue dup = JS_DupValue(context, fn);
        callJsFunction(dup, page, 1, &arg, rejection ? "onUnhandledRejection" : "onError");
        JS_FreeValue(context, dup);
    }
    JS_FreeValue(context, arg);
    insideErrorHandler = false;
}

bool JsRuntime::dispatchLifecycle(const std::string& name, const JsonValue* arg) {
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(8))) return false;
    syncStackTop();
    if (!context || !pageRegistered) return false;
    JSValue fn = JS_GetPropertyStr(context, page, name.c_str());
    if (!JS_IsFunction(context, fn)) {
        JS_FreeValue(context, fn);
        return false;
    }
    bool ok = true;
    if (arg) {
        JSValue value = valueFromJson(*arg);
        ok = callJsFunction(fn, page, 1, &value, name);
        JS_FreeValue(context, value);
    } else {
        ok = callJsFunction(fn, page, 0, nullptr, name);
    }
    JS_FreeValue(context, fn);
    return ok;
}

void JsRuntime::dispatchAppEvent(bool show) {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    syncStackTop();
    if (!context) return;
    JSValue options = JS_NewObject(context);
    JS_SetPropertyStr(context, options, "path", JS_NewString(context, pagePath.c_str()));
    JS_SetPropertyStr(context, options, "query", JS_NewObject(context));
    JS_SetPropertyStr(context, options, "scene", JS_NewInt32(context, 1001));
    const char* method = show ? "onShow" : "onHide";
    if (appRegistered) {
        JSValue fn = JS_GetPropertyStr(context, app, method);
        if (JS_IsFunction(context, fn)) {
            callJsFunction(fn, app, 1, &options, method);
        }
        JS_FreeValue(context, fn);
    }
    const std::vector<JSValue> snapshot =
        show ? appShowCallbacks : appHideCallbacks;
    for (JSValue fn : snapshot) {
        JSValue dup = JS_DupValue(context, fn);
        callJsFunction(dup, page, 1, &options, method);
        JS_FreeValue(context, dup);
    }
    JS_FreeValue(context, options);
}

void JsRuntime::appendDebugLog(int level, int kind, const std::string& text) {
    std::lock_guard<std::mutex> lock(debugMutex);
    DebugEntry entry;
    entry.time = nowMilliseconds();
    entry.level = level;
    entry.kind = kind;
    entry.text = text;
    debugRing.push_back(std::move(entry));
    while (debugRing.size() > 600) debugRing.pop_front();
}

std::vector<JsRuntime::DebugEntry> JsRuntime::debugEntries(int maxEntries) const {
    std::lock_guard<std::mutex> lock(debugMutex);
    std::vector<DebugEntry> result;
    const int count = std::min<int>(maxEntries, static_cast<int>(debugRing.size()));
    result.reserve(static_cast<size_t>(count));
    const size_t begin = debugRing.size() - static_cast<size_t>(count);
    for (size_t i = begin; i < debugRing.size(); ++i) {
        result.push_back(debugRing[i]);
    }
    return result;
}

void JsRuntime::clearDebugLogs() {
    std::lock_guard<std::mutex> lock(debugMutex);
    debugRing.clear();
}

JsonValue JsRuntime::parseJsonSafe(const std::string& text) {
    std::string error;
    return parseJson(text, &error);
}

void JsRuntime::dispatchWindowResize(double width, double height) {
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    syncStackTop();
    if (!context || windowResizeCallbacks.empty()) return;
    JSValue event = JS_NewObject(context);
    JS_SetPropertyStr(context, event, "size", JS_NewObject(context));
    JSValue size = JS_GetPropertyStr(context, event, "size");
    JS_SetPropertyStr(context, size, "windowWidth", JS_NewFloat64(context, width));
    JS_SetPropertyStr(context, size, "windowHeight", JS_NewFloat64(context, height));
    JS_FreeValue(context, size);
    const std::vector<JSValue> snapshot = windowResizeCallbacks;
    for (JSValue fn : snapshot) {
        JSValue dup = JS_DupValue(context, fn);
        callJsFunction(dup, page, 1, &event, "onWindowResize");
        JS_FreeValue(context, dup);
    }
    JS_FreeValue(context, event);
}

std::string JsRuntime::exceptionText() {
    if (!context) return "no context";
    JSValue exception = JS_GetException(context);
    std::string message = toStd(context, exception);
    JS_FreeValue(context, exception);
    if (message.empty()) message = "unknown script error";
    return message;
}

void JsRuntime::syncStackTop() {
    if (context) JS_UpdateStackTop(JS_GetRuntime(context));
}

std::string JsRuntime::serializeJs(JSValue value, bool* ok) {
    if (ok) *ok = false;
    if (!context) return "null";
    if (JS_IsUndefined(value)) return "null";
    JSValue json = JS_JSONStringify(context, value, JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(json)) {
        brls::Logger::error("miniapp js [stringify]: {}", exceptionText());
        JS_FreeValue(context, json);
        return "null";
    }
    if (JS_IsUndefined(json)) {
        JS_FreeValue(context, json);
        return "null";
    }
    std::string text = toStd(context, json);
    JS_FreeValue(context, json);
    if (ok) *ok = true;
    return text;
}

JSValue JsRuntime::valueFromJsonText(const std::string& text) {
    if (!context) return JS_UNDEFINED;
    JSValue value = JS_ParseJSON(context, text.c_str(), text.size(), "<json>");
    if (JS_IsException(value)) {
        JSValue exception = JS_GetException(context);
        JS_FreeValue(context, exception);
        return JS_NewObject(context);
    }
    return value;
}

JSValue JsRuntime::valueFromJson(const JsonValue& value) {
    if (!context) return JS_UNDEFINED;
    // 结构化转换：不再经过 JSON 文本，wx:for 里每层 item 的绑定省掉一次
    // stringify + parse。
    switch (value.type()) {
        case JsonValue::Type::Null: return JS_NULL;
        case JsonValue::Type::Bool: return JS_NewBool(context, value.asBool());
        case JsonValue::Type::Number: return JS_NewFloat64(context, value.asNumber());
        case JsonValue::Type::String: {
            const std::string& text = value.asString();
            return JS_NewStringLen(context, text.c_str(), text.size());
        }
        case JsonValue::Type::Array: {
            const auto& items = value.asArray();
            JSValue array = JS_NewArray(context);
            for (size_t i = 0; i < items.size(); ++i) {
                JS_SetPropertyUint32(context, array, static_cast<uint32_t>(i),
                                     valueFromJson(items[i]));
            }
            return array;
        }
        case JsonValue::Type::Object: {
            JSValue object = JS_NewObject(context);
            for (const auto& entry : value.asObject()) {
                JS_SetPropertyStr(context, object, entry.first.c_str(),
                                  valueFromJson(entry.second));
            }
            return object;
        }
    }
    return JS_UNDEFINED;
}

JSValue JsRuntime::makeEventValue(const std::string& type,
                                  const std::map<std::string, std::string>& dataset,
                                  const JsonValue& detail) {
    JSValue event = JS_NewObject(context);
    JS_SetPropertyStr(context, event, "type", JS_NewString(context, type.c_str()));
    JS_SetPropertyStr(context, event, "timeStamp",
                      JS_NewFloat64(context, nowMilliseconds()));
    JSValue datasetValue = makeStringMap(context, dataset);
    JSValue target = JS_NewObject(context);
    JS_SetPropertyStr(context, target, "id", JS_NewString(context, ""));
    JS_SetPropertyStr(context, target, "dataset", JS_DupValue(context, datasetValue));
    JSValue current = JS_NewObject(context);
    JS_SetPropertyStr(context, current, "id", JS_NewString(context, ""));
    JS_SetPropertyStr(context, current, "dataset", datasetValue);
    JS_SetPropertyStr(context, event, "target", target);
    JS_SetPropertyStr(context, event, "currentTarget", current);
    JS_SetPropertyStr(context, event, "detail", valueFromJson(detail));
    JS_SetPropertyStr(context, event, "touches", JS_NewArray(context));
    return event;
}

void JsRuntime::installGlobals() {
    JSValue global = JS_GetGlobalObject(context);

    JS_SetPropertyStr(context, global, "Page",
                      JS_NewCFunction(context, RuntimeBridge::jsPage, "Page", 1));
    JS_SetPropertyStr(context, global, "App",
                      JS_NewCFunction(context, RuntimeBridge::jsApp, "App", 1));
    JS_SetPropertyStr(context, global, "getApp",
                      JS_NewCFunction(context, RuntimeBridge::jsGetApp, "getApp", 0));
    JS_SetPropertyStr(context, global, "Component",
                      JS_NewCFunction(context, RuntimeBridge::jsComponent, "Component", 1));
    JS_SetPropertyStr(context, global,
                      "getCurrentPages",
                      JS_NewCFunction(context, RuntimeBridge::jsGetCurrentPages,
                                      "getCurrentPages", 0));
    JS_SetPropertyStr(context, global, "setTimeout",
                      JS_NewCFunction(context, RuntimeBridge::jsSetTimeout, "setTimeout", 2));
    JS_SetPropertyStr(context, global, "setInterval",
                      JS_NewCFunction(context, RuntimeBridge::jsSetInterval, "setInterval", 2));
    JS_SetPropertyStr(context, global, "clearTimeout",
                      JS_NewCFunction(context, RuntimeBridge::jsClearTimer, "clearTimeout", 1));
    JS_SetPropertyStr(context, global, "clearInterval",
                      JS_NewCFunction(context, RuntimeBridge::jsClearTimer, "clearInterval", 1));
    JS_SetPropertyStr(context, global, "requestAnimationFrame",
                      JS_NewCFunction(context, RuntimeBridge::jsRequestAnimationFrame,
                                      "requestAnimationFrame", 1));
    JS_SetPropertyStr(context, global, "cancelAnimationFrame",
                      JS_NewCFunction(context, RuntimeBridge::jsCancelAnimationFrame,
                                      "cancelAnimationFrame", 1));

    // wx.createInnerAudioContext 的原生底层，JS 外壳见 __nx_make_audio。
    JS_SetPropertyStr(context, global, "__nx_audio_create",
                      JS_NewCFunction(context, RuntimeBridge::wxAudioCreate,
                                      "__nx_audio_create", 0));
    JS_SetPropertyStr(context, global, "__nx_audio_action",
                      JS_NewCFunction(context, RuntimeBridge::wxAudioAction,
                                      "__nx_audio_action", 3));
    JS_SetPropertyStr(context, global, "__nx_audio_on",
                      JS_NewCFunction(context, RuntimeBridge::wxAudioOn,
                                      "__nx_audio_on", 3));
    JS_SetPropertyStr(context, global, "__nx_audio_number",
                      JS_NewCFunction(context, RuntimeBridge::wxAudioNumber,
                                      "__nx_audio_number", 2));
    JS_SetPropertyStr(context, global, "__nx_query_selector",
                      JS_NewCFunction(context, RuntimeBridge::wxQuerySelectorNative,
                                      "__nx_query_selector", 3));

    JSValue console = JS_NewObject(context);
    {
        struct ConsoleEntry {
            const char* name;
            int level;
        };
        static const ConsoleEntry kConsoleEntries[] = {
            {"log", 0}, {"info", 0}, {"warn", 1}, {"error", 2},
        };
        for (const auto& entry : kConsoleEntries) {
            JSValue consoleData[1] = {JS_NewInt32(context, entry.level)};
            JS_SetPropertyStr(
                context, console, entry.name,
                JS_NewCFunctionData(context, RuntimeBridge::jsConsole, 1, 0, 1, consoleData));
            JS_FreeValue(context, consoleData[0]);
        }
    }
    JS_SetPropertyStr(context, global, "console", console);

    JS_FreeValue(context, global);

    JSValue helper = JS_Eval(context, kHelperScript,
                             std::char_traits<char>::length(kHelperScript),
                             "<helpers>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(helper)) {
        brls::Logger::error("miniapp js [helpers]: {}", exceptionText());
    }
    JS_FreeValue(context, helper);
}

void JsRuntime::installWx() {
    JSValue global = JS_GetGlobalObject(context);
    JSValue wx = JS_NewObject(context);

    auto set = [&](const char* name, JSCFunction* fn, int length) {
        JS_SetPropertyStr(context, wx, name,
                          JS_NewCFunction(context, fn, name, length));
    };

    set("showToast", RuntimeBridge::wxShowToast, 1);
    set("showLoading", RuntimeBridge::wxShowLoading, 1);
    set("hideLoading", RuntimeBridge::wxHideLoading, 0);
    set("showModal", RuntimeBridge::wxShowModal, 1);
    set("setNavigationBarTitle", RuntimeBridge::wxSetNavigationBarTitle, 1);
    set("getSystemInfoSync", RuntimeBridge::wxGetSystemInfoSync, 0);
    set("getSystemInfo", RuntimeBridge::wxGetSystemInfo, 1);
    set("getNetworkType", RuntimeBridge::wxGetNetworkType, 1);
    set("onNetworkStatusChange", RuntimeBridge::wxOnNetworkStatusChange, 1);
    set("offNetworkStatusChange", RuntimeBridge::wxOffNetworkStatusChange, 1);
    set("vibrateShort", RuntimeBridge::wxVibrateShort, 1);
    set("vibrateLong", RuntimeBridge::wxVibrateLong, 1);
    set("clearAnimation", RuntimeBridge::wxClearAnimation, 1);
    set("setBackgroundColor", RuntimeBridge::wxSetBackgroundColor, 1);
    set("setBackgroundTextStyle", RuntimeBridge::wxSetBackgroundTextStyle, 1);
    set("createMediaQueryObserver", RuntimeBridge::wxCreateMediaQueryObserver, 0);
    set("onThemeChange", RuntimeBridge::wxOnThemeChange, 1);
    set("offThemeChange", RuntimeBridge::wxOffThemeChange, 1);
    set("getAccountInfoSync", RuntimeBridge::wxGetAccountInfoSync, 0);
    {
        // 依赖微信账号体系或平台后端的接口：保留失败回调，老代码不会直接崩。
        static const char* kUnsupported[] = {"login", "checkSession", "getUserProfile",
                                             "getUserInfo", "requestSubscribeMessage",
                                             "requestPayment", "getSetting", "openSetting"};
        for (const char* name : kUnsupported) {
            JSValue entryData[1] = {JS_NewString(context, name)};
            JS_SetPropertyStr(context, wx, name,
                              JS_NewCFunctionData(context, RuntimeBridge::wxNotSupported, 1,
                                                  0, 1, entryData));
            JS_FreeValue(context, entryData[0]);
        }
    }
    set("canIUse", RuntimeBridge::wxCanIUse, 1);
    set("nextTick", RuntimeBridge::wxNextTick, 1);

    set("getStorageInfoSync", RuntimeBridge::wxGetStorageInfoSync, 0);
    set("getStorageInfo", RuntimeBridge::wxGetStorageInfo, 1);
    set("setClipboardData", RuntimeBridge::wxSetClipboardData, 1);
    set("getClipboardData", RuntimeBridge::wxGetClipboardData, 1);
    set("getLaunchOptionsSync", RuntimeBridge::wxGetLaunchOptionsSync, 0);
    set("getEnterOptionsSync", RuntimeBridge::wxGetLaunchOptionsSync, 0);
    set("getMenuButtonBoundingClientRect",
        RuntimeBridge::wxGetMenuButtonBoundingClientRect, 0);
    set("getWindowInfo", RuntimeBridge::wxGetWindowInfo, 0);
    set("getDeviceInfo", RuntimeBridge::wxGetDeviceInfo, 0);
    set("getAppBaseInfo", RuntimeBridge::wxGetAppBaseInfo, 0);
    set("getUpdateManager", RuntimeBridge::wxGetUpdateManager, 0);

    set("setNavigationBarColor", RuntimeBridge::wxSetNavigationBarColor, 1);
    set("setPreferredFramesPerSecond", RuntimeBridge::wxSetPreferredFramesPerSecond, 1);
    set("pageScrollTo", RuntimeBridge::wxPageScrollTo, 1);
    set("stopPullDownRefresh", RuntimeBridge::wxStopPullDownRefresh, 1);
    set("onAppShow", RuntimeBridge::wxOnAppShow, 1);
    set("offAppShow", RuntimeBridge::wxOffAppShow, 1);
    set("onAppHide", RuntimeBridge::wxOnAppHide, 1);
    set("offAppHide", RuntimeBridge::wxOffAppHide, 1);
    set("onError", RuntimeBridge::wxOnError, 1);
    set("offError", RuntimeBridge::wxOffError, 1);
    set("onUnhandledRejection", RuntimeBridge::wxOnUnhandledRejection, 1);
    set("offUnhandledRejection", RuntimeBridge::wxOffUnhandledRejection, 1);
    set("onWindowResize", RuntimeBridge::wxOnWindowResize, 1);
    set("offWindowResize", RuntimeBridge::wxOffWindowResize, 1);
    for (const char* name : {"showNavigationBarLoading", "hideNavigationBarLoading",
                             "reportAnalytics", "reportEvent"}) {
        set(name, RuntimeBridge::wxNoop, 1);
    }

    set("setStorageSync", RuntimeBridge::wxSetStorageSync, 2);
    set("getStorageSync", RuntimeBridge::wxGetStorageSync, 1);
    set("removeStorageSync", RuntimeBridge::wxRemoveStorageSync, 1);
    set("clearStorageSync", RuntimeBridge::wxClearStorageSync, 0);
    set("setStorage", RuntimeBridge::wxSetStorage, 1);
    set("getStorage", RuntimeBridge::wxGetStorage, 1);
    set("removeStorage", RuntimeBridge::wxRemoveStorage, 1);
    set("clearStorage", RuntimeBridge::wxClearStorage, 1);

    set("request", RuntimeBridge::wxRequest, 1);
    set("uploadFile", RuntimeBridge::wxUploadFile, 1);
    set("createVideoContext", RuntimeBridge::wxCreateVideoContext, 1);
    set("createCanvasContext", RuntimeBridge::wxCreateCanvasContext, 1);
    set("createOffscreenCanvas", RuntimeBridge::wxCreateOffscreenCanvas, 1);
    set("canvasToTempFilePath", RuntimeBridge::wxCanvasToTempFilePath, 1);
    set("getGamepadState", RuntimeBridge::wxGetGamepadState, 0);
    set("setKeepScreenOn", RuntimeBridge::wxSetKeepScreenOn, 1);
    set("downloadFile", RuntimeBridge::wxDownloadFile, 1);
    set("connectSocket", RuntimeBridge::wxConnectSocket, 1);
    set("sendSocketMessage", RuntimeBridge::wxGlobalSocketSend, 1);
    set("closeSocket", RuntimeBridge::wxGlobalSocketClose, 1);
    {
        struct SocketEventEntry {
            const char* name;
            const char* event;
        };
        static const SocketEventEntry kSocketEvents[] = {
            {"onSocketOpen", "open"},
            {"onSocketMessage", "message"},
            {"onSocketError", "error"},
            {"onSocketClose", "close"},
        };
        for (const auto& entry : kSocketEvents) {
            JSValue socketData[1] = {JS_NewString(context, entry.event)};
            JS_SetPropertyStr(
                context, wx, entry.name,
                JS_NewCFunctionData(context, RuntimeBridge::wxGlobalSocketOn, 1, 0, 1,
                                    socketData));
            JS_FreeValue(context, socketData[0]);
        }
    }
    set("createInnerAudioContext", RuntimeBridge::wxCreateInnerAudioContext, 0);
    set("getBackgroundAudioManager", RuntimeBridge::wxGetBackgroundAudioManager, 0);
    set("showActionSheet", RuntimeBridge::wxShowActionSheet, 1);
    set("createSelectorQuery", RuntimeBridge::wxCreateSelectorQuery, 0);
    set("createAnimation", RuntimeBridge::wxCreateAnimation, 1);
    set("createIntersectionObserver", RuntimeBridge::wxCreateIntersectionObserver, 1);
    set("createWorker", RuntimeBridge::wxCreateWorker, 1);
    set("previewImage", RuntimeBridge::wxPreviewImage, 1);
    set("chooseImage", RuntimeBridge::wxChooseImage, 1);
    set("getImageInfo", RuntimeBridge::wxGetImageInfo, 1);
    set("compressImage", RuntimeBridge::wxCompressImage, 1);
    set("startAccelerometer", RuntimeBridge::wxStartAccelerometer, 1);
    set("stopAccelerometer", RuntimeBridge::wxStopAccelerometer, 1);
    set("onAccelerometerChange", RuntimeBridge::wxOnAccelerometerChange, 1);
    set("offAccelerometerChange", RuntimeBridge::wxOffAccelerometerChange, 1);
    set("startGyroscope", RuntimeBridge::wxStartGyroscope, 1);
    set("stopGyroscope", RuntimeBridge::wxStopGyroscope, 1);
    set("onGyroscopeChange", RuntimeBridge::wxOnGyroscopeChange, 1);
    set("offGyroscopeChange", RuntimeBridge::wxOffGyroscopeChange, 1);
    set("setScreenBrightness", RuntimeBridge::wxSetScreenBrightness, 1);
    set("getScreenBrightness", RuntimeBridge::wxGetScreenBrightness, 1);
    set("onUserCaptureScreen", RuntimeBridge::wxOnUserCaptureScreen, 1);
    set("offUserCaptureScreen", RuntimeBridge::wxOffUserCaptureScreen, 1);
    set("onMemoryWarning", RuntimeBridge::wxOnMemoryWarning, 1);
    set("offMemoryWarning", RuntimeBridge::wxOffMemoryWarning, 1);
    set("getBatteryInfo", RuntimeBridge::wxGetBatteryInfo, 1);
    set("getBatteryInfoSync", RuntimeBridge::wxGetBatteryInfoSync, 0);
    set("saveFile", RuntimeBridge::wxSaveFile, 1);
    set("getSavedFileList", RuntimeBridge::wxGetSavedFileList, 1);
    set("removeSavedFile", RuntimeBridge::wxRemoveSavedFile, 1);
    set("getFileInfo", RuntimeBridge::wxGetFileInfo, 1);
    set("getFileSystemManager", RuntimeBridge::wxGetFileSystemManager, 0);
    set("navigateTo", RuntimeBridge::wxNavigateTo, 1);
    set("navigateBack", RuntimeBridge::wxNavigateBack, 1);
    set("redirectTo", RuntimeBridge::wxRedirectTo, 1);
    set("reLaunch", RuntimeBridge::wxReLaunch, 1);
    set("switchTab", RuntimeBridge::wxReLaunch, 1);

    // 文件系统管理器：同步/异步方法共用同一个分发器。
    {
        JSValue fm = JS_NewObject(context);
        struct FsEntry {
            const char* name;
            int length;
            bool sync;
        };
        static const FsEntry kFsEntries[] = {
            {"access", 1, false},     {"accessSync", 1, true},
            {"appendFile", 1, false}, {"appendFileSync", 3, true},
            {"copyFile", 1, false},   {"copyFileSync", 2, true},
            {"mkdir", 1, false},      {"mkdirSync", 2, true},
            {"readFile", 1, false},   {"readFileSync", 2, true},
            {"readdir", 1, false},    {"readdirSync", 1, true},
            {"rename", 1, false},     {"renameSync", 2, true},
            {"rmdir", 1, false},      {"rmdirSync", 2, true},
            {"stat", 1, false},       {"statSync", 1, true},
            {"truncate", 1, false},   {"truncateSync", 2, true},
            {"unzip", 1, false},      {"unzipSync", 2, true},
            {"unlink", 1, false},     {"unlinkSync", 1, true},
            {"writeFile", 1, false},  {"writeFileSync", 3, true},
        };
        for (const auto& entry : kFsEntries) {
            std::string opName = entry.name;
            if (entry.sync && opName.size() > 4) opName.resize(opName.size() - 4);
            JSValue data[2] = {JS_NewString(context, opName.c_str()),
                               JS_NewString(context, entry.sync ? "sync" : "async")};
            JS_SetPropertyStr(
                context, fm, entry.name,
                JS_NewCFunctionData(context, RuntimeBridge::wxFsCall, entry.length, 0, 2,
                                    data));
            JS_FreeValue(context, data[0]);
            JS_FreeValue(context, data[1]);
        }
        JSValue env = JS_NewObject(context);
        const std::string userDir = host ? host->userDataDir() : std::string();
        JS_SetPropertyStr(context, env, "USER_DATA_PATH",
                          JS_NewString(context, userDir.c_str()));
        JS_SetPropertyStr(context, fm, "env", JS_DupValue(context, env));
        JSValue global = JS_GetGlobalObject(context);
        JS_SetPropertyStr(context, global, "__nx_fsm", fm);
        JS_FreeValue(context, global);
        JS_SetPropertyStr(context, wx, "env", env);
    }

    // wx.miniapp：小程序互跳与最近使用，供首页小程序组织内容。
    JSValue miniappNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, miniappNamespace, "launch",
                      JS_NewCFunction(context, RuntimeBridge::wxMiniAppLaunch, "launch", 1));
    JS_SetPropertyStr(context, miniappNamespace, "listRecent",
                      JS_NewCFunction(context, RuntimeBridge::wxMiniAppListRecent, "listRecent", 0));
    JS_SetPropertyStr(context, miniappNamespace, "deviceId",
                      JS_NewCFunction(context, RuntimeBridge::wxMiniAppDeviceId, "deviceId", 0));
    JS_SetPropertyStr(context, wx, "miniapp", miniappNamespace);

    // wx.smb：SMB 数据源能力。
    JSValue smbNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, smbNamespace, "connect",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbConnect>,
                                      "connect", 1));
    JS_SetPropertyStr(context, smbNamespace, "listFiles",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbListFiles>,
                                      "listFiles", 1));
    JS_SetPropertyStr(context, smbNamespace, "scan",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbScan>,
                                      "scan", 1));
    JS_SetPropertyStr(context, smbNamespace, "cancelScan",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbCancelScan>,
                                      "cancelScan", 0));
    JS_SetPropertyStr(context, smbNamespace, "disconnect",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbDisconnect>,
                                      "disconnect", 1));
    JS_SetPropertyStr(context, smbNamespace, "streamUrl",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxSmbStreamUrl>,
                                      "streamUrl", 1));
    JS_SetPropertyStr(context, wx, "smb", smbNamespace);

    // wx.media：原生媒体库（增量扫描 + 本地索引）。
    JSValue mediaNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, mediaNamespace, "scan",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxMediaScan>,
                                      "scan", 1));
    JS_SetPropertyStr(context, mediaNamespace, "library",
                      JS_NewCFunction(context, RuntimeBridge::guardNative<RuntimeBridge::wxMediaLibrary>,
                                      "library", 1));
    JS_SetPropertyStr(context, wx, "media", mediaNamespace);

    // wx.nx：Switch 硬件能力（六轴体感 / HD 震动 / 红外相机 / NFC-Amiibo）。
    JSValue nxNamespace = JS_NewObject(context);

    JSValue motionNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, motionNamespace, "state",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxMotionState>,
                                      "state", 0));
    JS_SetPropertyStr(context, nxNamespace, "motion", motionNamespace);

    JSValue rumbleNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, rumbleNamespace, "play",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxRumblePlay>,
                                      "play", 1));
    JS_SetPropertyStr(context, rumbleNamespace, "stop",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxRumbleStop>,
                                      "stop", 0));
    JS_SetPropertyStr(context, nxNamespace, "rumble", rumbleNamespace);

    JSValue irNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, irNamespace, "start",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxIrStart>,
                                      "start", 1));
    JS_SetPropertyStr(context, irNamespace, "stop",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxIrStop>,
                                      "stop", 0));
    JS_SetPropertyStr(context, irNamespace, "state",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxIrState>,
                                      "state", 0));
    JS_SetPropertyStr(context, nxNamespace, "ir", irNamespace);

    JSValue nfcNamespace = JS_NewObject(context);
    JS_SetPropertyStr(context, nfcNamespace, "start",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcStart>,
                                      "start", 0));
    JS_SetPropertyStr(context, nfcNamespace, "stop",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcStop>,
                                      "stop", 0));
    JS_SetPropertyStr(context, nfcNamespace, "mount",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcMount>,
                                      "mount", 0));
    JS_SetPropertyStr(context, nfcNamespace, "unmount",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcUnmount>,
                                      "unmount", 0));
    JS_SetPropertyStr(context, nfcNamespace, "writeAppArea",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcWrite>,
                                      "writeAppArea", 1));
    JS_SetPropertyStr(context, nfcNamespace, "state",
                      JS_NewCFunction(context,
                                      RuntimeBridge::guardNative<RuntimeBridge::wxNxNfcState>,
                                      "state", 0));
    JS_SetPropertyStr(context, nxNamespace, "nfc", nfcNamespace);

    // wx.nx.storage：SD 卡 / 主目录直读（上传选文件、下载写盘、剩余空间）。
    JSValue storageNamespace = JS_NewObject(context);
    struct StorageEntry {
        const char* name;
        int length;
    };
    static const StorageEntry kStorageEntries[] = {
        {"root", 0},      {"list", 1},     {"stat", 1},     {"mkdir", 2},
        {"readFile", 3},  {"writeFile", 4}, {"unlink", 1},  {"rename", 2},
        {"copyFile", 2},  {"space", 1},    {"exists", 1},   {"unzip", 2},
    };
    for (const auto& entry : kStorageEntries) {
        JSValue entryData[1] = {JS_NewString(context, entry.name)};
        JS_SetPropertyStr(
            context, storageNamespace, entry.name,
            JS_NewCFunctionData(context, RuntimeBridge::wxStorageCall, entry.length, 0, 1,
                                entryData));
        JS_FreeValue(context, entryData[0]);
    }
    JS_SetPropertyStr(context, nxNamespace, "storage", storageNamespace);

    // wx.nx.pdf：PDF 页数查询与页面渲染（依赖 MuPDF，未编译进去时返回 -1 / 空串）。
    JSValue pdfNamespace = JS_NewObject(context);
    {
        static const char* kPdfOps[] = {"pageCount", "renderPage"};
        for (const char* op : kPdfOps) {
            JSValue entryData[1] = {JS_NewString(context, op)};
            JS_SetPropertyStr(
                context, pdfNamespace, op,
                JS_NewCFunctionData(context, RuntimeBridge::wxPdfCall, 3, 0, 1, entryData));
            JS_FreeValue(context, entryData[0]);
        }
    }
    JS_SetPropertyStr(context, nxNamespace, "pdf", pdfNamespace);

    // wx.nx.proxy：本地 HTTP 代理，给 mpv 提供可注入 header、透传 Range 的播放地址。
    JSValue proxyNamespace = JS_NewObject(context);
    {
        static const char* kProxyOps[] = {"start", "stop", "port", "setHeaders", "url"};
        for (const char* op : kProxyOps) {
            JSValue entryData[1] = {JS_NewString(context, op)};
            JS_SetPropertyStr(
                context, proxyNamespace, op,
                JS_NewCFunctionData(context, RuntimeBridge::wxProxyCall, 2, 0, 1, entryData));
            JS_FreeValue(context, entryData[0]);
        }
    }
    JS_SetPropertyStr(context, nxNamespace, "proxy", proxyNamespace);

    // wx.nx.debug：打开隐藏调试面板（LB+RB 也能开），手动写日志。
    JSValue debugNamespace = JS_NewObject(context);
    {
        static const char* kDebugOps[] = {"toggle", "show", "hide", "clear", "log"};
        for (const char* op : kDebugOps) {
            JSValue entryData[1] = {JS_NewString(context, op)};
            JS_SetPropertyStr(
                context, debugNamespace, op,
                JS_NewCFunctionData(context, RuntimeBridge::wxDebugCall, 2, 0, 1, entryData));
            JS_FreeValue(context, entryData[0]);
        }
    }
    JS_SetPropertyStr(context, nxNamespace, "debug", debugNamespace);

    JS_SetPropertyStr(context, wx, "nx", nxNamespace);

    JS_SetPropertyStr(context, global, "wx", wx);
    JS_FreeValue(context, global);
}

JsRuntime::SessionStatus JsRuntime::beginEvalSession(EvalSession& session, int timeoutMs) {
    // 上一轮如果没收尾（异常路径），先释放，避免锁泄漏。
    if (session.ownsLock) endEvalSession(session);
    // 树构建要连续进 JS 求值：拿不到锁就整帧跳过，绝不阻塞等脚本线程。
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(timeoutMs))) {
        return SessionStatus::Busy;
    }
    syncStackTop();
    if (!context || !pageRegistered) return SessionStatus::Unavailable;
    // 直接用 page.data 这个活对象做作用域原型，避免把数据再序列化一份。
    session.root = JS_GetPropertyStr(context, page, "data");
    if (!JS_IsObject(session.root)) {
        JS_FreeValue(context, session.root);
        session.root = JS_UNDEFINED;
        return SessionStatus::Unavailable;
    }
    session.ownsLock = true;
    lock.release();
    return SessionStatus::Ready;
}

void JsRuntime::endEvalSession(EvalSession& session) {
    if (context && !JS_IsUndefined(session.root)) {
        JS_FreeValue(context, session.root);
    }
    session.root = JS_UNDEFINED;
    if (session.ownsLock) {
        session.ownsLock = false;
        mutex.unlock();
    }
}

bool JsRuntime::evaluate(const std::string& expression, const EvalSession& session,
                         const std::vector<EvalLocal>& locals, JsonValue& out,
                         std::string& error) {
    out = JsonValue();
    error.clear();
    if (!context) {
        error = "no context";
        return false;
    }
    if (JS_IsUndefined(session.root)) {
        error = "no eval session";
        return false;
    }

    auto cached = expressionCache.find(expression);
    JSValue fn = JS_UNDEFINED;
    if (cached != expressionCache.end()) {
        fn = cached->second;
    } else {
        std::string source = "(function(__scope){ with(__scope){ return (" + expression + "); } })";
        JSValue compiled = JS_Eval(context, source.c_str(), source.size(), "<expr>",
                                   JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(compiled)) {
            error = exceptionText();
            JS_FreeValue(context, compiled);
            return false;
        }
        expressionCache[expression] = compiled;
        fn = compiled;
    }

    // 作用域对象：data 挂在原型链上，locals 作为自有属性覆盖同名 data 字段。
    // 每个表达式只额外绑定少量局部变量，代价与 data 规模无关。
    JSValue scope = JS_NewObject(context);
    if (!JS_IsUndefined(session.root)) JS_SetPrototype(context, scope, session.root);
    for (const auto& local : locals) {
        if (local.name.empty()) continue;
        JS_SetPropertyStr(context, scope, local.name.c_str(), valueFromJson(local.value));
    }

    JSValue result = JS_Call(context, fn, JS_UNDEFINED, 1, &scope);
    JS_FreeValue(context, scope);
    if (JS_IsException(result)) {
        error = exceptionText();
        JS_FreeValue(context, result);
        return false;
    }

    const bool converted = jsonFromJs(result, out, error);
    JS_FreeValue(context, result);
    return converted;
}

bool JsRuntime::jsonFromJs(JSValue value, JsonValue& out, std::string& error) {
    if (JS_IsUndefined(value) || JS_IsNull(value)) {
        out = JsonValue();
        return true;
    }
    if (JS_IsBool(value)) {
        out = JsonValue::boolean(JS_ToBool(context, value) != 0);
        return true;
    }
    if (JS_IsNumber(value)) {
        double number = 0.0;
        if (JS_ToFloat64(context, &number, value) < 0) {
            error = "number out of range";
            return false;
        }
        out = JsonValue::number(number);
        return true;
    }
    if (JS_IsString(value)) {
        const char* text = JS_ToCString(context, value);
        out = JsonValue::string(text ? text : "");
        if (text) JS_FreeCString(context, text);
        return true;
    }

    // 数组/对象仍走 JSON 文本，但只对这类表达式付费。
    const std::string text = serializeJs(value, nullptr);
    if (text == "null") {
        out = JsonValue();
        return true;
    }
    std::string parseError;
    out = parseJson(text, &parseError);
    if (!parseError.empty()) {
        error = parseError;
        return false;
    }
    return true;
}

int JsRuntime::addTimer(JSValue fn, double delay, bool repeat, double now) {
    Timer timer;
    timer.id = nextTimerId++;
    timer.repeat = repeat;
    timer.interval = std::max(delay, 1.0);
    timer.next = now + std::max(delay, 0.0);
    timer.fn = JS_DupValue(context, fn);
    timers.push_back(timer);
    return timer.id;
}

void JsRuntime::removeTimer(int id) {
    for (auto it = timers.begin(); it != timers.end(); ++it) {
        if (it->id == id) {
            JS_FreeValue(context, it->fn);
            timers.erase(it);
            return;
        }
    }
}

void JsRuntime::clearTimers() {
    for (auto& timer : timers) {
        if (context) JS_FreeValue(context, timer.fn);
        timer.fn = JS_UNDEFINED;
    }
    timers.clear();
    for (auto& frame : animationFrames) {
        if (context) JS_FreeValue(context, frame.fn);
        frame.fn = JS_UNDEFINED;
    }
    animationFrames.clear();
}

int JsRuntime::addAnimationFrame(JSValue fn) {
    AnimationFrame frame;
    frame.id = nextAnimationFrameId++;
    frame.fn = JS_DupValue(context, fn);
    animationFrames.push_back(frame);
    return frame.id;
}

void JsRuntime::cancelAnimationFrame(int id) {
    for (auto it = animationFrames.begin(); it != animationFrames.end(); ++it) {
        if (it->id == id) {
            JS_FreeValue(context, it->fn);
            animationFrames.erase(it);
            return;
        }
    }
}

void JsRuntime::pumpAnimationFrames(double nowMillisecondsValue) {
    if (!context || animationFrames.empty()) return;
    std::vector<JSValue> due;
    due.reserve(animationFrames.size());
    for (auto& frame : animationFrames) {
        due.push_back(JS_DupValue(context, frame.fn));
        JS_FreeValue(context, frame.fn);
    }
    animationFrames.clear();
    JSValue timestamp = JS_NewFloat64(context, nowMillisecondsValue);
    for (JSValue fn : due) {
        callJsFunction(fn, page, 1, &timestamp, "requestAnimationFrame");
        JS_FreeValue(context, fn);
    }
    JS_FreeValue(context, timestamp);
}

// 解析常见的 CSS 颜色写法；不支持的写法回退为黑色。
static void parseCanvasColor(const std::string& input, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    std::string s;
    for (char c : input) {
        if (!std::isspace(static_cast<unsigned char>(c))) s.push_back(c);
    }
    if (s.empty()) return;
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };

    if (s[0] == '#') {
        if (s.size() == 4) {
            out[0] = hex(s[1]) * 17 / 255.0f;
            out[1] = hex(s[2]) * 17 / 255.0f;
            out[2] = hex(s[3]) * 17 / 255.0f;
        } else if (s.size() == 7 || s.size() == 9) {
            out[0] = (hex(s[1]) * 16 + hex(s[2])) / 255.0f;
            out[1] = (hex(s[3]) * 16 + hex(s[4])) / 255.0f;
            out[2] = (hex(s[5]) * 16 + hex(s[6])) / 255.0f;
            if (s.size() == 9) out[3] = (hex(s[7]) * 16 + hex(s[8])) / 255.0f;
        }
        return;
    }

    if (s.compare(0, 4, "rgb(") == 0 || s.compare(0, 5, "rgba(") == 0) {
        size_t open = s.find('(');
        size_t close = s.find(')');
        if (open == std::string::npos || close == std::string::npos || close <= open) return;
        std::string inner = s.substr(open + 1, close - open - 1);
        std::vector<float> values;
        std::string token;
        for (char c : inner + ",") {
            if (c == ',') {
                if (!token.empty()) values.push_back(static_cast<float>(std::atof(token.c_str())));
                token.clear();
            } else {
                token.push_back(c);
            }
        }
        if (values.size() >= 3) {
            out[0] = values[0] / 255.0f;
            out[1] = values[1] / 255.0f;
            out[2] = values[2] / 255.0f;
            if (values.size() >= 4) out[3] = values[3];
        }
        return;
    }

    struct Named {
        const char* name;
        float r, g, b;
    };
    static const Named kNamed[] = {
        {"white", 1, 1, 1},       {"black", 0, 0, 0},     {"red", 1, 0, 0},
        {"green", 0, 0.5f, 0},    {"lime", 0, 1, 0},      {"blue", 0, 0, 1},
        {"yellow", 1, 1, 0},      {"orange", 1, 0.647f, 0}, {"purple", 0.5f, 0, 0.5f},
        {"gray", 0.5f, 0.5f, 0.5f}, {"grey", 0.5f, 0.5f, 0.5f}, {"cyan", 0, 1, 1},
        {"magenta", 1, 0, 1},     {"transparent", 0, 0, 0},
    };
    for (const auto& named : kNamed) {
        if (s == named.name) {
            out[0] = named.r;
            out[1] = named.g;
            out[2] = named.b;
            if (s == "transparent") out[3] = 0.0f;
            return;
        }
    }
}

int JsRuntime::openSocket(const std::string& url) {
    const int id = nextSocketId++;
    auto client = std::make_shared<WsClient>();
    sockets[id] = client;
    client->start(url);
    return id;
}

void JsRuntime::setSocketHandler(int id, const std::string& event, JSValue handler) {
    SocketHandlers& handlers = socketHandlers[id];
    JSValue* target = nullptr;
    if (event == "open") {
        target = &handlers.onOpen;
    } else if (event == "message") {
        target = &handlers.onMessage;
    } else if (event == "error") {
        target = &handlers.onError;
    } else if (event == "close") {
        target = &handlers.onClose;
    }
    if (!target) return;
    JS_FreeValue(context, *target);
    *target = JS_DupValue(context, handler);
}

void JsRuntime::sendSocket(int id, const std::string& data) {
    auto it = sockets.find(id);
    if (it != sockets.end()) it->second->send(data);
}

void JsRuntime::closeSocket(int id) {
    auto handlerIt = socketHandlers.find(id);
    if (handlerIt != socketHandlers.end()) {
        JS_FreeValue(context, handlerIt->second.onOpen);
        JS_FreeValue(context, handlerIt->second.onMessage);
        JS_FreeValue(context, handlerIt->second.onError);
        JS_FreeValue(context, handlerIt->second.onClose);
        socketHandlers.erase(handlerIt);
    }
    auto socketIt = sockets.find(id);
    if (socketIt != sockets.end()) {
        socketIt->second->stop();
        sockets.erase(socketIt);
    }
}

void JsRuntime::pollSockets() {
    if (sockets.empty() || !context) return;

    std::vector<int> ids;
    ids.reserve(sockets.size());
    for (const auto& entry : sockets) ids.push_back(entry.first);

    for (int id : ids) {
        auto socketIt = sockets.find(id);
        if (socketIt == sockets.end()) continue;
        // 没有专属回调时退回 wx.onSocketOpen 之类的全局回调。
        auto handlerIt = socketHandlers.find(id);
        const SocketHandlers* handlers =
            handlerIt != socketHandlers.end() ? &handlerIt->second : &globalSocketHandlers;
        if (JS_IsUndefined(handlers->onOpen) && JS_IsUndefined(handlers->onMessage) &&
            JS_IsUndefined(handlers->onError) && JS_IsUndefined(handlers->onClose)) {
            continue;
        }

        std::deque<WsClient::Event> events;
        {
            std::lock_guard<std::mutex> lock(socketIt->second->mutex);
            events.swap(socketIt->second->events);
        }
        // 回调里可能直接 close()，先把回调值取出来，避免迭代器失效。
        JSValue openHandler = JS_DupValue(context, handlers->onOpen);
        JSValue messageHandler = JS_DupValue(context, handlers->onMessage);
        JSValue errorHandler = JS_DupValue(context, handlers->onError);
        JSValue closeHandler = JS_DupValue(context, handlers->onClose);

        for (const auto& event : events) {
            JSValue handler = JS_UNDEFINED;
            JsonValue payload = JsonValue::object();
            if (event.type == "open") {
                handler = openHandler;
                payload.setMember("header", JsonValue::object());
            } else if (event.type == "message") {
                handler = messageHandler;
                payload.setMember("data", JsonValue::string(event.data));
            } else if (event.type == "error") {
                handler = errorHandler;
                payload.setMember("errMsg", JsonValue::string(event.error.empty()
                                                                  ? "websocket error"
                                                                  : event.error));
            } else if (event.type == "close") {
                handler = closeHandler;
                payload.setMember("code", JsonValue::number(1000));
                payload.setMember("reason", JsonValue::string(""));
            }
            if (!JS_IsFunction(context, handler)) continue;

            JSValue argument = valueFromJson(payload);
            callJsFunction(handler, page, 1, &argument, "socket");
            JS_FreeValue(context, argument);

            if (sockets.find(id) == sockets.end()) break;
        }
        JS_FreeValue(context, openHandler);
        JS_FreeValue(context, messageHandler);
        JS_FreeValue(context, errorHandler);
        JS_FreeValue(context, closeHandler);
    }
}

int JsRuntime::createAudioContext() {
    const int id = nextAudioId++;
    audios[id] = AudioInstance();
    if (host) host->audioControl(std::to_string(id), "create");
    return id;
}

void JsRuntime::audioAction(int id, const std::string& action, double value,
                            const std::string& text) {
    auto it = audios.find(id);
    if (it == audios.end() || !host) return;
    AudioInstance& audio = it->second;
    const std::string key = std::to_string(id);

    if (action == "src") {
        audio.src = text;
        audio.lastLoaded = false;
        audio.lastPlaying = false;
        audio.lastEnded = false;
        audio.lastError.clear();
        host->audioControl(key, "src", 0.0, text);
        if (audio.autoplay) host->audioControl(key, "play");
    } else if (action == "autoplay") {
        audio.autoplay = value != 0.0;
        if (audio.autoplay && !audio.src.empty() && !audio.lastPlaying) {
            host->audioControl(key, "play");
        }
    } else if (action == "loop") {
        audio.loop = value != 0.0;
        host->audioControl(key, "loop", audio.loop ? 1.0 : 0.0);
    } else if (action == "volume") {
        audio.volume = value;
        host->audioControl(key, "volume", value * 100.0);
    } else if (action == "play") {
        audio.lastEnded = false;
        host->audioControl(key, "play", value);
    } else if (action == "pause") {
        host->audioControl(key, "pause");
    } else if (action == "stop") {
        audio.lastPlaying = false;
        audio.lastEnded = false;
        host->audioControl(key, "stop");
        auto handlerIt = audioHandlers.find(id);
        if (handlerIt != audioHandlers.end() && JS_IsFunction(context, handlerIt->second.onStop)) {
            callJsFunction(handlerIt->second.onStop, page, 0, nullptr, "onStop");
        }
    } else if (action == "seek") {
        host->audioControl(key, "seek", value);
        auto handlerIt = audioHandlers.find(id);
        if (handlerIt != audioHandlers.end() &&
            JS_IsFunction(context, handlerIt->second.onSeeked)) {
            callJsFunction(handlerIt->second.onSeeked, page, 0, nullptr, "onSeeked");
        }
    } else if (action == "destroy") {
        host->audioControl(key, "destroy");
        auto handlerIt = audioHandlers.find(id);
        if (handlerIt != audioHandlers.end()) {
            AudioHandlers& handlers = handlerIt->second;
            for (JSValue* slot : {&handlers.onPlay, &handlers.onPause, &handlers.onStop,
                                  &handlers.onEnded, &handlers.onCanplay, &handlers.onError,
                                  &handlers.onSeeked, &handlers.onTimeUpdate}) {
                JS_FreeValue(context, *slot);
                *slot = JS_UNDEFINED;
            }
            audioHandlers.erase(handlerIt);
        }
        audios.erase(it);
    }
}

void JsRuntime::setAudioHandler(int id, const std::string& event, JSValue handler) {
    if (audios.find(id) == audios.end()) return;
    AudioHandlers& handlers = audioHandlers[id];
    JSValue* target = nullptr;
    if (event == "play") {
        target = &handlers.onPlay;
    } else if (event == "pause") {
        target = &handlers.onPause;
    } else if (event == "stop") {
        target = &handlers.onStop;
    } else if (event == "ended") {
        target = &handlers.onEnded;
    } else if (event == "canplay") {
        target = &handlers.onCanplay;
    } else if (event == "error") {
        target = &handlers.onError;
    } else if (event == "seeked") {
        target = &handlers.onSeeked;
    } else if (event == "timeupdate") {
        target = &handlers.onTimeUpdate;
    }
    if (!target) return;
    JS_FreeValue(context, *target);
    *target = JS_IsFunction(context, handler) ? JS_DupValue(context, handler) : JS_UNDEFINED;
}

double JsRuntime::audioNumber(int id, const std::string& key) const {
    if (!host) return 0.0;
    const JsonValue state = host->audioState(std::to_string(id));
    const JsonValue* value = state.find(key);
    return value ? value->asNumber() : 0.0;
}

void JsRuntime::pollAudio() {
    if (!context || !host || audios.empty()) return;

    std::vector<int> ids;
    ids.reserve(audios.size());
    for (const auto& entry : audios) ids.push_back(entry.first);

    for (int id : ids) {
        auto audioIt = audios.find(id);
        if (audioIt == audios.end()) continue;
        AudioInstance& audio = audioIt->second;

        const JsonValue state = host->audioState(std::to_string(id));
        if (!state.isObject()) continue;

        const JsonValue* playingValue = state.find("playing");
        const JsonValue* loadedValue = state.find("loaded");
        const JsonValue* endedValue = state.find("ended");
        const JsonValue* errorValue = state.find("error");
        const bool playing = playingValue && playingValue->asBool();
        const bool loaded = loadedValue && loadedValue->asBool();
        const bool ended = endedValue && endedValue->asBool();
        const std::string error = errorValue ? errorValue->asString() : std::string();

        AudioHandlers handlers;
        auto handlerIt = audioHandlers.find(id);
        if (handlerIt != audioHandlers.end()) {
            handlers.onPlay = JS_DupValue(context, handlerIt->second.onPlay);
            handlers.onPause = JS_DupValue(context, handlerIt->second.onPause);
            handlers.onEnded = JS_DupValue(context, handlerIt->second.onEnded);
            handlers.onCanplay = JS_DupValue(context, handlerIt->second.onCanplay);
            handlers.onError = JS_DupValue(context, handlerIt->second.onError);
        }

        auto fire = [&](JSValue fn, const char* name) {
            if (JS_IsFunction(context, fn)) callJsFunction(fn, page, 0, nullptr, name);
        };
        if (loaded && !audio.lastLoaded) fire(handlers.onCanplay, "onCanplay");
        if (ended && !audio.lastEnded) fire(handlers.onEnded, "onEnded");
        if (playing && !audio.lastPlaying) fire(handlers.onPlay, "onPlay");
        if (!playing && audio.lastPlaying && !ended) fire(handlers.onPause, "onPause");
        if (!error.empty() && error != audio.lastError) fire(handlers.onError, "onError");

        JS_FreeValue(context, handlers.onPlay);
        JS_FreeValue(context, handlers.onPause);
        JS_FreeValue(context, handlers.onEnded);
        JS_FreeValue(context, handlers.onCanplay);
        JS_FreeValue(context, handlers.onError);

        // 回调里可能 destroy 了实例，重新确认再更新快照。
        auto latest = audios.find(id);
        if (latest == audios.end()) continue;
        latest->second.lastLoaded = loaded;
        latest->second.lastPlaying = playing;
        latest->second.lastEnded = ended;
        latest->second.lastError = error;
    }
}

bool JsRuntime::canvasSnapshot(const std::string& id, CanvasState& out) const {
    std::unique_lock<std::recursive_timed_mutex> lock(mutex, std::defer_lock);
    if (!lock.try_lock_for(std::chrono::milliseconds(2))) return false;
    auto it = canvases.find(id);
    if (it == canvases.end()) return false;
    out = it->second;
    return true;
}

void JsRuntime::canvasOp(const std::string& id, const std::string& kind, JSContext* ctx,
                         int argc, JSValueConst* argv) {
    if (id.empty() || !ctx) return;
    CanvasState& canvas = canvases[id];

    auto num = [&](int index) { return index < argc ? numberArg(ctx, argv[index], 0.0) : 0.0; };
    auto text = [&](int index) { return index < argc ? toStd(ctx, argv[index]) : std::string(); };
    auto pushNumbers = [&](const char* name, std::initializer_list<double> values) {
        CanvasCommand command;
        command.kind = name;
        command.nums.assign(values);
        canvas.commands.push_back(std::move(command));
    };

    if (kind == "draw") {
        canvas.frame = canvas.commands;
        canvas.commands.clear();
    } else if (kind == "setFillStyle") {
        parseCanvasColor(text(0), canvas.fill);
    } else if (kind == "setStrokeStyle") {
        parseCanvasColor(text(0), canvas.stroke);
    } else if (kind == "setLineWidth") {
        canvas.lineWidth = static_cast<float>(std::max(0.0, num(0)));
    } else if (kind == "setFontSize") {
        canvas.fontSize = static_cast<float>(std::max(1.0, num(0)));
    } else if (kind == "setTextAlign") {
        const std::string align = text(0);
        canvas.textAlign = align == "center" ? 1 : (align == "right" || align == "end" ? 2 : 0);
    } else if (kind == "setGlobalAlpha") {
        canvas.globalAlpha = static_cast<float>(std::max(0.0, std::min(1.0, num(0))));
    } else if (kind == "fillRect" || kind == "strokeRect") {
        const bool fill = kind == "fillRect";
        const float* color = fill ? canvas.fill : canvas.stroke;
        CanvasCommand command;
        command.kind = kind;
        command.nums = {num(0), num(1), num(2), num(3),
                        color[0], color[1], color[2], color[3] * canvas.globalAlpha,
                        canvas.lineWidth};
        canvas.commands.push_back(std::move(command));
    } else if (kind == "clearRect") {
        pushNumbers("clearRect", {num(0), num(1), num(2), num(3)});
    } else if (kind == "beginPath") {
        pushNumbers("beginPath", {});
    } else if (kind == "closePath") {
        pushNumbers("closePath", {});
    } else if (kind == "moveTo") {
        pushNumbers("moveTo", {num(0), num(1)});
    } else if (kind == "lineTo") {
        pushNumbers("lineTo", {num(0), num(1)});
    } else if (kind == "rect") {
        pushNumbers("rect", {num(0), num(1), num(2), num(3)});
    } else if (kind == "arc") {
        pushNumbers("arc", {num(0), num(1), num(2), num(3), num(4), num(5)});
    } else if (kind == "fill") {
        CanvasCommand command;
        command.kind = "fill";
        command.nums = {canvas.fill[0], canvas.fill[1], canvas.fill[2],
                        canvas.fill[3] * canvas.globalAlpha};
        canvas.commands.push_back(std::move(command));
    } else if (kind == "stroke") {
        CanvasCommand command;
        command.kind = "stroke";
        command.nums = {canvas.stroke[0], canvas.stroke[1], canvas.stroke[2],
                        canvas.stroke[3] * canvas.globalAlpha, canvas.lineWidth};
        canvas.commands.push_back(std::move(command));
    } else if (kind == "fillText") {
        CanvasCommand command;
        command.kind = "fillText";
        command.text = text(0);
        command.nums = {num(1), num(2), canvas.fontSize, static_cast<double>(canvas.textAlign),
                        canvas.fill[0], canvas.fill[1], canvas.fill[2],
                        canvas.fill[3] * canvas.globalAlpha};
        canvas.commands.push_back(std::move(command));
    } else if (kind == "drawImage") {
        CanvasCommand command;
        command.kind = "drawImage";
        command.text = text(0);
        command.nums = {num(1), num(2), num(3), num(4)};
        canvas.commands.push_back(std::move(command));
    } else if (kind == "save") {
        CanvasState::Saved saved{};
        for (int i = 0; i < 4; ++i) {
            saved.fill[i] = canvas.fill[i];
            saved.stroke[i] = canvas.stroke[i];
        }
        saved.lineWidth = canvas.lineWidth;
        saved.fontSize = canvas.fontSize;
        saved.textAlign = canvas.textAlign;
        saved.globalAlpha = canvas.globalAlpha;
        canvas.stack.push_back(saved);
        pushNumbers("save", {});
    } else if (kind == "restore") {
        if (!canvas.stack.empty()) {
            const CanvasState::Saved& saved = canvas.stack.back();
            for (int i = 0; i < 4; ++i) {
                canvas.fill[i] = saved.fill[i];
                canvas.stroke[i] = saved.stroke[i];
            }
            canvas.lineWidth = saved.lineWidth;
            canvas.fontSize = saved.fontSize;
            canvas.textAlign = saved.textAlign;
            canvas.globalAlpha = saved.globalAlpha;
            canvas.stack.pop_back();
        }
        pushNumbers("restore", {});
    } else if (kind == "translate") {
        pushNumbers("translate", {num(0), num(1)});
    } else if (kind == "scale") {
        pushNumbers("scale", {num(0), num(1)});
    } else if (kind == "rotate") {
        pushNumbers("rotate", {num(0)});
    }
}

void JsRuntime::pollNetworkStatus(double nowMillisecondsValue) {
    if (!context || networkCallbacks.empty()) return;
    if (lastNetworkCheck != 0.0 && nowMillisecondsValue - lastNetworkCheck < 2000.0) return;
    lastNetworkCheck = nowMillisecondsValue;

    const std::string type = detectNetworkType();
    if (type == lastNetworkType) return;
    const bool hadBaseline = !lastNetworkType.empty();
    lastNetworkType = type;
    if (!hadBaseline) return;

    JSValue detail = JS_NewObject(context);
    JS_SetPropertyStr(context, detail, "isConnected",
                      JS_NewBool(context, type != "none"));
    JS_SetPropertyStr(context, detail, "networkType", JS_NewString(context, type.c_str()));
    for (const JSValue fn : networkCallbacks) {
        callJsFunction(fn, page, 1, &detail, "onNetworkStatusChange");
    }
    JS_FreeValue(context, detail);
}

void JsRuntime::pollSensors(double nowMillisecondsValue) {
    if (!context || !host) return;
    if (accelActive && !accelCallbacks.empty() &&
        (lastAccelPoll == 0.0 || nowMillisecondsValue - lastAccelPoll >= accelInterval)) {
        lastAccelPoll = nowMillisecondsValue;
        JsonValue state = host->motionState();
        const JsonValue* accel = state.find("accel");
        if (accel && accel->isArray() && accel->size() >= 3) {
            JSValue event = JS_NewObject(context);
            JS_SetPropertyStr(context, event, "x",
                              JS_NewFloat64(context, accel->at(0).asNumber()));
            JS_SetPropertyStr(context, event, "y",
                              JS_NewFloat64(context, accel->at(1).asNumber()));
            JS_SetPropertyStr(context, event, "z",
                              JS_NewFloat64(context, accel->at(2).asNumber()));
            for (JSValue fn : accelCallbacks) {
                callJsFunction(fn, page, 1, &event, "onAccelerometerChange");
            }
            JS_FreeValue(context, event);
        }
    }
    if (gyroActive && !gyroCallbacks.empty() &&
        (lastGyroPoll == 0.0 || nowMillisecondsValue - lastGyroPoll >= gyroInterval)) {
        lastGyroPoll = nowMillisecondsValue;
        JsonValue state = host->motionState();
        const JsonValue* gyro = state.find("gyro");
        if (gyro && gyro->isArray() && gyro->size() >= 3) {
            JSValue event = JS_NewObject(context);
            JS_SetPropertyStr(context, event, "x",
                              JS_NewFloat64(context, gyro->at(0).asNumber()));
            JS_SetPropertyStr(context, event, "y",
                              JS_NewFloat64(context, gyro->at(1).asNumber()));
            JS_SetPropertyStr(context, event, "z",
                              JS_NewFloat64(context, gyro->at(2).asNumber()));
            for (JSValue fn : gyroCallbacks) {
                callJsFunction(fn, page, 1, &event, "onGyroscopeChange");
            }
            JS_FreeValue(context, event);
        }
    }
    if (!memoryCallbacks.empty() &&
        (lastMemoryPoll == 0.0 || nowMillisecondsValue - lastMemoryPoll >= 5000.0)) {
        lastMemoryPoll = nowMillisecondsValue;
        const int level = host->memoryWarningLevel();
        if (level > 0) {
            JSValue event = JS_NewObject(context);
            JS_SetPropertyStr(context, event, "level", JS_NewInt32(context, level));
            for (JSValue fn : memoryCallbacks) {
                callJsFunction(fn, page, 1, &event, "onMemoryWarning");
            }
            JS_FreeValue(context, event);
        }
    }
    if (!captureCallbacks.empty() &&
        (lastCapturePoll == 0.0 || nowMillisecondsValue - lastCapturePoll >= 100.0)) {
        lastCapturePoll = nowMillisecondsValue;
        if (host->consumeUserCapture()) {
            for (JSValue fn : captureCallbacks) {
                callJsFunction(fn, page, 0, nullptr, "onUserCaptureScreen");
            }
        }
    }
}

void JsRuntime::pumpTimers(double nowMillisecondsValue) {
    // 由逻辑线程驱动：定时器/轮询都在这里跑，慢脚本只会拖慢自己。
    std::lock_guard<std::recursive_timed_mutex> lock(mutex);
    syncStackTop();
    if (!context) return;
    pollNetworkStatus(nowMillisecondsValue);
    pollSensors(nowMillisecondsValue);
    pumpAnimationFrames(nowMillisecondsValue);
    pollSockets();
    // 音频状态轮询：50ms 一次足够，避免每帧都向宿主取快照。
    if (!audios.empty() && nowMillisecondsValue - lastAudioPoll >= 50.0) {
        lastAudioPoll = nowMillisecondsValue;
        pollAudio();
    }
    if (timers.empty()) return;

    struct Pending {
        JSValue fn = JS_UNDEFINED;
    };
    std::vector<Pending> due;
    for (auto it = timers.begin(); it != timers.end();) {
        if (nowMillisecondsValue < it->next) {
            ++it;
            continue;
        }
        Pending pending;
        pending.fn = JS_DupValue(context, it->fn);
        due.push_back(pending);
        if (it->repeat) {
            while (it->next <= nowMillisecondsValue) it->next += it->interval;
            ++it;
        } else {
            JS_FreeValue(context, it->fn);
            it = timers.erase(it);
        }
    }

    for (auto& pending : due) {
        callJsFunction(pending.fn, page, 0, nullptr, "timer");
        JS_FreeValue(context, pending.fn);
    }
}

}  // namespace miniapp
