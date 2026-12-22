// 播放页：MPV 解码，支持续播、音轨切换、外挂字幕、倍速与音量。
//
// 起播顺序有讲究：外挂字幕要在 <video> 首次加载前就挂上去，否则 MPV 不会再读；
// 所以先并行解析出播放地址与字幕，再一次性把 src / subtitle 交给视频节点。

Page({
  data: {
    name: '',
    displayName: '',
    sourceName: '',
    sourceId: '',
    path: '',
    kind: 'video',
    videoSrc: '',
    headerText: '',
    subtitle: '',
    initialTime: 0,
    loading: true,
    errMsg: '',
    statusText: '正在准备播放…',
    playing: false,
    timeText: '00:00 / 00:00',
    percent: 0,
    speed: 1,
    speedText: '1.0×',
    volume: 100,
    volumeText: '音量 100',
    audioOpen: false,
    audioTracks: [],
    isAudio: false,
    autoNext: true
  },

  onLoad(query) {
    var app = getApp();
    var sourceId = query.sourceId ? decodeURIComponent(query.sourceId) : '';
    var path = query.path ? decodeURIComponent(query.path) : '';
    var name = query.name ? decodeURIComponent(query.name) : app.baseName(path);
    var source = app.sourceById(sourceId);
    var self = this;
    if (!source) {
      this.setData({ loading: false, errMsg: '数据源不存在，可能已被删除' });
      return;
    }
    var record = app.recentFor(source.id, path);
    var start = (query.start !== undefined && query.start !== '') ? Number(query.start)
      : (record && record.pos ? record.pos : 0);
    if (start > 0 && record && record.dur > 0 && start > record.dur - 10) start = 0;

    this._pos = start;
    this._dur = 0;
    this._lastSave = 0;
    var kind = query.kind ? decodeURIComponent(query.kind) : app.kindOf(name);
    this.setData({
      sourceId: source.id,
      sourceName: source.name || source.type,
      path: path,
      name: name,
      displayName: name.length > 42 ? name.slice(0, 42) + '…' : name,
      kind: kind,
      isAudio: kind === 'audio',
      autoNext: app.settings().autoNext !== false,
      initialTime: start,
      statusText: start > 0 ? '从 ' + app.fmtClock(start) + ' 继续播放' : '正在准备播放…'
    });
    wx.setNavigationBarTitle({ title: name });
    app.recordRecent({
      sourceId: source.id, sourceName: source.name, path: path, name: name,
      kind: this.data.kind, size: Number(query.size) || 0, pos: start
    });

    var streamTask = app.resolveStream(source, path);
    var subtitleTask = app.findSubtitle(source, path).catch(function () { return ''; });
    Promise.all([streamTask, subtitleTask]).then(function (results) {
      var info = results[0];
      var subtitle = results[1] || '';
      self.setData({
        videoSrc: info.url,
        headerText: info.headerText || '',
        subtitle: subtitle,
        loading: false,
        statusText: subtitle ? '已加载外挂字幕' : ''
      });
    }).catch(function (err) {
      app.recordError('播放', path + ' → ' + ((err && err.message) || '无法获取播放地址'));
      self.setData({
        loading: false,
        errMsg: (err && err.message) || '无法获取播放地址'
      });
    });
  },

  // timeupdate 很频繁，只在秒数变化时刷新界面，进度另按 5 秒落一次盘
  onTime(e) {
    var detail = e.detail || {};
    var current = Number(detail.currentTime) || 0;
    var duration = Number(detail.duration) || 0;
    this._pos = current;
    if (duration > 0) this._dur = duration;
    var now = Date.now();
    if (now - (this._lastTick || 0) >= 900) {
      this._lastTick = now;
      var percent = duration > 0 ? Math.min(100, Math.round((current / duration) * 100)) : 0;
      this.setData({
        timeText: getApp().fmtClock(current) + ' / ' + getApp().fmtClock(duration),
        percent: percent
      });
    }
    if (now - this._lastSave >= 5000) {
      this._lastSave = now;
      getApp().updateProgress(this.data.sourceId, this.data.path, current, duration);
    }
  },

  onPlay() {
    this.setData({ playing: true, statusText: '', errMsg: '' });
    wx.setKeepScreenOn({ keepScreenOn: true });
  },

  onPause() {
    this.setData({ playing: false });
    getApp().updateProgress(this.data.sourceId, this.data.path, this._pos || 0, this._dur || 0);
  },

  onWaiting() {
    if (this.data.errMsg) return;
    this.setData({ statusText: '缓冲中…' });
  },

  onEnded() {
    var app = getApp();
    this.setData({ playing: false, percent: 100 });
    app.updateProgress(this.data.sourceId, this.data.path, 0, this._dur || 0);
    app.recordRecent({
      sourceId: this.data.sourceId, sourceName: this.data.sourceName,
      path: this.data.path, name: this.data.name, kind: this.data.kind, pos: 0, dur: this._dur || 0
    });
    if (this.data.autoNext && this.data.kind === 'video') this.playNext();
  },

  // 自动连播：同目录下一个视频，找不到就停在结尾
  playNext() {
    var app = getApp();
    var self = this;
    var source = app.sourceById(this.data.sourceId);
    if (!source) return;
    this.setData({ statusText: '正在找下一集…' });
    app.nextVideo(source, this.data.path).then(function (next) {
      if (!next) {
        self.setData({ statusText: '已经是最后一个视频' });
        return;
      }
      app.toast('即将播放：' + next.name);
      wx.redirectTo({
        url: '/pages/player/player?sourceId=' + encodeURIComponent(source.id) +
          '&path=' + encodeURIComponent(next.path) +
          '&name=' + encodeURIComponent(next.name) +
          '&kind=' + encodeURIComponent(next.kind) +
          '&size=' + (next.size || 0)
      });
    }).catch(function () {
      self.setData({ statusText: '' });
    });
  },

  toggleAutoNext() {
    var app = getApp();
    var next = !this.data.autoNext;
    this.setData({ autoNext: next });
    app.patchSettings({ autoNext: next });
    app.toast(next ? '已开启连播' : '已关闭连播');
  },

  onError(e) {
    var detail = '';
    try {
      detail = (e && e.detail && (e.detail.errMsg || e.detail.error || e.detail.message)) || '';
    } catch (err) { detail = ''; }
    // 相册（Applet）模式内存不够，容器会直接拦截播放，这里给出可操作的提示
    if (detail.indexOf('相册启动模式') >= 0) {
      this.setData({
        playing: false,
        statusText: '',
        errMsg: '当前是从「相册」启动的，内存不足无法播放视频。请回主界面用图标启动本程序，或按住 R 启动任意游戏后再进入。'
      });
      return;
    }
    getApp().recordError('播放器', this.data.name + ' → ' + (detail || '解码或链接异常'));
    this.setData({
      playing: false,
      statusText: '',
      errMsg: '播放失败：可能是编码不受支持或链接已失效' + (detail ? '（' + detail + '）' : '')
    });
  },

  onLoaded() {
    var self = this;
    this.setData({ statusText: '' });
    // 音轨要到元数据就绪后才能拿到
    setTimeout(function () { self.loadTracks(); }, 600);
  },

  loadTracks() {
    var ctx = wx.createVideoContext('player');
    var tracks = [];
    try { tracks = ctx.getAudioTracks() || []; } catch (e) { tracks = []; }
    if (!tracks.length) {
      this.setData({ audioTracks: [] });
      return;
    }
    var out = [];
    for (var i = 0; i < tracks.length; i++) {
      var t = tracks[i];
      out.push({
        id: t.id,
        selected: !!t.selected,
        label: (t.title || t.lang || ('音轨 ' + (i + 1))) + (t.lang ? '（' + t.lang + '）' : '')
      });
    }
    this.setData({ audioTracks: out });
  },

  togglePlay() {
    var ctx = wx.createVideoContext('player');
    if (this.data.playing) ctx.pause();
    else ctx.play();
  },

  seekBy(e) {
    var delta = Number(e.currentTarget.dataset.delta) || 0;
    var ctx = wx.createVideoContext('player');
    var next = Math.max(0, (this._pos || 0) + delta);
    if (this._dur > 0 && next > this._dur) next = this._dur - 1;
    ctx.seek(next);
    this._pos = next;
  },

  cycleSpeed() {
    var speeds = [1, 1.25, 1.5, 2, 0.75];
    var index = speeds.indexOf(this.data.speed);
    var next = speeds[(index + 1) % speeds.length];
    wx.createVideoContext('player').setPlaybackRate(next);
    this.setData({ speed: next, speedText: next.toFixed(1) + '×' });
  },

  volumeDown() {
    var next = Math.max(0, this.data.volume - 10);
    wx.createVideoContext('player').setVolume(next);
    this.setData({ volume: next, volumeText: '音量 ' + next });
  },

  volumeUp() {
    var next = Math.min(100, this.data.volume + 10);
    wx.createVideoContext('player').setVolume(next);
    this.setData({ volume: next, volumeText: '音量 ' + next });
  },

  toggleAudio() {
    if (!this.data.audioTracks.length) {
      getApp().toast('这个文件只有一条音轨');
      return;
    }
    this.setData({ audioOpen: !this.data.audioOpen });
  },

  pickAudio(e) {
    var id = Number(e.currentTarget.dataset.id);
    wx.createVideoContext('player').switchAudioTrack(id);
    var tracks = this.data.audioTracks;
    var out = [];
    for (var i = 0; i < tracks.length; i++) {
      out.push({
        id: tracks[i].id,
        label: tracks[i].label,
        selected: tracks[i].id === id
      });
    }
    this.setData({ audioTracks: out, audioOpen: false });
    getApp().toast('已切换音轨');
  },

  toggleFullscreen() {
    wx.createVideoContext('player').requestFullScreen();
  },

  onFullscreen(e) {
    if (e && e.detail && e.detail.fullScreen === false) {
      wx.setKeepScreenOn({ keepScreenOn: false });
    }
  },

  onBack() {
    this.onPause();
    wx.navigateBack({ delta: 1 });
  },

  onRetry() {
    var app = getApp();
    var source = app.sourceById(this.data.sourceId);
    if (!source) return;
    var self = this;
    this.setData({ loading: true, errMsg: '', statusText: '正在重新获取播放地址…', videoSrc: '' });
    app.resolveStream(source, this.data.path).then(function (info) {
      self.setData({
        videoSrc: info.url,
        headerText: info.headerText || '',
        loading: false,
        statusText: ''
      });
    }).catch(function (err) {
      self.setData({ loading: false, errMsg: (err && err.message) || '获取地址失败' });
    });
  },

  onUnload() {
    var app = getApp();
    app.updateProgress(this.data.sourceId, this.data.path, this._pos || 0, this._dur || 0);
    wx.setKeepScreenOn({ keepScreenOn: false });
  }
});
