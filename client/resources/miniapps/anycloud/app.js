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
    version: '1.2.0',
    // 默认下载目录：SD 卡根下的 AnyCloud（wx.nx.storage 用 / 开头，不带 sdmc:）
    defaultDownloadDir: '/AnyCloud',
    // 分片大小：一次 Range 请求读 1MB，兼顾内存与进度粒度
    chunkSize: 1024 * 1024,
    ua: 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 ' +
      '(KHTML, like Gecko) Chrome/124.0.0.0 Safari/537.36',
    // 夸克 CDN 认这个客户端标识，普通浏览器 UA 会被 403
    streamUa: 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 ' +
      'quark-cloud-drive/3.14.2 Chrome/112.0.5615.165 Electron/24.1.3.4 ' +
      'Safari/537.36 Channel/pckk_other_ch',
    // 百度 PCS 只认 netdisk 客户端标识
    baiduUa: 'netdisk;P2SP;3.0.0.8;netdisk;11.12.3;ANG-AN00;android-android;10.0;' +
      'JSbridge4.4.0;jointBridge;1.1.0;'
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

  // 封面徽标里的白色字形：容器没有图标字体，用通用几何符号近似原版的矢量图标
  kindGlyph(kind) {
    var map = {
      dir: '▤', video: '▶', audio: '♪', image: '◫',
      pdf: 'PDF', text: '≡', file: '≡'
    };
    return map[kind] || '≡';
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

  // 卡片元信息里的日期只到天，和原版一致
  fmtDate(ms) {
    var t = Number(ms) || 0;
    if (t <= 0) return '';
    var d = new Date(t);
    function p(x) { return x < 10 ? '0' + x : '' + x; }
    return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate());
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

  // ==================== 阅读进度 ====================
  //
  // 图片 / 文本 / PDF 都记一个「看到第几页」，下次打开直接接上。
  // 与最近播放分开存：看漫画和看视频是两套记录互不干扰。

  readingMap() {
    var m = this.read('ac.reading', {});
    if (!m || typeof m !== 'object' || this.isArray(m)) return {};
    return m;
  },

  readingOf(sourceId, path) {
    var map = this.readingMap();
    return map[this.recKey(sourceId, path)] || null;
  },

  saveReading(sourceId, path, info) {
    if (!sourceId || !path) return;
    var map = this.readingMap();
    var key = this.recKey(sourceId, path);
    var prev = map[key] || {};
    var next = {
      kind: info.kind || prev.kind || '',
      index: info.index === undefined ? (prev.index || 0) : info.index,
      page: info.page === undefined ? (prev.page || 0) : info.page,
      count: info.count === undefined ? (prev.count || 0) : info.count,
      at: Date.now()
    };
    map[key] = next;
    this.write('ac.reading', map);
  },

  clearReading() {
    this.write('ac.reading', {});
  },

  removeReading(sourceId, path) {
    var map = this.readingMap();
    var key = this.recKey(sourceId, path);
    if (map[key] === undefined) return;
    delete map[key];
    this.write('ac.reading', map);
  },

  // 书架：把阅读进度记录摊平成一条条可续读的书
  shelfList() {
    var map = this.readingMap();
    var out = [];
    for (var key in map) {
      if (!Object.prototype.hasOwnProperty.call(map, key)) continue;
      var rec = map[key] || {};
      var bar = key.indexOf('|');
      if (bar < 0) continue;
      var sourceId = key.slice(0, bar);
      var path = key.slice(bar + 1);
      var src = this.sourceById(sourceId);
      var count = Number(rec.count) || 0;
      var index = Number(rec.index) || 0;
      var page = Number(rec.page) || 0;
      var progressText = '';
      if (rec.kind === 'image') {
        progressText = count > 0 ? ('第 ' + (index + 1) + ' / ' + count + ' 张') : '未开始';
      } else {
        progressText = count > 0 ? ('第 ' + (page + 1) + ' / ' + count + ' 页') : '未开始';
      }
      var percent = 0;
      if (count > 0) {
        var done = rec.kind === 'image' ? index : page;
        percent = Math.min(100, Math.round((done / count) * 100));
      }
      out.push({
        sourceId: sourceId,
        path: path,
        name: this.baseName(path),
        kind: rec.kind || 'file',
        sourceName: src ? (src.name || this.sourceTypeLabel(src.type)) : '数据源已删除',
        missing: !src,
        progressText: progressText,
        progressWidth: percent,
        at: Number(rec.at) || 0,
        badge: rec.kind === 'image' ? '图' : (rec.kind === 'pdf' ? 'PDF' : '文')
      });
    }
    out.sort(function (a, b) { return b.at - a.at; });
    return out;
  },

  // ==================== 配置备份 ====================

  backupData() {
    return {
      app: 'anycloud',
      version: this.globalData.version,
      at: Date.now(),
      sources: this.sources(),
      settings: this.settings(),
      favorites: this.favorites()
    };
  },

  utf8Buffer(text) {
    var bytes = this.utf8Bytes(text);
    var buffer = new ArrayBuffer(bytes.length);
    var view = new Uint8Array(buffer);
    for (var i = 0; i < bytes.length; i++) view[i] = bytes[i];
    return buffer;
  },

  backupDir() {
    return this.settings().downloadDir || this.globalData.defaultDownloadDir;
  },

  // 导出到下载目录，文件名带时间戳
  exportBackup() {
    var dir = this.backupDir();
    try { wx.nx.storage.mkdir(dir, true); } catch (e) {}
    var d = new Date();
    function p(x) { return x < 10 ? '0' + x : '' + x; }
    var name = 'anycloud-backup-' + d.getFullYear() + p(d.getMonth() + 1) + p(d.getDate()) +
      '-' + p(d.getHours()) + p(d.getMinutes()) + '.json';
    var dest = this.normPath(dir + '/' + name);
    try {
      wx.nx.storage.writeFile(dest, this.utf8Buffer(JSON.stringify(this.backupData())), 0, false);
    } catch (e) {
      throw new Error('写入备份文件失败');
    }
    return dest;
  },

  listBackups() {
    var dir = this.backupDir();
    var out = [];
    try {
      var list = wx.nx.storage.list(dir) || [];
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        if (!f || f.isDir || !/^anycloud-backup-.*\.json$/i.test(f.name || '')) continue;
        out.push({
          name: f.name,
          path: this.normPath(f.path || this.joinPath(dir, f.name)),
          size: Number(f.size) || 0,
          mtime: Number(f.mtime) || 0
        });
      }
    } catch (e) {}
    out.sort(function (a, b) { return a.name < b.name ? 1 : -1; });
    return out;
  },

  importBackup(path) {
    var text = '';
    try {
      text = this.utf8Decode(wx.nx.storage.readFile(path, 0, 4 * 1024 * 1024));
    } catch (e) {
      throw new Error('读取备份文件失败');
    }
    var data = null;
    try { data = JSON.parse(text); } catch (e) { data = null; }
    if (!data || data.app !== 'anycloud' || !this.isArray(data.sources)) {
      throw new Error('这不是 AnyCloud 的备份文件');
    }
    this.saveSources(data.sources);
    if (data.settings && typeof data.settings === 'object' && !this.isArray(data.settings)) {
      this.write('ac.settings', data.settings);
    }
    if (this.isArray(data.favorites)) this.write('ac.favorites', data.favorites);
    if (!this.sourceById(this.defaultSourceId()) && data.sources.length) {
      this.setDefaultSource(data.sources[0].id);
    }
    return data.sources.length;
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

  // ==================== 错误日志 ====================
  //
  // 网络日志记的是「发了什么、回来了什么」，错误日志记的是「哪一步失败了」，
  // 排查时先看错误日志定位模块，再翻网络日志看具体请求。

  errorLog() {
    var list = this.read('ac.errors', []);
    return this.isArray(list) ? list : [];
  },

  recordError(scope, message) {
    var list = this.errorLog();
    list.unshift({
      scope: scope || '其他',
      message: String(message || '未知错误'),
      at: Date.now()
    });
    if (list.length > 80) list = list.slice(0, 80);
    this.write('ac.errors', list);
  },

  clearErrorLog() {
    this.write('ac.errors', []);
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
            self.recordError('网络', method + ' ' + opts.url + ' → ' + msg);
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
    if (this.isCloudType(source.type)) return this.cloudList(source, path);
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
        id: it.id || '',
        isDir: !!it.isDir,
        size: it.size || 0,
        mtime: it.mtime || 0,
        kind: kind,
        badge: this.kindLabel(kind),
        glyph: this.kindGlyph(kind),
        typeText: it.isDir ? '文件夹' : this.kindLabel(kind),
        dateText: this.fmtDate(it.mtime),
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
    if (this.isCloudType(source.type)) return this.cloudStream(source, path);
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
    if (this.isCloudType(source.type)) {
      return this.cloudStream(source, path).then(function (info) {
        return { url: info.url, headers: info.headerText || '' };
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
    if (this.isCloudType(source.type)) {
      // 云端同样列一次父目录，命中后再取一次直链（直链是签名的，能直接用）
      return this.cloudList(source, dir).then(function (items) {
        var map = {};
        for (var i = 0; i < items.length; i++) map[items[i].name.toLowerCase()] = items[i];
        for (var j = 0; j < variants.length; j++) {
          var hit = map[(stem + variants[j]).toLowerCase()];
          if (hit && !hit.isDir) {
            return self.cloudStream(source, hit.path).then(function (info) {
              return info.url || '';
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
  },

  // ==================== 搜索 ====================
  //
  // 各网盘的搜索结果都带不回真实目录路径，这里统一挂到一个虚拟目录
  // 「/搜索结果」下，同时把 id 写进映射表，后续播放 / 预览按 id 直取即可。

  searchSource(source, keyword) {
    var self = this;
    var kw = String(keyword || '').replace(/^\s+|\s+$/g, '');
    if (!kw) return Promise.reject(new Error('请输入搜索关键词'));
    if (!source) return Promise.reject(new Error('还没有数据源'));
    if (source.type === 'local') return this.searchLocal(source, kw);
    if (source.type === 'smb') return Promise.reject(new Error('SMB 共享暂不支持搜索'));
    if (source.type === 'webdav') return Promise.reject(new Error('WebDAV 暂不支持搜索'));
    if (source.type === 'quark') {
      return this.quarkApi(source, '/1/clouddrive/file/search?' + this.queryString({
        q: kw, _page: 1, _size: 100, _fetch_total: 1,
        _sort: 'file_type:asc,updated_at:desc'
      })).then(function (body) {
        var list = (body.data && body.data.list) || [];
        return self.normalizeSearch(source, list, function (f) {
          return {
            id: f.fid, name: f.file_name, isDir: !!f.dir,
            size: Number(f.size) || 0, mtime: Number(f.updated_at) || 0
          };
        });
      });
    }
    if (source.type === 'aliyun') {
      if (!source.driveId) return Promise.reject(new Error('缺少网盘 ID，请重新登录阿里云盘'));
      return this.aliyunApi(source, '/adrive/v3/file/search', {
        drive_id: source.driveId,
        query: 'name match "' + String(kw).replace(/"/g, '') + '"',
        limit: 100,
        order_by: 'name'
      }).then(function (body) {
        return self.normalizeSearch(source, body.items || [], function (f) {
          return {
            id: f.file_id, name: f.name, isDir: f.type === 'folder',
            size: Number(f.size) || 0, mtime: self.parseIso(f.updated_at)
          };
        });
      });
    }
    if (source.type === '115') {
      return this.d115Get(source, '/files/search', {
        cid: 0, search_value: kw, limit: 100, offset: 0,
        source: 'button', format: 'json'
      }).then(function (body) {
        return self.normalizeSearch(source, body.data || [], function (f) {
          var fid = f.fid ? String(f.fid) : '';
          return {
            id: fid || String(f.cid || ''),
            name: f.n,
            isDir: !fid,
            pick: fid ? String(f.pc || '') : '',
            size: Number(f.s) || 0, mtime: Number(f.t || 0) * 1000
          };
        });
      });
    }
    if (source.type === 'baidu') {
      return this.baiduToken(source).then(function (token) {
        return self.baiduGet(source, '/api/search', {
          clienttype: 0, app_id: 250528, web: 1, keyword: kw, dir: '/',
          t: 0, rec: 1, page: 1, num: 100, channel: 'chunlei', bdstoken: token
        });
      }).then(function (body) {
        return self.normalizeSearch(source, body.list || [], function (f) {
          return {
            id: String(f.fs_id || ''), name: f.server_filename,
            isDir: Number(f.isdir) === 1,
            size: Number(f.size) || 0, mtime: (Number(f.server_mtime) || 0) * 1000
          };
        }, true);
      });
    }
    // Jellyfin
    if (!source.token || !source.userId) return Promise.reject(new Error('Jellyfin 未登录'));
    return this.jellyfinGet(source, '/Users/' + source.userId + '/Items', {
      searchTerm: kw, Recursive: 'true', Limit: 100,
      IncludeItemTypes: 'Movie,Episode,Video,Series,Season',
      Fields: 'ProductionYear,IndexNumber,ParentIndexNumber',
      api_key: source.token
    }).then(function (body) {
      return self.normalizeSearch(source, body.Items || [], function (it) {
        var name = it.Name || '未命名';
        if (it.Type === 'Movie' && Number(it.ProductionYear) > 0) {
          name += ' (' + it.ProductionYear + ')';
        }
        return {
          id: it.Id, name: name,
          isDir: it.Type === 'Series' || it.Type === 'Season' || it.IsFolder === true,
          size: 0, mtime: 0
        };
      });
    });
  },

  normalizeSearch(source, list, mapper, keepPath) {
    var out = [];
    var used = {};
    var dir = '/搜索结果';
    for (var i = 0; i < list.length; i++) {
      var mapped = mapper(list[i]);
      if (!mapped || !mapped.name || !mapped.id) continue;
      var path;
      if (keepPath && list[i].path) {
        path = this.normPath(list[i].path);
      } else {
        path = this.joinPath(dir, mapped.name);
        if (used[path]) {
          var n = 2;
          while (used[path + ' (' + n + ')']) n++;
          path = path + ' (' + n + ')';
        }
        used[path] = true;
      }
      out.push({
        id: mapped.id,
        name: mapped.name,
        path: path,
        isDir: mapped.isDir,
        pick: mapped.pick || '',
        size: mapped.size,
        mtime: mapped.mtime
      });
    }
    this.cacheIds(source.id, out);
    return out;
  },

  searchLocal(source, keyword) {
    var self = this;
    var kw = keyword.toLowerCase();
    var root = this.normPath((source && source.root) || '/');
    var out = [];
    var walk = function (dir, depth) {
      if (depth > 4 || out.length >= 200) return;
      var list;
      try { list = wx.nx.storage.list(dir) || []; } catch (e) { return; }
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        if (!f || !f.name) continue;
        var full = self.normPath(f.path || self.joinPath(dir, f.name));
        if (String(f.name).toLowerCase().indexOf(kw) >= 0) {
          out.push({
            id: '',
            name: f.name,
            path: full,
            isDir: !!f.isDir,
            size: Number(f.size) || 0,
            mtime: Number(f.mtime) || 0
          });
        }
        if (f.isDir) walk(full, depth + 1);
      }
    };
    walk(root, 1);
    return Promise.resolve(out);
  },

  // ==================== 连播 ====================

  // 同目录里按当前排序找下一个视频，播完自动接上（剧集 / 番剧常用）
  nextVideo(source, path) {
    var self = this;
    var dir = this.parentPath(path);
    return this.listDir(source, dir).then(function (raw) {
      var items = self.decorate(raw);
      var videos = [];
      for (var i = 0; i < items.length; i++) {
        if (items[i].kind === 'video') videos.push(items[i]);
      }
      for (var j = 0; j < videos.length; j++) {
        if (videos[j].path === path) {
          return (j + 1 < videos.length) ? videos[j + 1] : null;
        }
      }
      return null;
    });
  },

  // ==================== 直播（IPTV） ====================

  liveSources() {
    var list = this.read('ac.live', []);
    return this.isArray(list) ? list : [];
  },

  addLiveSource(url) {
    var value = String(url || '').replace(/^\s+|\s+$/g, '');
    if (!value) return false;
    var list = this.liveSources();
    for (var i = 0; i < list.length; i++) {
      if (list[i] === value) return false;
    }
    list.push(value);
    this.write('ac.live', list);
    return true;
  },

  removeLiveSource(url) {
    var list = this.liveSources();
    var next = [];
    for (var i = 0; i < list.length; i++) {
      if (list[i] !== url) next.push(list[i]);
    }
    this.write('ac.live', next);
  },

  // 解析 m3u / m3u8 播放列表：EXTINF 里的 group-title 与台名，下一行是地址
  parseM3u(text) {
    var lines = String(text || '').replace(/\r\n/g, '\n').replace(/\r/g, '\n').split('\n');
    var out = [];
    var pending = null;
    for (var i = 0; i < lines.length; i++) {
      var line = lines[i].replace(/^\s+|\s+$/g, '');
      if (!line) continue;
      if (line.indexOf('#EXTINF') === 0) {
        var name = '';
        var comma = line.lastIndexOf(',');
        if (comma >= 0) name = line.slice(comma + 1).replace(/^\s+|\s+$/g, '');
        var group = '';
        var g = line.match(/group-title="([^"]*)"/);
        if (g) group = g[1];
        pending = { name: name || '未命名频道', group: group, url: '' };
        continue;
      }
      if (line.charAt(0) === '#') continue;
      if (pending) {
        pending.url = line;
        out.push(pending);
        pending = null;
      }
    }
    if (!out.length) {
      // 兼容纯地址列表：一行一个地址
      for (var j = 0; j < lines.length; j++) {
        var raw = lines[j].replace(/^\s+|\s+$/g, '');
        if (!raw || raw.charAt(0) === '#') continue;
        out.push({ name: '频道 ' + (out.length + 1), group: '', url: raw });
      }
    }
    return out;
  },

  // 拉取并解析播放列表
  loadLivePlaylist(url) {
    var self = this;
    var target = String(url || '');
    if (target.indexOf('http://') !== 0 && target.indexOf('https://') !== 0) {
      // SD 卡上的本地 m3u
      try {
        return Promise.resolve(this.parseM3u(this.utf8Decode(wx.nx.storage.readFile(target, 0, 2 * 1024 * 1024))));
      } catch (e) {
        return Promise.reject(new Error('读取播放列表失败'));
      }
    }
    return this.http({ url: target, method: 'GET', timeout: 20000 }).then(function (res) {
      if (res.statusCode >= 400) throw new Error('播放列表读取失败：HTTP ' + res.statusCode);
      var text = typeof res.data === 'string' ? res.data : self.utf8Decode(res.data);
      var channels = self.parseM3u(text);
      if (!channels.length) throw new Error('这个播放列表里没有频道');
      return channels;
    });
  },

  // ==================== 二维码编码 ====================
  //
  // byte 模式 / 纠错 L / 版本 1-10 的纯 JS 编码器（参考 qrcode-generator）。
  // 不用 canvas：容器里的画布坐标换算麻烦，拿一排排 view 拼图案反而更清晰，
  // 也方便页面直接用 wx:for 渲染。

  qrMatrix(text) {
    var RS_BLOCKS_L = [
      [1, 26, 19], [1, 44, 34], [1, 70, 55], [1, 100, 80], [1, 134, 108],
      [2, 86, 68], [2, 98, 78], [2, 121, 97], [2, 146, 116], [2, 86, 68, 2, 87, 69]
    ];
    var ALIGN_POS = [
      [], [6, 18], [6, 22], [6, 26], [6, 30], [6, 34],
      [6, 22, 38], [6, 24, 42], [6, 26, 46], [6, 28, 50]
    ];
    var G15 = 0x0537, G18 = 0x1f25, G15_MASK = 0x5412;

    var EXP = [], LOG = [];
    (function () {
      var x = 1;
      for (var i = 0; i < 255; i++) {
        EXP[i] = x;
        LOG[x] = i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11d;
      }
    })();
    function gexp(n) { return EXP[n % 255]; }
    function gmul(a, b) { return (a === 0 || b === 0) ? 0 : EXP[(LOG[a] + LOG[b]) % 255]; }

    function rsGenPoly(deg) {
      var poly = [1];
      for (var i = 0; i < deg; i++) {
        var factor = [1, gexp(i)];
        var next = [];
        for (var k = 0; k < poly.length + 1; k++) next[k] = 0;
        for (var a = 0; a < poly.length; a++) {
          for (var b = 0; b < 2; b++) next[a + b] ^= gmul(poly[a], factor[b]);
        }
        poly = next;
      }
      return poly;
    }

    function rsEncode(data, ecLen) {
      var gen = rsGenPoly(ecLen);
      var res = data.slice(0);
      for (var i = 0; i < ecLen; i++) res.push(0);
      for (var d = 0; d < data.length; d++) {
        var coef = res[d];
        if (coef !== 0) {
          for (var j = 1; j < gen.length; j++) res[d + j] ^= gmul(gen[j], coef);
        }
      }
      return res.slice(data.length);
    }

    function BitBuf() { this.buf = []; this.len = 0; }
    BitBuf.prototype.put = function (num, length) {
      for (var i = 0; i < length; i++) this.putBit(((num >>> (length - i - 1)) & 1) === 1);
    };
    BitBuf.prototype.putBit = function (bit) {
      if (this.len % 8 === 0) this.buf.push(0);
      if (bit) this.buf[Math.floor(this.len / 8)] |= (0x80 >>> (this.len % 8));
      this.len++;
    };

    function totalDataCount(version) {
      var rs = RS_BLOCKS_L[version - 1], total = 0;
      for (var i = 0; i < rs.length; i += 3) total += rs[i] * rs[i + 2];
      return total;
    }

    function makeData(version, text) {
      var totalData = totalDataCount(version);
      var buffer = new BitBuf();
      buffer.put(4, 4);
      buffer.put(text.length, version < 10 ? 8 : 16);
      for (var i = 0; i < text.length; i++) buffer.put(text.charCodeAt(i) & 0xff, 8);
      if (buffer.len + 4 <= totalData * 8) buffer.put(0, 4);
      while (buffer.len % 8 !== 0) buffer.putBit(false);
      while (buffer.buf.length < totalData) {
        buffer.put(0xec, 8);
        if (buffer.buf.length < totalData) buffer.put(0x11, 8);
      }
      var rs = RS_BLOCKS_L[version - 1];
      var dcdata = [], ecdata = [], offset = 0, maxDc = 0, maxEc = 0;
      for (i = 0; i < rs.length; i += 3) {
        for (var b = 0; b < rs[i]; b++) {
          var dcCount = rs[i + 2], ecCount = rs[i + 1] - rs[i + 2];
          var dc = buffer.buf.slice(offset, offset + dcCount);
          offset += dcCount;
          dcdata.push(dc);
          ecdata.push(rsEncode(dc, ecCount));
          if (dcCount > maxDc) maxDc = dcCount;
          if (ecCount > maxEc) maxEc = ecCount;
        }
      }
      var data = [];
      for (i = 0; i < maxDc; i++) {
        for (var r = 0; r < dcdata.length; r++) if (i < dcdata[r].length) data.push(dcdata[r][i]);
      }
      for (i = 0; i < maxEc; i++) {
        for (r = 0; r < ecdata.length; r++) if (i < ecdata[r].length) data.push(ecdata[r][i]);
      }
      return data;
    }

    function bchDigit(data) {
      var digit = 0, d = data >>> 0;
      while (d !== 0) { digit++; d >>>= 1; }
      return digit;
    }
    function bchTypeInfo(data) {
      var d = data << 10;
      while (bchDigit(d) - bchDigit(G15) >= 0) d ^= (G15 << (bchDigit(d) - bchDigit(G15)));
      return ((data << 10) | d) ^ G15_MASK;
    }
    function bchTypeNumber(data) {
      var d = data << 12;
      while (bchDigit(d) - bchDigit(G18) >= 0) d ^= (G18 << (bchDigit(d) - bchDigit(G18)));
      return (data << 12) | d;
    }

    function maskBit(mask, row, col) {
      switch (mask) {
        case 0: return (row + col) % 2 === 0;
        case 1: return row % 2 === 0;
        case 2: return col % 3 === 0;
        case 3: return (row + col) % 3 === 0;
        case 4: return (Math.floor(row / 2) + Math.floor(col / 3)) % 2 === 0;
        case 5: return (row * col) % 2 + (row * col) % 3 === 0;
        case 6: return ((row * col) % 2 + (row * col) % 3) % 2 === 0;
        default: return ((row + col) % 2 + (row * col) % 3) % 2 === 0;
      }
    }

    function buildMatrix(version, data, test, mask) {
      var n = version * 4 + 17;
      var modules = [];
      var r, c, i, j;
      for (r = 0; r < n; r++) {
        var rowArr = [];
        for (c = 0; c < n; c++) rowArr.push(null);
        modules.push(rowArr);
      }
      function probe(r0, c0) {
        for (var rr = -1; rr <= 7; rr++) {
          for (var cc = -1; cc <= 7; cc++) {
            if (r0 + rr < 0 || r0 + rr >= n || c0 + cc < 0 || c0 + cc >= n) continue;
            modules[r0 + rr][c0 + cc] =
              (0 <= rr && rr <= 6 && (cc === 0 || cc === 6)) ||
              (0 <= cc && cc <= 6 && (rr === 0 || rr === 6)) ||
              (2 <= rr && rr <= 4 && 2 <= cc && cc <= 4);
          }
        }
      }
      probe(0, 0);
      probe(n - 7, 0);
      probe(0, n - 7);
      var pos = ALIGN_POS[version - 1];
      for (i = 0; i < pos.length; i++) {
        for (j = 0; j < pos.length; j++) {
          var ar = pos[i], ac = pos[j];
          if (modules[ar][ac] !== null) continue;
          for (r = -2; r <= 2; r++) {
            for (c = -2; c <= 2; c++) {
              modules[ar + r][ac + c] = Math.max(Math.abs(r), Math.abs(c)) !== 1;
            }
          }
        }
      }
      for (r = 8; r < n - 8; r++) {
        if (modules[r][6] === null) modules[r][6] = r % 2 === 0;
      }
      for (c = 8; c < n - 8; c++) {
        if (modules[6][c] === null) modules[6][c] = c % 2 === 0;
      }
      var bits = bchTypeInfo((1 << 3) | mask);
      var mod;
      for (i = 0; i < 15; i++) {
        mod = !test && ((bits >> i) & 1) === 1;
        if (i < 6) modules[i][8] = mod;
        else if (i < 8) modules[i + 1][8] = mod;
        else modules[n - 15 + i][8] = mod;
      }
      for (i = 0; i < 15; i++) {
        mod = !test && ((bits >> i) & 1) === 1;
        if (i < 8) modules[8][n - i - 1] = mod;
        else if (i < 9) modules[8][15 - i - 1 + 1] = mod;
        else modules[8][15 - i - 1] = mod;
      }
      modules[n - 8][8] = !test;
      if (version >= 7) {
        bits = bchTypeNumber(version);
        for (i = 0; i < 18; i++) {
          mod = !test && ((bits >> i) & 1) === 1;
          modules[Math.floor(i / 3)][i % 3 + n - 11] = mod;
          modules[i % 3 + n - 11][Math.floor(i / 3)] = mod;
        }
      }
      var inc = -1, rr2 = n - 1, bitIndex = 7, byteIndex = 0;
      for (var col = n - 1; col > 0; col -= 2) {
        if (col === 6) col--;
        while (true) {
          for (c = 0; c < 2; c++) {
            if (modules[rr2][col - c] === null) {
              var dark = false;
              if (byteIndex < data.length) dark = ((data[byteIndex] >>> bitIndex) & 1) === 1;
              if (maskBit(mask, rr2, col - c)) dark = !dark;
              modules[rr2][col - c] = dark;
              bitIndex--;
              if (bitIndex === -1) { byteIndex++; bitIndex = 7; }
            }
          }
          rr2 += inc;
          if (rr2 < 0 || rr2 >= n) { rr2 -= inc; inc = -inc; break; }
        }
      }
      return modules;
    }

    function lostPoint(modules, n) {
      var lost = 0, row, col, sameCount, dark, c2;
      for (row = 0; row < n; row++) {
        sameCount = 0;
        dark = modules[row][0];
        for (col = 0; col < n; col++) {
          if (modules[row][col] === dark) {
            sameCount++;
            if (sameCount === 5) lost += 3;
            else if (sameCount > 5) lost++;
          } else {
            sameCount = 1;
            dark = modules[row][col];
          }
        }
      }
      for (col = 0; col < n; col++) {
        sameCount = 0;
        dark = modules[0][col];
        for (row = 0; row < n; row++) {
          if (modules[row][col] === dark) {
            sameCount++;
            if (sameCount === 5) lost += 3;
            else if (sameCount > 5) lost++;
          } else {
            sameCount = 1;
            dark = modules[row][col];
          }
        }
      }
      for (row = 0; row < n - 1; row++) {
        for (col = 0; col < n - 1; col++) {
          var count = 0;
          if (modules[row][col]) count++;
          if (modules[row + 1][col]) count++;
          if (modules[row][col + 1]) count++;
          if (modules[row + 1][col + 1]) count++;
          if (count === 0 || count === 4) lost += 3;
        }
      }
      for (row = 0; row < n; row++) {
        for (col = 0; col < n - 6; col++) {
          if (modules[row][col] && !modules[row][col + 1] && modules[row][col + 2] &&
              modules[row][col + 3] && modules[row][col + 4] && !modules[row][col + 5] &&
              modules[row][col + 6]) lost += 40;
        }
      }
      for (col = 0; col < n; col++) {
        for (row = 0; row < n - 6; row++) {
          if (modules[row][col] && !modules[row + 1][col] && modules[row + 2][col] &&
              modules[row + 3][col] && modules[row + 4][col] && !modules[row + 5][col] &&
              modules[row + 6][col]) lost += 40;
        }
      }
      var darkCount = 0;
      for (row = 0; row < n; row++) {
        for (c2 = 0; c2 < n; c2++) if (modules[row][c2]) darkCount++;
      }
      lost += Math.floor(Math.abs(100 * darkCount / n / n - 50) / 5) * 10;
      return lost;
    }

    var version = 0;
    for (var v = 1; v <= 10; v++) {
      var need = 4 + (v < 10 ? 8 : 16) + text.length * 8;
      if (need <= totalDataCount(v) * 8) { version = v; break; }
    }
    if (!version) throw new Error('内容过长，无法生成二维码');
    var data = makeData(version, text);
    var n = version * 4 + 17;
    var bestLost = -1, bestMask = 0;
    for (var mask = 0; mask < 8; mask++) {
      var lost = lostPoint(buildMatrix(version, data, true, mask), n);
      if (bestLost < 0 || lost < bestLost) { bestLost = lost; bestMask = mask; }
    }
    return { size: n, modules: buildMatrix(version, data, false, bestMask) };
  },

  // 把二维码矩阵压成「每行的黑色连续段」，WXML 侧只要两层 wx:for。
  qrRows(matrix, maxSize) {
    var mod = Math.max(2, Math.floor((maxSize || 420) / matrix.size));
    var rows = [];
    for (var r = 0; r < matrix.size; r++) {
      var runs = [];
      var pos = 0;
      var c = 0;
      while (c < matrix.size) {
        if (matrix.modules[r][c]) {
          var start = c;
          while (c < matrix.size && matrix.modules[r][c]) c++;
          runs.push({ g: (start - pos) * mod, w: (c - start) * mod });
          pos = c;
        } else {
          c++;
        }
      }
      rows.push(runs);
    }
    return { rows: rows, mod: mod, size: mod * matrix.size };
  },

  // ==================== 网盘驱动 ====================
  //
  // 夸克 / 阿里云盘 / 115 / 百度 / Jellyfin 共用一套接口：页面只调 listDir、
  // resolveStream、imageSource 与文件操作，不需要知道具体是哪家网盘。
  //
  // 路径模型：云端文件没有真实的目录路径，这里用「可读路径 + id 映射表」：
  //   · item.path 由父目录路径 + 文件名拼出来，用于面包屑、最近播放、收藏；
  //   · 真正的 file_id 存在 storage 的 ac.idmap.<sourceId> 里（path → id）；
  //   · 映射缺失时（清过缓存后又从「最近播放」进来）从根目录逐级列下来补齐。

  CLOUD_TYPES: ['quark', 'aliyun', '115', 'baidu', 'jellyfin'],

  isCloudType(type) {
    return this.CLOUD_TYPES.indexOf(String(type)) >= 0;
  },

  sourceTypeLabel(type) {
    var map = {
      webdav: 'WebDAV', smb: 'SMB', local: '本地',
      quark: '夸克', aliyun: '阿里云盘', '115': '115', baidu: '百度', jellyfin: 'Jellyfin'
    };
    return map[type] || '数据源';
  },

  // ---------- 顶部栏目切换（L / R 键） ----------

  // 与原版一致：最近 / 全部文件 / 收藏 / 传输 / 我的，收藏是最近页的一种模式
  TAB_ORDER: ['recent', 'files', 'fav', 'transfers', 'settings'],

  tabUrl(tab) {
    return tab === 'fav' ? '/pages/recent/recent'
      : (tab === 'recent' ? '/pages/recent/recent'
        : (tab === 'files' ? '/pages/files/files'
          : (tab === 'transfers' ? '/pages/transfers/transfers'
            : (tab === 'settings' ? '/pages/settings/settings' : ''))));
  },

  openTab(tab) {
    if (!tab) return false;
    if (tab === 'fav') this.write('ac.pendingMode', 'fav');
    else if (tab === 'recent') this.write('ac.pendingMode', 'recent');
    var url = this.tabUrl(tab);
    if (!url) return false;
    wx.switchTab({ url: url });
    return true;
  },

  switchTabBy(current, dir) {
    var order = this.TAB_ORDER;
    var index = order.indexOf(current);
    if (index < 0) index = 0;
    var next = (index + dir + order.length) % order.length;
    return this.openTab(order[next]);
  },

  // ---------- id 映射表 ----------

  idMap(sourceId) {
    var m = this.read('ac.idmap.' + sourceId, {});
    if (!m || typeof m !== 'object' || this.isArray(m)) return {};
    return m;
  },

  pickMap(sourceId) {
    var m = this.read('ac.pickmap.' + sourceId, {});
    if (!m || typeof m !== 'object' || this.isArray(m)) return {};
    return m;
  },

  cacheIds(sourceId, items) {
    var map = this.idMap(sourceId);
    var picks = this.pickMap(sourceId);
    var picked = false;
    for (var i = 0; i < (items || []).length; i++) {
      var it = items[i];
      if (!it || !it.path || !it.id) continue;
      map[it.path] = String(it.id);
      if (it.pick) { picks[it.path] = String(it.pick); picked = true; }
    }
    this.write('ac.idmap.' + sourceId, map);
    if (picked) this.write('ac.pickmap.' + sourceId, picks);
  },

  cloudId(sourceId, path) {
    var map = this.idMap(sourceId);
    return map[this.normPath(path)] || '';
  },

  cloudPick(sourceId, path) {
    var map = this.pickMap(sourceId);
    return map[this.normPath(path)] || '';
  },

  cloudRootId(type) {
    if (type === 'quark' || type === '115') return '0';
    if (type === 'aliyun') return 'root';
    if (type === 'baidu') return '/';
    return '';
  },

  // ---------- 通用小工具 ----------

  jsonOf(res, who) {
    var d = res && res.data;
    if (typeof d === 'string') {
      try { d = JSON.parse(d); } catch (e) { d = null; }
    }
    if (!d || typeof d !== 'object') {
      throw new Error((who || '接口') + '返回异常（HTTP ' + (res ? res.statusCode : 0) + '）');
    }
    return d;
  },

  formBody(params) {
    var parts = [];
    for (var k in params) {
      if (!Object.prototype.hasOwnProperty.call(params, k)) continue;
      var v = params[k];
      if (v === undefined || v === null) continue;
      parts.push(encodeURIComponent(k) + '=' + encodeURIComponent(String(v)));
    }
    return parts.join('&');
  },

  queryString(params) {
    return this.formBody(params);
  },

  parseIso(s) {
    var t = Date.parse(String(s || ''));
    return isNaN(t) ? 0 : t;
  },

  // base64 → 二进制字符串（每个字符就是一个字节）。
  // 阿里云盘的扫码结果 bizExt 是 GBK 编码，只按字节取 ASCII 字段最稳。
  b64Bytes(text) {
    var alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
    var src = String(text || '').replace(/-/g, '+').replace(/_/g, '/');
    var out = '';
    var buffer = 0, bits = 0;
    for (var i = 0; i < src.length; i++) {
      var c = src.charAt(i);
      if (c === '=') break;
      var idx = alphabet.indexOf(c);
      if (idx < 0) continue;
      buffer = (buffer << 6) | idx;
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        out += String.fromCharCode((buffer >> bits) & 0xFF);
      }
    }
    return out;
  },

  // ---------- 夸克 ----------

  quarkHeaders(source, extra) {
    var h = {
      'cookie': source.cookie || '',
      'user-agent': this.globalData.ua,
      'referer': 'https://pan.quark.cn/',
      'accept': 'application/json, text/plain, */*'
    };
    for (var k in extra || {}) {
      if (Object.prototype.hasOwnProperty.call(extra, k)) h[k] = extra[k];
    }
    return h;
  },

  quarkApi(source, path, opts) {
    var self = this;
    var o = opts || {};
    var sep = path.indexOf('?') >= 0 ? '&' : '?';
    return this.http({
      url: 'https://drive.quark.cn' + path + sep + 'pr=ucpro&fr=pc',
      method: o.method || 'GET',
      data: o.data,
      header: this.quarkHeaders(source, o.header),
      timeout: o.timeout || 25000
    }).then(function (res) {
      if (res.statusCode === 401 || res.statusCode === 403) {
        throw new Error('夸克登录已失效，请重新扫码登录');
      }
      var body = self.jsonOf(res, '夸克');
      var code = Number(body.code);
      if ((code && code !== 0) || Number(body.status) >= 400) {
        throw new Error(body.message || ('夸克接口错误 ' + (body.code || body.status)));
      }
      return body;
    });
  },

  // 夸克目录：fid 为 0 表示根目录
  quarkList(source, dir, dirId) {
    var self = this;
    return this.quarkApi(source, '/1/clouddrive/file/sort', {
      data: {
        pdir_fid: dirId || '0',
        _page: 1,
        _size: 200,
        _fetch_total: 1,
        _fetch_sub_dirs: 0,
        _sort: 'file_type:asc,file_name:asc'
      }
    }).then(function (body) {
      var list = (body.data && body.data.list) || [];
      var out = [];
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        var name = f.file_name || '';
        if (!name) continue;
        out.push({
          id: f.fid || '',
          name: name,
          path: self.joinPath(dir, name),
          isDir: !!f.dir,
          size: f.dir ? 0 : (Number(f.size) || 0),
          mtime: Number(f.updated_at || f.l_updated_at || 0)
        });
      }
      return out;
    });
  },

  quarkLink(source, fid) {
    var self = this;
    return this.quarkApi(source, '/1/clouddrive/file/download', {
      method: 'POST',
      data: { fids: [fid] }
    }).then(function (body) {
      var arr = (body.data && body.data.list) || (body.data || []);
      var first = null;
      if (self.isArray(arr)) first = arr[0];
      else if (arr && typeof arr === 'object') first = arr;
      var url = first && (first.download_url || first.preview_url);
      if (!url) throw new Error('夸克未返回可播放地址');
      return url;
    });
  },

  quarkStream(source, path, fid) {
    var self = this;
    return this.quarkLink(source, fid).then(function (url) {
      var headers = {
        'cookie': source.cookie || '',
        'user-agent': self.globalData.streamUa,
        'referer': 'https://pan.quark.cn/'
      };
      return {
        url: url,
        headers: headers,
        headerText: 'Cookie: ' + (source.cookie || '') +
          ',User-Agent: ' + self.globalData.streamUa +
          ',Referer: https://pan.quark.cn/'
      };
    });
  },

  // ---------- 阿里云盘 ----------

  aliyunToken(source) {
    var self = this;
    var now = Date.now();
    if (source.accessToken && Number(source.expiresAt || 0) > now + 60000) {
      return Promise.resolve(source.accessToken);
    }
    if (!source.refreshToken) return Promise.reject(new Error('阿里云盘未登录，请重新扫码'));
    return this.http({
      url: 'https://auth.aliyundrive.com/v2/account/token',
      method: 'POST',
      data: { grant_type: 'refresh_token', refresh_token: source.refreshToken },
      header: {
        'content-type': 'application/json',
        'referer': 'https://www.aliyundrive.com/'
      },
      timeout: 25000
    }).then(function (res) {
      var body = self.jsonOf(res, '阿里云盘');
      if (!body.access_token) {
        throw new Error(body.message || '阿里云盘登录已失效，请重新扫码');
      }
      source.accessToken = body.access_token;
      source.refreshToken = body.refresh_token || source.refreshToken;
      source.driveId = body.default_drive_id || source.driveId || '';
      source.expiresAt = Date.now() + (Number(body.expires_in) || 7200) * 1000;
      self.upsertSource(source);
      return body.access_token;
    });
  },

  aliyunApi(source, path, body) {
    var self = this;
    return this.aliyunToken(source).then(function (token) {
      return self.http({
        url: 'https://api.aliyundrive.com' + path,
        method: 'POST',
        data: body || {},
        header: {
          'authorization': 'Bearer ' + token,
          'content-type': 'application/json',
          'referer': 'https://www.aliyundrive.com/',
          'x-canary': 'client=web,app=adrive,version=v4.10.0'
        },
        timeout: 25000
      });
    }).then(function (res) {
      var data = self.jsonOf(res, '阿里云盘');
      if (res.statusCode >= 400 || (data.code && data.code !== 0)) {
        throw new Error(data.message || ('阿里云盘接口错误 ' + (data.code || res.statusCode)));
      }
      return data;
    });
  },

  aliyunList(source, dir, dirId) {
    var self = this;
    if (!source.driveId) return Promise.reject(new Error('缺少网盘 ID，请重新登录阿里云盘'));
    return this.aliyunApi(source, '/adrive/v3/file/list', {
      drive_id: source.driveId,
      parent_file_id: dirId || 'root',
      limit: 200,
      order_by: 'name',
      order_direction: 'ASC',
      fields: '*',
      url_expire_sec: 14400,
      image_thumbnail_process: 'image/resize,w_400/format,jpg',
      video_thumbnail_process: 'video/snapshot,t_1000,f_jpg,w_400'
    }).then(function (body) {
      var list = body.items || [];
      var out = [];
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        var name = f.name || '';
        if (!name) continue;
        out.push({
          id: f.file_id || '',
          name: name,
          path: self.joinPath(dir, name),
          isDir: f.type === 'folder',
          size: f.type === 'folder' ? 0 : (Number(f.size) || 0),
          mtime: self.parseIso(f.updated_at || f.created_at)
        });
      }
      return out;
    });
  },

  aliyunStream(source, path, fileId) {
    var self = this;
    if (!source.driveId) return Promise.reject(new Error('缺少网盘 ID，请重新登录阿里云盘'));
    return this.aliyunApi(source, '/v2/file/get_download_url', {
      drive_id: source.driveId,
      file_id: fileId,
      expire_sec: 14400
    }).then(function (body) {
      var url = body.url || '';
      if (!url) throw new Error('阿里云盘未返回下载地址');
      return {
        url: url,
        headers: { 'referer': 'https://www.aliyundrive.com/' },
        headerText: 'Referer: https://www.aliyundrive.com/,User-Agent: ' + self.globalData.ua
      };
    });
  },

  // ---------- 115 ----------

  d115Headers(source, extra) {
    var h = {
      'cookie': source.cookie || '',
      'user-agent': this.globalData.ua,
      'referer': 'https://115.com/'
    };
    for (var k in extra || {}) {
      if (Object.prototype.hasOwnProperty.call(extra, k)) h[k] = extra[k];
    }
    return h;
  },

  d115Get(source, path, params) {
    var self = this;
    var qs = this.formBody(params || {});
    var url = 'https://webapi.115.com' + path + (qs ? '?' + qs : '');
    return this.http({ url: url, method: 'GET', header: this.d115Headers(source), timeout: 25000 })
      .then(function (res) {
        if (res.statusCode === 401 || res.statusCode === 403) {
          throw new Error('115 登录已失效，请重新扫码');
        }
        var body = self.jsonOf(res, '115');
        if (body.state === false) throw new Error(body.error || '115 接口返回失败');
        return body;
      });
  },

  d115Post(source, path, params) {
    var self = this;
    var url = 'https://webapi.115.com' + path + '?aid=1';
    return this.http({
      url: url,
      method: 'POST',
      data: this.formBody(params || {}),
      header: this.d115Headers(source, { 'content-type': 'application/x-www-form-urlencoded' }),
      timeout: 25000
    }).then(function (res) {
      var body = self.jsonOf(res, '115');
      if (body.state === false) throw new Error(body.error || '115 接口返回失败');
      return body;
    });
  },

  d115List(source, dir, dirId) {
    var self = this;
    return this.d115Get(source, '/files', {
      aid: 1,
      cid: dirId || '0',
      offset: 0,
      limit: 300,
      show_dir: 1,
      snap: 0,
      natsort: 0,
      record_open_time: 1,
      format: 'json',
      fc_mix: 0,
      o: 'user_ptime',
      asc: 0
    }).then(function (body) {
      var list = body.data || [];
      var out = [];
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        var name = f.n || '';
        if (!name) continue;
        var fid = f.fid ? String(f.fid) : '';
        var isDir = !fid;
        var id = isDir ? String(f.cid || '') : fid;
        if (!id) continue;
        out.push({
          id: id,
          name: name,
          path: self.joinPath(dir, name),
          isDir: isDir,
          pick: isDir ? '' : String(f.pc || ''),
          size: isDir ? 0 : (Number(f.s) || 0),
          mtime: Number(f.t || 0) * 1000
        });
      }
      return out;
    });
  },

  d115Stream(source, path, fileId) {
    var self = this;
    var pick = this.cloudPick(source.id, path);
    var start = pick ? Promise.resolve(pick) : this.d115Get(source, '/files/get_info', { file_id: fileId })
      .then(function (body) {
        var data = body.data || {};
        var pc = '';
        if (self.isArray(data) && data.length) pc = String(data[0].pc || '');
        else if (data && typeof data === 'object') pc = String(data.pc || '');
        if (!pc) throw new Error('115 未返回提取码');
        return pc;
      });
    return start.then(function (pickcode) {
      return self.d115Get(source, '/files/download', { pickcode: pickcode });
    }).then(function (body) {
      var data = body.data || {};
      var url = typeof data === 'string' ? data : (data.file_url || data.url || '');
      if (!url) throw new Error('115 未返回下载地址');
      return {
        url: url,
        headers: {
          'cookie': source.cookie || '',
          'user-agent': self.globalData.ua,
          'referer': 'https://115.com/'
        },
        headerText: 'Cookie: ' + (source.cookie || '') +
          ',User-Agent: ' + self.globalData.ua + ',Referer: https://115.com/'
      };
    });
  },

  // ---------- 百度 ----------

  baiduHeaders(source) {
    return {
      'cookie': source.cookie || '',
      'user-agent': source.panUa || this.globalData.baiduUa,
      'referer': 'https://pan.baidu.com/'
    };
  },

  baiduGet(source, path, params) {
    var self = this;
    var qs = this.formBody(params || {});
    var url = 'https://pan.baidu.com' + path + (qs ? '?' + qs : '');
    return this.http({ url: url, method: 'GET', header: this.baiduHeaders(source), timeout: 25000 })
      .then(function (res) {
        var body = self.jsonOf(res, '百度网盘');
        if (body.errno !== undefined && Number(body.errno) !== 0) {
          throw new Error(body.errmsg || body.show_msg || ('百度网盘接口错误 ' + body.errno));
        }
        return body;
      });
  },

  baiduToken(source) {
    var self = this;
    if (source.bdstoken) return Promise.resolve(source.bdstoken);
    return this.baiduGet(source, '/api/gettemplatevariable', {
      fields: '["bdstoken"]',
      clienttype: 0,
      app_id: 250528,
      web: 1
    }).then(function (body) {
      var token = (body.result && body.result.bdstoken) || '';
      if (!token) throw new Error('百度网盘登录已失效，请重新扫码');
      source.bdstoken = token;
      self.upsertSource(source);
      return token;
    });
  },

  baiduList(source, dir, dirId) {
    var self = this;
    var target = dirId || '/';
    return this.baiduToken(source).then(function (token) {
      return self.baiduGet(source, '/api/list', {
        dir: target,
        order: 'name',
        desc: 0,
        showempty: 0,
        web: 1,
        page: 1,
        num: 500,
        channel: 'chunlei',
        app_id: 250528,
        clienttype: 0,
        bdstoken: token
      });
    }).then(function (body) {
      var list = body.list || [];
      var out = [];
      for (var i = 0; i < list.length; i++) {
        var f = list[i];
        var name = f.server_filename || '';
        var full = f.path || '';
        if (!name || !full) continue;
        out.push({
          id: String(f.fs_id || ''),
          name: name,
          path: self.joinPath(dir, name),
          isDir: Number(f.isdir) === 1,
          size: Number(f.size) || 0,
          mtime: (Number(f.server_mtime) || 0) * 1000
        });
      }
      return out;
    });
  },

  baiduStream(source, path, fsId) {
    var self = this;
    return this.baiduGet(source, '/api/filemetas', {
      fsids: '[' + fsId + ']',
      dlink: 1,
      web: 5,
      app_id: 250528,
      channel: 'chunlei',
      clienttype: 0
    }).then(function (body) {
      var info = (body.info && body.info[0]) || {};
      var url = info.dlink || '';
      if (!url) throw new Error('百度网盘未返回播放地址（可能是会员限制）');
      return {
        url: url,
        headers: {
          'user-agent': source.panUa || self.globalData.baiduUa,
          'referer': 'https://pan.baidu.com/'
        },
        headerText: 'User-Agent: ' + (source.panUa || self.globalData.baiduUa) +
          ',Referer: https://pan.baidu.com/'
      };
    });
  },

  // ---------- Jellyfin ----------

  jellyfinHeaders(source) {
    return {
      'content-type': 'application/json',
      'X-Emby-Authorization': 'MediaBrowser Client="AnyCloud", Device="Switch", ' +
        'DeviceId="anycloud-miniapp", Version="1.0.0"'
    };
  },

  jellyfinGet(source, path, params) {
    var self = this;
    var qs = this.formBody(params || {});
    var url = String(source.url || '').replace(/\/+$/, '') + path + (qs ? '?' + qs : '');
    return this.http({ url: url, method: 'GET', header: this.jellyfinHeaders(source), timeout: 25000 })
      .then(function (res) {
        if (res.statusCode === 401) throw new Error('Jellyfin 登录已失效，请重新登录');
        if (res.statusCode >= 400) throw new Error('Jellyfin 返回 HTTP ' + res.statusCode);
        return self.jsonOf(res, 'Jellyfin');
      });
  },

  jellyfinLogin(url, user, pass) {
    var self = this;
    var base = String(url || '').trim().replace(/\/+$/, '');
    if (base.indexOf('http://') !== 0 && base.indexOf('https://') !== 0) {
      base = 'http://' + base;
    }
    return this.http({
      url: base + '/Users/AuthenticateByName',
      method: 'POST',
      data: { Username: user, Pw: pass },
      header: this.jellyfinHeaders({}),
      timeout: 25000
    }).then(function (res) {
      if (res.statusCode === 401) throw new Error('账号或密码不正确');
      var body = self.jsonOf(res, 'Jellyfin');
      if (!body.AccessToken) throw new Error('Jellyfin 未返回访问令牌');
      return {
        url: base,
        token: body.AccessToken,
        userId: (body.User && body.User.Id) || '',
        userName: (body.User && body.User.Name) || user
      };
    });
  },

  jellyfinList(source, dir, dirId) {
    var self = this;
    if (!source.token || !source.userId) {
      return Promise.reject(new Error('Jellyfin 未登录，请重新登录'));
    }
    if (!dirId) {
      // 根目录 = 各个媒体库视图
      return this.jellyfinGet(source, '/Users/' + source.userId + '/Views', {
        api_key: source.token
      }).then(function (body) {
        return self.jellyfinItems(body, dir, true);
      });
    }
    return this.jellyfinGet(source, '/Users/' + source.userId + '/Items', {
      ParentId: dirId,
      StartIndex: 0,
      Limit: 300,
      SortBy: 'SortName',
      SortOrder: 'Ascending',
      Fields: 'ImageTags,ProductionYear,IndexNumber,ParentIndexNumber,SeriesName',
      api_key: source.token
    }).then(function (body) {
      return self.jellyfinItems(body, dir, false);
    });
  },

  jellyfinItems(body, dir, root) {
    var list = body.Items || [];
    var out = [];
    for (var i = 0; i < list.length; i++) {
      var it = list[i];
      if (!it || !it.Id) continue;
      var type = it.Type || '';
      var isDir = root || type === 'CollectionFolder' || type === 'Folder' ||
        type === 'Series' || type === 'Season' || type === 'BoxSet' ||
        it.IsFolder === true;
      var name = it.Name || '未命名';
      if (!isDir) {
        if (type === 'Episode') {
          var idx = Number(it.IndexNumber) || 0;
          var season = Number(it.ParentIndexNumber) || 0;
          name = 'S' + (season < 10 ? '0' : '') + season + 'E' +
            (idx < 10 ? '0' : '') + idx + ' · ' + name;
        } else if (type === 'Movie' && Number(it.ProductionYear) > 0) {
          name += ' (' + it.ProductionYear + ')';
        } else if (type !== 'Movie' && type !== 'Video' && type !== 'Episode' &&
          type !== 'MusicVideo' && type.indexOf('Audio') !== 0) {
          continue;
        }
      }
      out.push({
        id: it.Id,
        name: name,
        path: this.joinPath(dir, name),
        isDir: isDir,
        size: 0,
        mtime: 0
      });
    }
    return out;
  },

  jellyfinStream(source, path, itemId) {
    var base = String(source.url || '').replace(/\/+$/, '');
    return Promise.resolve({
      url: base + '/Videos/' + itemId + '/stream?static=true&api_key=' + source.token,
      headers: {},
      headerText: ''
    });
  },

  // ---------- 统一目录读取 ----------

  cloudListRaw(source, dir, dirId) {
    var type = source.type;
    if (type === 'quark') return this.quarkList(source, dir, dirId);
    if (type === 'aliyun') return this.aliyunList(source, dir, dirId);
    if (type === '115') return this.d115List(source, dir, dirId);
    if (type === 'baidu') return this.baiduList(source, dir, dirId);
    if (type === 'jellyfin') return this.jellyfinList(source, dir, dirId);
    return Promise.reject(new Error('未知的网盘类型：' + type));
  },

  // 把可读路径换成网盘内部的目录 id，必要时逐级补齐映射
  cloudDirId(source, dirPath) {
    var self = this;
    var dir = this.normPath(dirPath || '/');
    if (dir === '/') return Promise.resolve(this.cloudRootId(source.type));
    var cached = this.cloudId(source.id, dir);
    if (cached) return Promise.resolve(cached);
    var parent = this.parentPath(dir);
    var name = this.baseName(dir);
    return this.cloudDirId(source, parent).then(function (pid) {
      return self.cloudListRaw(source, parent, pid).then(function (items) {
        self.cacheIds(source.id, items);
        for (var i = 0; i < items.length; i++) {
          if (items[i].name === name) return items[i].id;
        }
        throw new Error('目录不存在或已被移动：' + name);
      });
    });
  },

  cloudList(source, dirPath) {
    var self = this;
    var dir = this.normPath(dirPath || '/');
    return this.cloudDirId(source, dir).then(function (id) {
      return self.cloudListRaw(source, dir, id).then(function (items) {
        self.cacheIds(source.id, items);
        return items;
      });
    });
  },

  // 按路径找到网盘内部 file id（最近播放 / 收藏可能只存了路径）
  cloudFileId(source, path) {
    var self = this;
    var target = this.normPath(path);
    var cached = this.cloudId(source.id, target);
    if (cached) return Promise.resolve(cached);
    var parent = this.parentPath(target);
    var name = this.baseName(target);
    return this.cloudList(source, parent).then(function (items) {
      for (var i = 0; i < items.length; i++) {
        if (items[i].name === name) return items[i].id;
      }
      throw new Error('文件已不存在：' + name);
    });
  },

  cloudStream(source, path) {
    var self = this;
    return this.cloudFileId(source, path).then(function (id) {
      var type = source.type;
      if (type === 'quark') return self.quarkStream(source, path, id);
      if (type === 'aliyun') return self.aliyunStream(source, path, id);
      if (type === '115') return self.d115Stream(source, path, id);
      if (type === 'baidu') return self.baiduStream(source, path, id);
      if (type === 'jellyfin') return self.jellyfinStream(source, path, id);
      throw new Error('未知的网盘类型：' + type);
    });
  },

  // ---------- 云端文件操作 ----------

  cloudMkdir(source, dirPath, name) {
    var self = this;
    var type = source.type;
    if (type === 'quark') {
      return this.cloudDirId(source, dirPath).then(function (pid) {
        return self.quarkApi(source, '/1/clouddrive/folder', {
          method: 'POST',
          data: { pdir_fid: pid, file_name: name }
        });
      }).then(function () { return true; });
    }
    if (type === 'aliyun') {
      return this.cloudDirId(source, dirPath).then(function (pid) {
        return self.aliyunApi(source, '/adrive/v2/file/create', {
          drive_id: source.driveId,
          parent_file_id: pid,
          name: name,
          type: 'folder',
          check_name_mode: 'auto_rename'
        });
      }).then(function () { return true; });
    }
    if (type === '115') {
      return this.cloudDirId(source, dirPath).then(function (pid) {
        return self.d115Post(source, '/files/add', { pid: pid, cname: name });
      }).then(function () { return true; });
    }
    throw new Error('该网盘暂不支持新建文件夹');
  },

  cloudRename(source, path, newName) {
    var self = this;
    var type = source.type;
    return this.cloudFileId(source, path).then(function (id) {
      if (type === 'quark') {
        return self.quarkApi(source, '/1/clouddrive/file/rename', {
          method: 'POST',
          data: { fid: id, file_name: newName }
        });
      }
      if (type === 'aliyun') {
        return self.aliyunApi(source, '/adrive/v2/file/update', {
          drive_id: source.driveId,
          file_id: id,
          name: newName,
          check_name_mode: 'auto_rename'
        });
      }
      if (type === '115') {
        var params = { files_ids: id };
        params['files_new_name[' + id + ']'] = newName;
        return self.d115Post(source, '/files/batch_rename', params);
      }
      throw new Error('该网盘暂不支持重命名');
    }).then(function () { return true; });
  },

  cloudRemove(source, path) {
    var self = this;
    var type = source.type;
    return this.cloudFileId(source, path).then(function (id) {
      if (type === 'quark') {
        return self.quarkApi(source, '/1/clouddrive/file/delete', {
          method: 'POST',
          data: { fids: [id], action_type: 2 }
        });
      }
      if (type === 'aliyun') {
        return self.aliyunApi(source, '/v2/recyclebin/trash', {
          drive_id: source.driveId,
          file_id: id
        });
      }
      if (type === '115') {
        var params = {};
        params['fid[0]'] = id;
        return self.d115Post(source, '/rb/delete', params);
      }
      throw new Error('该网盘暂不支持删除');
    }).then(function () { return true; });
  },

  // ==================== 扫码登录流程 ====================

  // ---------- 夸克 ----------

  quarkQr() {
    var self = this;
    return this.http({
      url: 'https://uop.quark.cn/cas/ajax/getTokenForQrcodeLogin?client_id=532&v=1.2&request_id=' + this.uuid4(),
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://pan.quark.cn/' },
      timeout: 20000
    }).then(function (res) {
      var body = self.jsonOf(res, '夸克');
      var token = body.data && body.data.members && body.data.members.token;
      if (!token) throw new Error(body.message || '获取夸克登录二维码失败');
      return {
        token: token,
        content: 'https://su.quark.cn/4_eMHBJ?token=' + token +
          '&client_id=532&ssb=weblogin&uc_biz_str=' +
          'S%3Acustom%7COPT%3ASAREA%400%7COPT%3AIMMERSIVE%401%7COPT%3ABACK_BTN_STYLE%400'
      };
    });
  },

  quarkQrPoll(token) {
    var self = this;
    return this.http({
      url: 'https://uop.quark.cn/cas/ajax/getServiceTicketByQrcodeToken?client_id=532&v=1.2' +
        '&token=' + encodeURIComponent(token) + '&request_id=' + this.uuid4(),
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://pan.quark.cn/' },
      timeout: 20000
    }).then(function (res) {
      var body = self.jsonOf(res, '夸克');
      var status = Number(body.status);
      if (status === 50004002) return { state: 'expired' };
      if (status !== 2000000) return { state: 'waiting' };
      var ticket = body.data && body.data.members && body.data.members.service_ticket;
      if (!ticket) return { state: 'waiting' };
      return { state: 'ok', ticket: ticket };
    });
  },

  quarkQrLogin(ticket) {
    var self = this;
    return this.http({
      url: 'https://pan.quark.cn/account/info?st=' + encodeURIComponent(ticket) +
        '&lw=scan&fr=pc&platform=pc',
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://pan.quark.cn/' },
      timeout: 20000
    }).then(function (res) {
      var cookie = self.cookieString(res.cookies || {});
      if (!cookie) throw new Error('夸克未返回登录凭证');
      return self.http({
        url: 'https://drive.quark.cn/1/clouddrive/config?pr=ucpro&fr=pc',
        method: 'GET',
        header: {
          'cookie': cookie,
          'user-agent': self.globalData.ua,
          'referer': 'https://pan.quark.cn/'
        },
        timeout: 20000
      }).then(function (res2) {
        var extra = self.cookieString(res2.cookies || {});
        return extra ? self.mergeCookies(cookie, extra) : cookie;
      }, function () { return cookie; });
    });
  },

  // ---------- 阿里云盘 ----------

  aliyunQr() {
    var self = this;
    var fields = {
      appName: 'aliyun_drive', fromSite: '52', appEntrance: 'web',
      isMobile: 'false', lang: 'zh_CN', returnUrl: '', bizParams: '', '_bx-v': '2.5.3'
    };
    return this.http({
      url: 'https://passport.aliyundrive.com/newlogin/qrcode/generate.do?' + this.queryString(fields),
      method: 'POST',
      data: this.queryString(fields),
      header: {
        'content-type': 'application/x-www-form-urlencoded',
        'user-agent': this.globalData.ua,
        'referer': 'https://www.aliyundrive.com/',
        'origin': 'https://www.aliyundrive.com'
      },
      timeout: 25000
    }).then(function (res) {
      var body = self.jsonOf(res, '阿里云盘');
      var data = (body.content && body.content.data) || {};
      var t = data.t === undefined || data.t === null ? '' : String(data.t);
      var ck = data.ck || '';
      var url = data.qrCodeUrl || data.codeContent || '';
      if (!t || !ck || !url) {
        throw new Error((body.content && body.content.message) || '获取阿里云盘二维码失败');
      }
      return { token: t + '|' + ck, content: url };
    });
  },

  aliyunQrPoll(token) {
    var self = this;
    var bar = String(token || '').indexOf('|');
    if (bar < 0) return Promise.resolve({ state: 'expired' });
    var t = token.slice(0, bar);
    var ck = token.slice(bar + 1);
    var fields = {
      t: t, ck: ck, appName: 'aliyun_drive', fromSite: '52', appEntrance: 'web',
      isMobile: 'false', lang: 'zh_CN', returnUrl: '', bizParams: '', '_bx-v': '2.5.3'
    };
    return this.http({
      url: 'https://passport.aliyundrive.com/newlogin/qrcode/query.do?' + this.queryString(fields),
      method: 'POST',
      data: this.queryString(fields),
      header: {
        'content-type': 'application/x-www-form-urlencoded',
        'user-agent': this.globalData.ua,
        'referer': 'https://www.aliyundrive.com/',
        'origin': 'https://www.aliyundrive.com'
      },
      timeout: 25000
    }).then(function (res) {
      var body = self.jsonOf(res, '阿里云盘');
      var data = (body.content && body.content.data) || {};
      var state = data.qrCodeStatus || 'NEW';
      if (state === 'SCANED') return { state: 'scanned' };
      if (state === 'EXPIRED') return { state: 'expired' };
      if (state === 'CONFIRMED') {
        // bizExt 是 GBK 的 base64，只能按字节取 ASCII 字段
        var raw = self.b64Bytes(data.bizExt || '');
        var access = (raw.match(/"access_?[Tt]oken"\s*:\s*"([^"]+)"/) || [])[1] || '';
        var refresh = (raw.match(/"refresh_?[Tt]oken"\s*:\s*"([^"]+)"/) || [])[1] || '';
        var drive = (raw.match(/"default_?[Dd]rive_?[Ii]d"\s*:\s*"([^"]+)"/) || [])[1] || '';
        var nick = (raw.match(/"nick_?[Nn]ame"\s*:\s*"([^"]+)"/) || [])[1] || '';
        if (!access || !refresh) return { state: 'waiting' };
        return {
          state: 'ok',
          accessToken: access,
          refreshToken: refresh,
          driveId: drive,
          nickname: nick
        };
      }
      return { state: 'waiting' };
    });
  },

  // ---------- 115 ----------

  d115Qr() {
    var self = this;
    return this.http({
      url: 'https://qrcodeapi.115.com/api/1.0/web/1.0/token',
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://115.com/' },
      timeout: 20000
    }).then(function (res) {
      var body = self.jsonOf(res, '115');
      var data = body.data || {};
      var uid = String(data.uid || '');
      var time = String(data.time || '');
      var sign = String(data.sign || '');
      var content = data.qrcode || ('https://115.com/scan/dg-' + uid);
      if (!uid || !sign) throw new Error('获取 115 登录二维码失败');
      return { token: uid + '|' + time + '|' + sign, content: content };
    });
  },

  d115QrPoll(token) {
    var self = this;
    var parts = String(token || '').split('|');
    if (parts.length !== 3) return Promise.resolve({ state: 'expired' });
    var uid = parts[0];
    return this.http({
      url: 'https://qrcodeapi.115.com/get/status/?' + this.queryString({
        uid: parts[0], time: parts[1], sign: parts[2]
      }),
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://115.com/' },
      timeout: 20000
    }).then(function (res) {
      var body = self.jsonOf(res, '115');
      var status = Number((body.data && body.data.status) || 0);
      if (status === 1) return { state: 'scanned' };
      if (status === -1 || status === -2) return { state: 'expired' };
      if (status !== 2) return { state: 'waiting' };
      // 已确认：换 Cookie
      return self.http({
        url: 'https://passportapi.115.com/app/1.0/web/1.0/login/qrcode',
        method: 'POST',
        data: self.formBody({ account: uid, app: 'web' }),
        header: {
          'content-type': 'application/x-www-form-urlencoded',
          'user-agent': self.globalData.ua,
          'referer': 'https://115.com/'
        },
        timeout: 20000
      }).then(function (res2) {
        var login = self.jsonOf(res2, '115');
        var data = (login.data && login.data.cookie) || login.data || {};
        var cookie = typeof data === 'string' ? data : self.cookieString(data);
        if (!cookie) return { state: 'expired' };
        return { state: 'ok', cookie: cookie };
      });
    });
  },

  // ---------- 百度 ----------

  baiduQr() {
    var self = this;
    return this.http({
      url: 'https://passport.baidu.com/v2/api/getqrcode?' + this.queryString({
        lp: 'pc', qrloginfrom: 'pc', tpl: 'netdisk'
      }),
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://pan.baidu.com/' },
      timeout: 20000
    }).then(function (res) {
      var body = self.jsonOf(res, '百度网盘');
      if (Number(body.errno) !== 0) throw new Error('获取百度登录二维码失败');
      var image = String(body.imgurl || '');
      if (image.indexOf('http') !== 0) image = 'https://' + image.replace(/^\/+/, '');
      if (!image || !body.sign) throw new Error('获取百度登录二维码失败');
      return { token: String(body.sign), image: image };
    });
  },

  baiduQrPoll(sign) {
    var self = this;
    if (!sign) return Promise.resolve({ state: 'expired' });
    return this.http({
      url: 'https://passport.baidu.com/channel/unicast?' + this.queryString({
        channel_id: sign, callback: '', tpl: 'netdisk', _: Date.now()
      }),
      method: 'GET',
      header: { 'user-agent': this.globalData.ua, 'referer': 'https://pan.baidu.com/' },
      timeout: 20000
    }).then(function (res) {
      var text = String(res.data || '');
      // 接口可能返回 JSONP：callback({...})
      var start = text.indexOf('{');
      var end = text.lastIndexOf('}');
      if (start < 0 || end <= start) return { state: 'waiting' };
      var body = null;
      try { body = JSON.parse(text.slice(start, end + 1)); } catch (e) { return { state: 'waiting' }; }
      if (Number(body.errno) !== 0) return { state: 'waiting' };
      var channel = null;
      try { channel = JSON.parse(body.channel_v || '{}'); } catch (e) { channel = null; }
      if (!channel) return { state: 'waiting' };
      if (!channel.v) {
        if (Number(channel.status) === 1) return { state: 'scanned' };
        if (Number(channel.status) === 2) return { state: 'expired' };
        return { state: 'waiting' };
      }
      // 扫到 BDUSS 临时值：换正式 Cookie
      return self.http({
        url: 'https://passport.baidu.com/v3/login/main/qrbdusslogin?' + self.queryString({
          bduss: channel.v, u: 'https://pan.baidu.com/', tpl: 'netdisk',
          apiver: 'v3', tt: Date.now()
        }),
        method: 'GET',
        header: { 'user-agent': self.globalData.ua, 'referer': 'https://pan.baidu.com/' },
        timeout: 20000
      }).then(function (res2) {
        var cookie = self.cookieString(res2.cookies || {});
        if (cookie.indexOf('BDUSS=') < 0) {
          var raw = String(res2.header && (res2.header['Set-Cookie'] || res2.header['set-cookie']) || '');
          var hit = raw.match(/BDUSS=([^;]+)/);
          if (!hit) return { state: 'expired' };
          cookie = cookie ? cookie + '; BDUSS=' + hit[1] : 'BDUSS=' + hit[1];
        }
        return self.http({
          url: 'https://pan.baidu.com/rest/2.0/xpan/nas?' + self.queryString({ method: 'uinfo', lang: 'zh' }),
          method: 'GET',
          header: {
            'cookie': cookie,
            'user-agent': self.globalData.baiduUa,
            'referer': 'https://pan.baidu.com/'
          },
          timeout: 20000
        }).then(function (res3) {
          var info = {};
          try { info = self.jsonOf(res3, '百度网盘'); } catch (e) { info = {}; }
          return {
            state: 'ok',
            cookie: cookie,
            uid: info.uk ? String(info.uk) : '',
            nickname: info.netdisk_name || info.baidu_name || ''
          };
        }, function () {
          return { state: 'ok', cookie: cookie, uid: '', nickname: '' };
        });
      });
    });
  },

  // ---------- Cookie 拼接 ----------

  cookieString(map) {
    var parts = [];
    for (var k in map) {
      if (!Object.prototype.hasOwnProperty.call(map, k) || !map[k]) continue;
      parts.push(k + '=' + map[k]);
    }
    return parts.join('; ');
  },

  mergeCookies(a, b) {
    var map = {};
    function add(s) {
      if (!s) return;
      var pairs = String(s).split(';');
      for (var i = 0; i < pairs.length; i++) {
        var pair = pairs[i].replace(/^\s+|\s+$/g, '');
        var eq = pair.indexOf('=');
        if (eq > 0) map[pair.slice(0, eq)] = pair.slice(eq + 1);
      }
    }
    add(a);
    add(b);
    return this.cookieString(map);
  },

  uuid4() {
    var d = '0123456789abcdef', s = '';
    for (var i = 0; i < 36; i++) {
      if (i === 8 || i === 13 || i === 18 || i === 23) s += '-';
      else if (i === 14) s += '4';
      else if (i === 19) s += d[8 + Math.floor(Math.random() * 4)];
      else s += d[Math.floor(Math.random() * 16)];
    }
    return s;
  }
});
