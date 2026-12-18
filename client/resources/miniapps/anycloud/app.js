// AnyCloud · Switch 版（NXMiniApp 小程序）
//
// 把 AnyCloud 的核心能力搬到小程序容器里：多数据源（WebDAV / SMB / 本地 SD 卡）
// 统一浏览、在线播放、断点续传下载、最近播放与收藏、图片 / 文本 / PDF 阅读，
// 以及一套可长期留在 SD 卡上的任务与记录。
//
// 容器限制（决定了下面的写法）：
// 1. 没有 require：所有公共能力都放在 App 对象上，页面用 getApp().xxx 调用。
// 2. app.js 会被每个页面的运行时各执行一次，所以实例状态只在本页有效；
//    跨页需要共享的数据一律走 wx.setStorageSync（按小程序隔离落盘）。
// 3. wx.request 支持任意 method，WebDAV 的 PROPFIND / MKCOL / MOVE / COPY
//    不会被降级成 GET；非 GET 且 data 为字符串时原样发送请求体。
// 4. 文件系统分两套：fs 只能访问小程序沙盒，SD 卡全盘读写用 wx.nx.storage。
// 5. 没有 Promise 化的 wx API，这里统一用 Promise 包一层。

App({
  globalData: {
    version: '1.0.0',
    // 默认下载目录：SD 卡根下的 AnyCloud（wx.nx.storage 用 / 开头，不带 sdmc:）
    defaultDownloadDir: '/AnyCloud',
    // 分片大小：一次 Range 请求读 1MB，兼顾内存与进度粒度
    chunkSize: 1024 * 1024
  },

  VIDEO_EXT: ['mp4', 'mkv', 'avi', 'mov', 'wmv', 'flv', 'ts', 'm2ts', 'webm', 'mpg',
    'mpeg', 'rmvb', 'rm', '3gp', 'm3u8', 'vob', 'm4v'],
  AUDIO_EXT: ['mp3', 'flac', 'wav', 'aac', 'ogg', 'm4a', 'wma', 'ape', 'opus'],
  IMAGE_EXT: ['jpg', 'jpeg', 'png', 'gif', 'webp', 'bmp', 'heic', 'avif'],
  TEXT_EXT: ['txt', 'md', 'log', 'json', 'xml', 'ini', 'srt', 'ass', 'ssa', 'nfo', 'csv'],

  // ==================== 基础工具 ====================

  uid() {
    return Date.now().toString(36) + Math.random().toString(36).slice(2, 8);
  },

  isArray(v) {
    return Object.prototype.toString.call(v) === '[object Array]';
  },

  // 把各类路径统一成 /a/b/c（不带结尾斜杠），越界的 .. 会被吃掉。
  normPath(p) {
    var s = String(p === undefined || p === null ? '/' : p).replace(/\\/g, '/');
    var parts = s.split('/');
    var out = [];
    for (var i = 0; i < parts.length; i++) {
      var seg = parts[i];
      if (!seg || seg === '.') continue;
      if (seg === '..') { out.pop(); continue; }
      out.push(seg);
    }
    return '/' + out.join('/');
  },

  withSlash(p) {
    var s = this.normPath(p);
    return s === '/' ? '/' : s + '/';
  },

  joinPath(dir, name) {
    return this.normPath(String(dir || '/') + '/' + String(name || ''));
  },

  parentPath(p) {
    var s = this.normPath(p);
    if (s === '/') return '/';
    return this.normPath(s.replace(/\/[^/]+$/, ''));
  },

  baseName(p) {
    var s = this.normPath(p);
    if (s === '/') return '/';
    return s.slice(s.lastIndexOf('/') + 1);
  },

  extOf(name) {
    var n = String(name || '');
    var i = n.lastIndexOf('.');
    if (i < 0 || i === n.length - 1) return '';
    return n.slice(i + 1).toLowerCase();
  },

  kindOf(name) {
    var ext = this.extOf(name);
    if (this.VIDEO_EXT.indexOf(ext) >= 0) return 'video';
    if (this.AUDIO_EXT.indexOf(ext) >= 0) return 'audio';
    if (this.IMAGE_EXT.indexOf(ext) >= 0) return 'image';
    if (ext === 'pdf') return 'pdf';
    if (this.TEXT_EXT.indexOf(ext) >= 0) return 'text';
    return 'file';
  },

  kindLabel(kind) {
    var map = {
      dir: '目录', video: '视频', audio: '音频', image: '图片',
      pdf: 'PDF', text: '文本', file: '文件'
    };
    return map[kind] || '文件';
  },

  fmtSize(bytes) {
    var n = Number(bytes) || 0;
    if (n <= 0) return '0 B';
    if (n < 1024) return n + ' B';
    if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB';
    if (n < 1024 * 1024 * 1024) return (n / 1024 / 1024).toFixed(1) + ' MB';
    return (n / 1024 / 1024 / 1024).toFixed(2) + ' GB';
  },

  fmtTime(ms) {
    var t = Number(ms) || 0;
    if (t <= 0) return '';
    var d = new Date(t);
    function p(x) { return x < 10 ? '0' + x : '' + x; }
    return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) +
      ' ' + p(d.getHours()) + ':' + p(d.getMinutes());
  },

  fmtClock(sec) {
    var s = Math.max(0, Math.floor(Number(sec) || 0));
    var h = Math.floor(s / 3600);
    var m = Math.floor((s % 3600) / 60);
    var r = s % 60;
    function p(x) { return x < 10 ? '0' + x : '' + x; }
    return (h > 0 ? h + ':' : '') + p(m) + ':' + p(r);
  },

  // SD 卡路径（/switch/...）→ 播放器认的 sdmc:/switch/...
  localSrc(path) {
    var p = String(path || '/');
    if (p.indexOf('sdmc:') === 0) return p;
    return 'sdmc:' + (p.charAt(0) === '/' ? p : '/' + p);
  },

  // 展示用：SD 卡根目录显示成「SD 卡」
  displayPath(p) {
    var s = this.normPath(p);
    if (s === '/') return 'SD 卡';
    return s;
  },

  // ==================== 存储层 ====================

  read(key, fallback) {
    try {
      var v = wx.getStorageSync(key);
      if (v === '' || v === null || v === undefined) return fallback;
      return v;
    } catch (e) {
      return fallback;
    }
  },

  write(key, value) {
    try { wx.setStorageSync(key, value); } catch (e) {}
  },

  sources() {
    var list = this.read('ac.sources', []);
    return this.isArray(list) ? list : [];
  },

  saveSources(list) {
    this.write('ac.sources', list || []);
  },

  sourceById(id) {
    var list = this.sources();
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === id) return list[i];
    }
    return null;
  },

  upsertSource(src) {
    var list = this.sources();
    var found = false;
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === src.id) { list[i] = src; found = true; }
    }
    if (!found) list.push(src);
    this.saveSources(list);
    if (!this.defaultSourceId()) this.setDefaultSource(src.id);
    return src;
  },

  removeSource(id) {
    var list = this.sources();
    var next = [];
    for (var i = 0; i < list.length; i++) {
      if (list[i].id !== id) next.push(list[i]);
    }
    this.saveSources(next);
    if (this.defaultSourceId() === id) {
      this.setDefaultSource(next.length ? next[0].id : '');
    }
  },

  defaultSourceId() {
    return this.read('ac.defaultSource', '') || '';
  },

  setDefaultSource(id) {
    this.write('ac.defaultSource', id || '');
  },

  // 当前数据源：优先指定，其次默认，最后第一个
  currentSource(queryId) {
    if (queryId) {
      var hit = this.sourceById(queryId);
      if (hit) return hit;
    }
    var def = this.sourceById(this.defaultSourceId());
    if (def) return def;
    var list = this.sources();
    return list.length ? list[0] : null;
  },

  settings() {
    var s = this.read('ac.settings', {});
    if (!s || typeof s !== 'object' || this.isArray(s)) s = {};
    if (!s.downloadDir) s.downloadDir = this.globalData.defaultDownloadDir;
    return s;
  },

  patchSettings(patch) {
    var s = this.settings();
    for (var k in patch) {
      if (Object.prototype.hasOwnProperty.call(patch, k)) s[k] = patch[k];
    }
    if (!s.downloadDir) s.downloadDir = this.globalData.defaultDownloadDir;
    this.write('ac.settings', s);
    return s;
  },

  // ==================== 最近播放 ====================

  recents() {
    var list = this.read('ac.recent', []);
    return this.isArray(list) ? list : [];
  },

  recKey(sourceId, path) {
    return String(sourceId) + '|' + String(path);
  },

  // 记录一条最近条目；pos / dur 用来做续播
  recordRecent(entry) {
    if (!entry || !entry.sourceId || !entry.path) return;
    var list = this.recents();
    var key = this.recKey(entry.sourceId, entry.path);
    var next = [];
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) !== key) next.push(list[i]);
    }
    next.unshift({
      sourceId: entry.sourceId,
      sourceName: entry.sourceName || '',
      path: entry.path,
      name: entry.name || this.baseName(entry.path),
      kind: entry.kind || this.kindOf(entry.name || entry.path),
      size: entry.size || 0,
      pos: entry.pos || 0,
      dur: entry.dur || 0,
      at: Date.now()
    });
    if (next.length > 80) next = next.slice(0, 80);
    this.write('ac.recent', next);
  },

  // 播放进度单独更新，避免每次 timeupdate 都重排顺序
  updateProgress(sourceId, path, pos, dur) {
    var list = this.recents();
    var key = this.recKey(sourceId, path);
    var changed = false;
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) === key) {
        list[i].pos = Math.max(0, Math.floor(pos || 0));
        if (dur) list[i].dur = Math.floor(dur);
        list[i].at = list[i].at || Date.now();
        changed = true;
        break;
      }
    }
    if (changed) this.write('ac.recent', list);
  },

  recentFor(sourceId, path) {
    var list = this.recents();
    var key = this.recKey(sourceId, path);
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) === key) return list[i];
    }
    return null;
  },

  removeRecent(sourceId, path) {
    var list = this.recents();
    var key = this.recKey(sourceId, path);
    var next = [];
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) !== key) next.push(list[i]);
    }
    this.write('ac.recent', next);
  },

  clearRecents() {
    this.write('ac.recent', []);
  },

  // ==================== 收藏 ====================

  favorites() {
    var list = this.read('ac.favorites', []);
    return this.isArray(list) ? list : [];
  },

  isFavorite(sourceId, path) {
    var list = this.favorites();
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) === this.recKey(sourceId, path)) return true;
    }
    return false;
  },

  toggleFavorite(item) {
    if (!item || !item.sourceId || !item.path) return false;
    var list = this.favorites();
    var key = this.recKey(item.sourceId, item.path);
    var next = [];
    var existed = false;
    for (var i = 0; i < list.length; i++) {
      if (this.recKey(list[i].sourceId, list[i].path) === key) { existed = true; continue; }
      next.push(list[i]);
    }
    if (!existed) {
      next.unshift({
        sourceId: item.sourceId,
        sourceName: item.sourceName || '',
        path: item.path,
        name: item.name || this.baseName(item.path),
        kind: item.kind || this.kindOf(item.name || item.path),
        size: item.size || 0,
        at: Date.now()
      });
      if (next.length > 200) next = next.slice(0, 200);
    }
    this.write('ac.favorites', next);
    return !existed;
  },

  clearFavorites() {
    this.write('ac.favorites', []);
  },

  // ==================== HTTP ====================

  httpLog() {
    var list = this.read('ac.httpLog', []);
    return this.isArray(list) ? list : [];
  },

  logHttp(entry) {
    var list = this.httpLog();
    list.unshift(entry);
    if (list.length > 120) list = list.slice(0, 120);
    this.write('ac.httpLog', list);
  },

  clearHttpLog() {
    this.write('ac.httpLog', []);
  },

  byteLength(data) {
    if (!data) return 0;
    if (typeof data === 'string') return data.length;
    if (typeof data.byteLength === 'number') return data.byteLength;
    return 0;
  },

  // 统一的请求包装：回调风格 → Promise，并记录一条网络日志
  http(opts) {
    var self = this;
    var log = opts.log !== false;
    var method = opts.method || 'GET';
    var started = Date.now();
    return new Promise(function (resolve, reject) {
      wx.request({
        url: opts.url,
        method: method,
        data: opts.data,
        header: opts.header || {},
        timeout: opts.timeout || 20000,
        responseType: opts.responseType || 'text',
        success: function (res) {
          if (log) {
            self.logHttp({
              at: started, ms: Date.now() - started, method: method,
              url: opts.url, status: res.statusCode || 0,
              bytes: self.byteLength(res.data)
            });
          }
          resolve(res);
        },
        fail: function (err) {
          var raw = (err && err.errMsg) ? String(err.errMsg) : '网络请求失败';
          var msg = raw.replace(/^request:fail\s*/, '') || '网络请求失败';
          if (log) {
            self.logHttp({
              at: started, ms: Date.now() - started, method: method,
              url: opts.url, status: 0, error: msg
            });
          }
          reject(new Error(msg));
        }
      });
    });
  },

  // ==================== 编码工具 ====================

  utf8Bytes(text) {
    var out = [];
    var s = String(text);
    for (var i = 0; i < s.length; i++) {
      var c = s.charCodeAt(i);
      if (c < 0x80) {
        out.push(c);
      } else if (c < 0x800) {
        out.push(0xC0 | (c >> 6));
        out.push(0x80 | (c & 63));
      } else if (c < 0xD800 || c >= 0xE000) {
        out.push(0xE0 | (c >> 12));
        out.push(0x80 | ((c >> 6) & 63));
        out.push(0x80 | (c & 63));
      } else {
        var c2 = s.charCodeAt(++i);
        var cp = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
        out.push(0xF0 | (cp >> 18));
        out.push(0x80 | ((cp >> 12) & 63));
        out.push(0x80 | ((cp >> 6) & 63));
        out.push(0x80 | (cp & 63));
      }
    }
    return out;
  },

  b64(text) {
    var chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    var bytes = this.utf8Bytes(text);
    var out = '';
    for (var i = 0; i < bytes.length; i += 3) {
      var b0 = bytes[i];
      var b1 = i + 1 < bytes.length ? bytes[i + 1] : -1;
      var b2 = i + 2 < bytes.length ? bytes[i + 2] : -1;
      out += chars.charAt(b0 >> 2);
      out += chars.charAt(((b0 & 3) << 4) | ((b1 < 0 ? 0 : b1) >> 4));
      out += b1 < 0 ? '=' : chars.charAt(((b1 & 15) << 2) | ((b2 < 0 ? 0 : b2) >> 6));
      out += b2 < 0 ? '=' : chars.charAt(b2 & 63);
    }
    return out;
  },

  // ArrayBuffer → 字符串（UTF-8，无法解码的字节按 ? 处理）
  utf8Decode(buffer) {
    if (!buffer) return '';
    var bytes = new Uint8Array(buffer);
    var out = '';
    var i = 0;
    while (i < bytes.length) {
      var b0 = bytes[i++];
      if (b0 < 0x80) {
        out += String.fromCharCode(b0);
        continue;
      }
      if (b0 < 0xC0) continue;  // 孤立的续字节，跳过
      if (b0 < 0xE0) {
        var b1 = bytes[i++];
        out += String.fromCharCode(((b0 & 31) << 6) | (b1 & 63));
        continue;
      }
      if (b0 < 0xF0) {
        var b2 = bytes[i++];
        var b3 = bytes[i++];
        out += String.fromCharCode(((b0 & 15) << 12) | ((b2 & 63) << 6) | (b3 & 63));
        continue;
      }
      var b4 = bytes[i++];
      var b5 = bytes[i++];
      var b6 = bytes[i++];
      var cp = ((b0 & 7) << 18) | ((b4 & 63) << 12) | ((b5 & 63) << 6) | (b6 & 63);
      cp -= 0x10000;
      out += String.fromCharCode(0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
    }
    return out;
  },

  // ==================== WebDAV ====================

  wdAuth(source) {
    var user = source.user || '';
    var pass = source.pass || '';
    return 'Basic ' + this.b64(user + ':' + pass);
  },

  wdBasePath(source) {
    var url = String(source.url || '');
    var m = url.match(/^[a-zA-Z]+:\/\/[^/]+(\/.*)?$/);
    var p = (m && m[1]) ? m[1] : '/';
    if (p.charAt(p.length - 1) !== '/') p += '/';
    return p;
  },

  encodePath(path) {
    var s = String(path || '/');
    var parts = s.split('/');
    var out = [];
    for (var i = 0; i < parts.length; i++) {
      if (!parts[i]) continue;
      out.push(encodeURIComponent(parts[i]));
    }
    var joined = '/' + out.join('/');
    if (joined !== '/' && s.charAt(s.length - 1) === '/') joined += '/';
    return joined;
  },

  wdUrl(source, path) {
    var base = String(source.url || '').replace(/\/+$/, '');
    return base + this.encodePath(path || '/');
  },

  // 带 Basic Auth 的直链：mpv 读外挂字幕时不会带上 video 的 http-headers，
  // 只能把账号写进 URL，libcurl 会自动做 Basic 认证。
  wdAuthUrl(source, path) {
    var url = this.wdUrl(source, path);
    if (!source.user) return url;
    var user = encodeURIComponent(source.user || '');
    var pass = encodeURIComponent(source.pass || '');
    return url.replace('://', '://' + user + ':' + pass + '@');
  },

  xmlDecode(text) {
    return String(text || '')
      .replace(/&#x([0-9a-fA-F]+);/g, function (m, hex) {
        return String.fromCharCode(parseInt(hex, 16));
      })
      .replace(/&#(\d+);/g, function (m, dec) {
        return String.fromCharCode(Number(dec));
      })
      .replace(/&lt;/g, '<')
      .replace(/&gt;/g, '>')
      .replace(/&quot;/g, '"')
      .replace(/&apos;/g, "'")
      .replace(/&amp;/g, '&');
  },

  // 解析 PROPFIND 的 multistatus：注意不能依赖 DOM，只能按标签切块
  parseDav(xml, dir, source) {
    var text = String(xml || '');
    var basePath = this.wdBasePath(source);
    var target = this.withSlash(dir);
    var blocks = text.split(/<\/[a-zA-Z0-9]*:?response>/i);
    var out = [];
    for (var i = 0; i < blocks.length; i++) {
      var block = blocks[i];
      var hrefMatch = block.match(/<[a-zA-Z0-9]*:?href[^>]*>([\s\S]*?)<\/[a-zA-Z0-9]*:?href>/i);
      if (!hrefMatch) continue;
      var href = this.xmlDecode(hrefMatch[1]).replace(/^[a-zA-Z]+:\/\/[^/]+/, '');
      var decoded = href;
      try { decoded = decodeURIComponent(href); } catch (e) {}
      if (decoded.indexOf(basePath) !== 0) continue;
      var rel = this.normPath('/' + decoded.slice(basePath.length));
      var isDir = /:?collection/i.test(block);
      if (this.withSlash(rel) === target) continue;  // 目录自身
      if (rel === '/') continue;
      var name = this.baseName(rel);
      if (!name) continue;
      var size = 0;
      var sizeMatch = block.match(/<[a-zA-Z0-9]*:?getcontentlength[^>]*>(\d+)/i);
      if (sizeMatch) size = Number(sizeMatch[1]) || 0;
      var mtime = 0;
      var timeMatch = block.match(/<[a-zA-Z0-9]*:?getlastmodified[^>]*>([\s\S]*?)<\/[a-zA-Z0-9]*:?getlastmodified>/i);
      if (timeMatch) {
        var parsed = Date.parse(this.xmlDecode(timeMatch[1]));
        if (parsed) mtime = parsed;
      }
      if (isDir) size = 0;
      out.push({ name: name, path: rel, isDir: isDir, size: size, mtime: mtime });
    }
    return out;
  },

  wdList(source, path) {
    var self = this;
    var dir = this.normPath(path || '/');
    var body = '<?xml version="1.0" encoding="utf-8"?>' +
      '<d:propfind xmlns:d="DAV:"><d:prop>' +
      '<d:resourcetype/><d:getcontentlength/><d:getlastmodified/>' +
      '<d:displayname/>' +
      '</d:prop></d:propfind>';
    return this.http({
      url: this.wdUrl(source, this.withSlash(dir)),
      method: 'PROPFIND',
      data: body,
      timeout: 20000,
      header: {
        'Depth': '1',
        'Content-Type': 'application/xml; charset=utf-8',
        'Authorization': this.wdAuth(source)
      }
    }).then(function (res) {
      if (res.statusCode === 401 || res.statusCode === 403) {
        throw new Error('认证失败（HTTP ' + res.statusCode + '），请检查用户名与密码');
      }
      if (res.statusCode === 404) throw new Error('目录不存在（HTTP 404）');
      if (res.statusCode !== 207 && res.statusCode !== 200) {
        throw new Error('列目录失败：HTTP ' + res.statusCode);
      }
      return self.parseDav(res.data, dir, source);
    });
  },

  // 文件操作：全部走 WebDAV 原生方法
  wdMkdir(source, path) {
    return this.http({
      url: this.wdUrl(source, this.withSlash(path)),
      method: 'MKCOL',
      header: { 'Authorization': this.wdAuth(source) },
      timeout: 15000
    }).then(function (res) {
      if (res.statusCode >= 400 && res.statusCode !== 405) {
        throw new Error('新建目录失败：HTTP ' + res.statusCode);
      }
      return true;
    });
  },

  wdRemove(source, path) {
    return this.http({
      url: this.wdUrl(source, path),
      method: 'DELETE',
      header: { 'Authorization': this.wdAuth(source) },
      timeout: 20000
    }).then(function (res) {
      if (res.statusCode >= 400 && res.statusCode !== 404) {
        throw new Error('删除失败：HTTP ' + res.statusCode);
      }
      return true;
    });
  },

  wdMove(source, from, to, overwrite) {
    return this.http({
      url: this.wdUrl(source, from),
      method: 'MOVE',
      header: {
        'Authorization': this.wdAuth(source),
        'Destination': this.wdUrl(source, to),
        'Overwrite': overwrite ? 'T' : 'F'
      },
      timeout: 20000
    }).then(function (res) {
      if (res.statusCode >= 400) throw new Error('移动失败：HTTP ' + res.statusCode);
      return true;
    });
  },

  wdCopy(source, from, to, overwrite) {
    return this.http({
      url: this.wdUrl(source, from),
      method: 'COPY',
      header: {
        'Authorization': this.wdAuth(source),
        'Destination': this.wdUrl(source, to),
        'Overwrite': overwrite ? 'T' : 'F'
      },
      timeout: 60000
    }).then(function (res) {
      if (res.statusCode >= 400) throw new Error('复制失败：HTTP ' + res.statusCode);
      return true;
    });
  },

  // 探测单个路径（用于确认外挂字幕是否存在）
  wdStat(source, path) {
    var body = '<?xml version="1.0" encoding="utf-8"?>' +
      '<d:propfind xmlns:d="DAV:"><d:prop><d:resourcetype/><d:getcontentlength/>' +
      '</d:prop></d:propfind>';
    return this.http({
      url: this.wdUrl(source, path),
      method: 'PROPFIND',
      data: body,
      timeout: 12000,
      log: false,
      header: {
        'Depth': '0',
        'Content-Type': 'application/xml; charset=utf-8',
        'Authorization': this.wdAuth(source)
      }
    }).then(function (res) {
      if (res.statusCode >= 400) return null;
      var text = String(res.data || '');
      return {
        isDir: /:?collection/i.test(text),
        size: Number((text.match(/getcontentlength[^>]*>(\d+)/i) || [0, 0])[1]) || 0
      };
    });
  },

  // ==================== SMB ====================

  ensureSmb(source) {
    var self = this;
    if (!this._smbIds) this._smbIds = {};
    if (!this._smbPending) this._smbPending = {};
    if (this._smbIds[source.id]) return Promise.resolve(this._smbIds[source.id]);
    if (this._smbPending[source.id]) return this._smbPending[source.id];
    var p = new Promise(function (resolve, reject) {
      wx.smb.connect({
        server: source.server || '',
        share: source.share || '',
        user: source.user || '',
        password: source.pass || '',
        domain: source.domain || '',
        success: function (res) {
          self._smbIds[source.id] = res.id;
          resolve(res.id);
        },
        fail: function (err) {
          var msg = (err && err.errMsg) ? String(err.errMsg) : 'SMB 连接失败';
          reject(new Error(msg.replace(/^smb\.connect:fail\s*/, '') || 'SMB 连接失败'));
        }
      });
    });
    this._smbPending[source.id] = p;
    return p;
  },

  smbList(source, path) {
    var self = this;
    var dir = this.normPath(path || '/');
    return this.ensureSmb(source).then(function (id) {
      return new Promise(function (resolve, reject) {
        wx.smb.listFiles({
          id: id,
          path: dir,
          success: function (files) {
            var out = [];
            var list = files || [];
            for (var i = 0; i < list.length; i++) {
              var f = list[i];
              var full = String(f.name || '');
              var name = full.replace(/\/+$/, '');
              name = name.slice(name.lastIndexOf('/') + 1);
              if (!name) continue;
              out.push({
                name: name,
                path: self.normPath(full),
                isDir: !!f.isDir,
                size: f.isDir ? 0 : (Number(f.size) || 0),
                mtime: 0
              });
            }
            resolve(out);
          },
          fail: function (err) {
            var msg = (err && err.errMsg) ? String(err.errMsg) : 'SMB 列目录失败';
            reject(new Error(msg.replace(/^smb\.listFiles:fail\s*/, '') || 'SMB 列目录失败'));
          }
        });
      });
    });
  },

  smbStreamUrl(source, path) {
    var self = this;
    return this.ensureSmb(source).then(function (id) {
      var url = wx.smb.streamUrl({ id: id, path: self.normPath(path) });
      if (!url) throw new Error('SMB 流代理端口不可用，请稍后重试');
      return url;
    });
  },

  // ==================== 本地 SD 卡 ====================

  localList(source, path) {
    var dir = this.normPath(path || (source && source.root) || '/');
    var raw;
    try {
      raw = wx.nx.storage.list(dir);
    } catch (e) {
      return Promise.reject(new Error('无法读取目录：' + this.displayPath(dir)));
    }
    var out = [];
    var list = raw || [];
    for (var i = 0; i < list.length; i++) {
      var f = list[i];
      if (!f || !f.name) continue;
      out.push({
        name: f.name,
        path: this.normPath(f.path || this.joinPath(dir, f.name)),
        isDir: !!f.isDir,
        size: f.isDir ? 0 : (Number(f.size) || 0),
        mtime: Number(f.mtime) || 0
      });
    }
    return Promise.resolve(out);
  },

  // ==================== 统一目录列表 ====================

  listDir(source, path) {
    if (!source) return Promise.reject(new Error('还没有数据源，请先到「设置」里添加'));
    if (source.type === 'local') return this.localList(source, path);
    if (source.type === 'smb') return this.smbList(source, path);
    return this.wdList(source, path);
  },

  // 目录项补上类型、大小文案，并按「目录优先 + 名称」排序
  decorate(items) {
    var out = [];
    var list = items || [];
    for (var i = 0; i < list.length; i++) {
      var it = list[i];
      var kind = it.isDir ? 'dir' : this.kindOf(it.name);
      var meta = [];
      if (it.isDir) meta.push('文件夹');
      else meta.push(this.fmtSize(it.size));
      var timeText = this.fmtTime(it.mtime);
      if (timeText) meta.push(timeText);
      out.push({
        name: it.name,
        path: it.path,
        isDir: !!it.isDir,
        size: it.size || 0,
        mtime: it.mtime || 0,
        kind: kind,
        badge: this.kindLabel(kind),
        sizeText: it.isDir ? '' : this.fmtSize(it.size),
        metaText: meta.join(' · ')
      });
    }
    out.sort(function (a, b) {
      if (a.isDir !== b.isDir) return a.isDir ? -1 : 1;
      var an = a.name.toLowerCase();
      var bn = b.name.toLowerCase();
      if (an < bn) return -1;
      if (an > bn) return 1;
      return 0;
    });
    return out;
  },

  // ==================== 播放 / 预览地址 ====================

  // 解析成 { url, headers }：headers 是对象，给 Range 请求用；
  // headerText 是 mpv 能吃的 "Key: Value,Key: Value" 字符串。
  resolveStream(source, path) {
    var self = this;
    if (!source) return Promise.reject(new Error('数据源不存在'));
    if (source.type === 'local') {
      return Promise.resolve({ url: this.localSrc(path), headers: {}, headerText: '' });
    }
    if (source.type === 'smb') {
      return this.smbStreamUrl(source, path).then(function (url) {
        return { url: url, headers: {}, headerText: '' };
      });
    }
    var url = this.wdUrl(source, path);
    var auth = this.wdAuth(source);
    return Promise.resolve({
      url: url,
      headers: { 'Authorization': auth },
      headerText: 'Authorization: ' + auth
    });
  },

  // 图片地址：本地走平台路径，SMB 用容器支持的 smb:// 方案，WebDAV 带鉴权头
  imageSource(source, path) {
    var self = this;
    if (source.type === 'local') {
      return Promise.resolve({ url: this.localSrc(path), headers: '' });
    }
    if (source.type === 'smb') {
      return this.ensureSmb(source).then(function (id) {
        return { url: 'smb://' + id + self.normPath(path), headers: '' };
      });
    }
    return Promise.resolve({
      url: this.wdUrl(source, path),
      headers: 'Authorization: ' + this.wdAuth(source)
    });
  },

  // 读取文本前若干字节（远端用 Range，本地直接分片读）
  readText(source, path, maxBytes) {
    var self = this;
    var limit = maxBytes || 262144;
    if (source.type === 'local') {
      try {
        var buffer = wx.nx.storage.readFile(path, 0, limit);
        return Promise.resolve(this.utf8Decode(buffer));
      } catch (e) {
        return Promise.reject(new Error('读取文件失败'));
      }
    }
    return this.resolveStream(source, path).then(function (info) {
      var header = {};
      for (var k in info.headers) header[k] = info.headers[k];
      header['Range'] = 'bytes=0-' + (limit - 1);
      return self.http({
        url: info.url, method: 'GET', header: header,
        responseType: 'arraybuffer', timeout: 20000
      }).then(function (res) {
        if (res.statusCode >= 400) throw new Error('读取失败：HTTP ' + res.statusCode);
        return self.utf8Decode(res.data);
      });
    });
  },

  // ==================== 下载任务 ====================

  transfers() {
    var list = this.read('ac.transfers', []);
    return this.isArray(list) ? list : [];
  },

  saveTransfers(list) {
    this.write('ac.transfers', list || []);
  },

  taskById(id) {
    var list = this.transfers();
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === id) return list[i];
    }
    return null;
  },

  updateTask(id, patch) {
    var list = this.transfers();
    var task = null;
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === id) {
        for (var k in patch) {
          if (Object.prototype.hasOwnProperty.call(patch, k)) list[i][k] = patch[k];
        }
        task = list[i];
        break;
      }
    }
    if (task) this.saveTransfers(list);
    return task;
  },

  setTaskStatus(id, status, error) {
    return this.updateTask(id, { status: status, error: error || '' });
  },

  // 目标路径去重：同名文件自动加 (1) (2)
  uniqueDest(dir, name) {
    var target = this.normPath(dir + '/' + name);
    var base = name;
    var ext = '';
    var dot = name.lastIndexOf('.');
    if (dot > 0) {
      base = name.slice(0, dot);
      ext = name.slice(dot);
    }
    var n = 1;
    while (n < 100) {
      var exists = false;
      try { exists = wx.nx.storage.exists(target); } catch (e) { exists = false; }
      if (!exists) return target;
      target = this.normPath(dir + '/' + base + ' (' + n + ')' + ext);
      n++;
    }
    return target;
  },

  enqueueDownload(source, file) {
    var list = this.transfers();
    for (var i = 0; i < list.length; i++) {
      if (list[i].sourceId === source.id && list[i].path === file.path &&
          list[i].status !== 'done' && list[i].status !== 'error') {
        return list[i];
      }
    }
    var dir = this.settings().downloadDir || this.globalData.defaultDownloadDir;
    var task = {
      id: this.uid(),
      sourceId: source.id,
      sourceName: source.name || '',
      path: file.path,
      name: file.name,
      size: file.size || 0,
      written: 0,
      dest: this.uniqueDest(dir, file.name),
      status: 'waiting',
      error: '',
      at: Date.now()
    };
    list.unshift(task);
    if (list.length > 80) list = list.slice(0, 80);
    this.saveTransfers(list);
    return task;
  },

  removeTransfer(id) {
    var handle = this._runs && this._runs[id];
    if (handle) handle.canceled = true;
    var list = this.transfers();
    var next = [];
    var removed = null;
    for (var i = 0; i < list.length; i++) {
      if (list[i].id === id) removed = list[i];
      else next.push(list[i]);
    }
    this.saveTransfers(next);
    // 已下了一半的任务，顺手清掉 SD 卡上的残留文件
    if (removed && removed.dest && removed.status !== 'done') {
      try { wx.nx.storage.unlink(removed.dest); } catch (e) {}
    }
  },

  pauseTransfer(id) {
    var handle = this._runs && this._runs[id];
    if (handle) {
      handle.paused = true;
      this.setTaskStatus(id, 'paused', '');
      return true;
    }
    this.setTaskStatus(id, 'paused', '');
    return false;
  },

  resumeTransfer(id) {
    var task = this.taskById(id);
    if (!task) return false;
    this.updateTask(id, { status: 'waiting', error: '' });
    return true;
  },

  // 执行一个下载任务：分片 Range 写入 SD 卡，支持暂停与断点续传。
  // hooks.onUpdate 每次进度变化时调用，页面用它刷新列表。
  runTransfer(id, hooks) {
    var self = this;
    var task = this.taskById(id);
    if (!task) return Promise.reject(new Error('任务不存在'));
    var source = this.sourceById(task.sourceId);
    if (!source) {
      this.setTaskStatus(id, 'error', '数据源已被删除');
      return Promise.reject(new Error('数据源已被删除'));
    }
    if (!this._runs) this._runs = {};
    var handle = { paused: false, canceled: false };
    this._runs[id] = handle;

    var notify = function () {
      if (hooks && hooks.onUpdate) hooks.onUpdate();
    };

    var dest = task.dest;
    var dir = dest.slice(0, dest.lastIndexOf('/'));
    if (dir) {
      try { wx.nx.storage.mkdir(dir, true); } catch (e) {}
    }
    // 新任务先清掉同名残留，避免旧文件尾巴污染
    if (!task.written) {
      try { if (wx.nx.storage.exists(dest)) wx.nx.storage.unlink(dest); } catch (e) {}
    }

    var finish = function (status, error) {
      self.updateTask(id, { status: status, error: error || '' });
      delete self._runs[id];
      notify();
    };

    // 本地文件：源与目标都在 SD 卡上，直接分片搬运
    if (source.type === 'local') {
      this.updateTask(id, { status: 'running', error: '' });
      var total = task.size || 0;
      if (!total) {
        try { total = wx.nx.storage.stat(task.path).size; } catch (e) { total = 0; }
        self.updateTask(id, { size: total });
      }
      var stepLocal = function () {
        if (handle.canceled) { delete self._runs[id]; return Promise.resolve(); }
        if (handle.paused) {
          self.updateTask(id, { status: 'paused', error: '' });
          delete self._runs[id];
          notify();
          return Promise.resolve();
        }
        var current = self.taskById(id);
        if (!current) return Promise.resolve();
        if (total > 0 && current.written >= total) {
          finish('done', '');
          return Promise.resolve();
        }
        var length = total > 0 ? Math.min(self.globalData.chunkSize, total - current.written)
          : self.globalData.chunkSize;
        var buffer;
        try {
          buffer = wx.nx.storage.readFile(task.path, current.written, length);
        } catch (e) {
          finish('error', '读取源文件失败');
          return Promise.resolve();
        }
        if (!buffer || !buffer.byteLength) {
          finish('done', '');
          return Promise.resolve();
        }
        try {
          wx.nx.storage.writeFile(dest, buffer, current.written, false);
        } catch (e) {
          finish('error', '写入 SD 卡失败');
          return Promise.resolve();
        }
        var written = current.written + buffer.byteLength;
        self.updateTask(id, {
          written: written, size: total || written, status: 'running', error: ''
        });
        notify();
        return stepLocal();
      };
      return stepLocal();
    }

    return this.resolveStream(source, task.path).then(function (info) {
      self.updateTask(id, { status: 'running', error: '' });
      var total = task.size || 0;

      var step = function () {
        if (handle.canceled) {
          delete self._runs[id];
          return Promise.resolve();
        }
        if (handle.paused) {
          self.updateTask(id, { status: 'paused', error: '' });
          delete self._runs[id];
          notify();
          return Promise.resolve();
        }
        var current = self.taskById(id);
        if (!current) return Promise.resolve();
        if (total > 0 && current.written >= total) {
          finish('done', '');
          return Promise.resolve();
        }
        var length = total > 0
          ? Math.min(self.globalData.chunkSize, total - current.written)
          : self.globalData.chunkSize;
        var header = {};
        for (var k in info.headers) header[k] = info.headers[k];
        header['Range'] = 'bytes=' + current.written + '-' + (current.written + length - 1);
        return self.http({
          url: info.url, method: 'GET', header: header,
          responseType: 'arraybuffer', timeout: 30000, log: false
        }).then(function (res) {
          if (res.statusCode === 416) {
            // 服务端认为已经到文件尾，按完成处理
            finish('done', '');
            return;
          }
          if (res.statusCode !== 206 && res.statusCode !== 200) {
            throw new Error('下载失败：HTTP ' + res.statusCode);
          }
          var data = res.data;
          if (!data || !data.byteLength) throw new Error('下载数据为空');
          if (res.statusCode === 200 && current.written > 0) {
            throw new Error('该数据源不支持断点续传');
          }
          var offset = res.statusCode === 200 ? 0 : current.written;
          try {
            wx.nx.storage.writeFile(dest, data, offset, false);
          } catch (e) {
            throw new Error('写入 SD 卡失败');
          }
          var written = offset + data.byteLength;
          self.updateTask(id, {
            written: written, size: total || written, status: 'running', error: ''
          });
          notify();
          if (total > 0 && written >= total) {
            finish('done', '');
            return;
          }
          // 大小未知时，读到不足一个分片视为结束
          if (total <= 0 && data.byteLength < length) {
            finish('done', '');
            return;
          }
          return step();
        }).catch(function (err) {
          if (handle.paused) {
            self.updateTask(id, { status: 'paused', error: '' });
            delete self._runs[id];
            notify();
            return;
          }
          var msg = (err && err.message) || '下载中断';
          finish('error', msg);
        });
      };
      return step();
    }).catch(function (err) {
      delete self._runs[id];
      self.finishError(id, (err && err.message) || '下载失败');
      notify();
      throw err;
    });
  },

  finishError(id, msg) {
    this.updateTask(id, { status: 'error', error: msg || '下载失败' });
  },

  // ==================== 界面辅助 ====================

  toast(title) {
    wx.showToast({ title: String(title || '').slice(0, 40), icon: 'none', duration: 2000 });
  },

  alert(title, content) {
    wx.showModal({ title: String(title || ''), content: String(content || ''), showCancel: false });
  },

  confirm(title, content, onConfirm) {
    wx.showModal({
      title: String(title || ''),
      content: String(content || ''),
      success: function (res) { if (res.confirm && onConfirm) onConfirm(); }
    });
  },

  // 播放 / 阅读统一的跳转：根据类型选页面
  openItem(source, item, from) {
    if (!source) return;
    if (item.isDir) {
      wx.navigateTo({
        url: '/pages/files/files?sourceId=' + encodeURIComponent(source.id) +
          '&path=' + encodeURIComponent(item.path)
      });
      return;
    }
    if (item.kind === 'video' || item.kind === 'audio') {
      wx.navigateTo({
        url: '/pages/player/player?sourceId=' + encodeURIComponent(source.id) +
          '&path=' + encodeURIComponent(item.path) +
          '&name=' + encodeURIComponent(item.name) +
          '&size=' + (item.size || 0) +
          '&from=' + encodeURIComponent(from || '')
      });
      return;
    }
    wx.navigateTo({
      url: '/pages/viewer/viewer?sourceId=' + encodeURIComponent(source.id) +
        '&path=' + encodeURIComponent(item.path) +
        '&name=' + encodeURIComponent(item.name) +
        '&kind=' + encodeURIComponent(item.kind || 'file')
    });
  },

  // 外挂字幕探测：同目录下同名 .srt/.ass/.ssa/.vtt
  findSubtitle(source, path) {
    var self = this;
    var dir = this.parentPath(path);
    var name = this.baseName(path);
    var dot = name.lastIndexOf('.');
    var stem = dot > 0 ? name.slice(0, dot) : name;
    var variants = ['.srt', '.ass', '.ssa', '.vtt'];
    if (source.type === 'local') {
      for (var i = 0; i < variants.length; i++) {
        var candidate = this.joinPath(dir, stem + variants[i]);
        try {
          if (wx.nx.storage.exists(candidate)) return Promise.resolve(this.localSrc(candidate));
        } catch (e) {}
      }
      return Promise.resolve('');
    }
    if (source.type === 'smb') {
      return this.smbList(source, dir).then(function (items) {
        var map = {};
        for (var i = 0; i < items.length; i++) map[items[i].name.toLowerCase()] = items[i];
        for (var j = 0; j < variants.length; j++) {
          var hit = map[(stem + variants[j]).toLowerCase()];
          if (hit) {
            return self.ensureSmb(source).then(function (id) {
              return 'smb://' + id + hit.path;
            });
          }
        }
        return '';
      }).catch(function () { return ''; });
    }
    // WebDAV：列一次父目录，按文件名匹配字幕，比逐个 PROPFIND 探测快得多
    return this.wdList(source, dir).then(function (items) {
      var map = {};
      for (var i = 0; i < items.length; i++) map[items[i].name.toLowerCase()] = items[i];
      for (var j = 0; j < variants.length; j++) {
        var hit = map[(stem + variants[j]).toLowerCase()];
        if (hit && !hit.isDir) return self.wdAuthUrl(source, hit.path);
      }
      return '';
    }).catch(function () { return ''; });
  }
});
