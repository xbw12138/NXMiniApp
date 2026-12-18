// 传输页：分片断点续传下载队列。
//
// 定时器与请求都随页面运行时存活，所以离开本页时会把「下载中」的任务标成暂停，
// 下次进来继续，避免出现永远卡在 running 的僵尸任务。

Page({
  data: {
    tab: 'transfers',
    active: [],
    finished: [],
    activeCount: 0,
    finishedCount: 0,
    activeSummary: '',
    dir: ''
  },

  onLoad() {
    // 上次退出时还标着 running 的任务，实际已经中断了
    var app = getApp();
    var list = app.transfers();
    var changed = false;
    for (var i = 0; i < list.length; i++) {
      if (list[i].status === 'running') {
        list[i].status = 'paused';
        changed = true;
      }
    }
    if (changed) app.saveTransfers(list);
    this.refresh();
    this.pump();
  },

  onShow() {
    this._switching = false;
    this.refresh();
    this.pump();
  },

  onUnload() {
    var app = getApp();
    if (this.runningId) {
      app.pauseTransfer(this.runningId);
      this.runningId = '';
    }
  },

  refresh() {
    var app = getApp();
    var list = app.transfers();
    var active = [];
    var finished = [];
    var running = 0;
    for (var i = 0; i < list.length; i++) {
      var t = list[i];
      var percent = 0;
      if (t.size > 0) percent = Math.min(100, Math.round((t.written / t.size) * 100));
      else if (t.status === 'done') percent = 100;
      var isActive = t.status === 'waiting' || t.status === 'running' || t.status === 'paused';
      var statusText = '等待中';
      if (t.status === 'running') { statusText = '下载中'; running++; }
      else if (t.status === 'paused') statusText = '已暂停';
      else if (t.status === 'done') statusText = '已完成';
      else if (t.status === 'error') statusText = '传输失败';
      var entry = {
        id: t.id,
        name: t.name,
        sourceName: t.sourceName || (app.sourceById(t.sourceId) ? app.sourceById(t.sourceId).name : ''),
        status: t.status,
        statusText: statusText,
        color: t.status === 'running' ? 'run'
          : (t.status === 'done' ? 'done' : (t.status === 'error' ? 'err' : 'wait')),
        error: t.error || '',
        percent: percent,
        sizeText: (t.size > 0 ? app.fmtSize(t.written) + ' / ' + app.fmtSize(t.size) : app.fmtSize(t.written)),
        metaText: t.status === 'error' ? (t.error || '传输失败') : '',
        dest: t.dest,
        running: t.status === 'running'
      };
      if (isActive) active.push(entry);
      else finished.push(entry);
    }
    this.setData({
      active: active,
      finished: finished,
      activeCount: active.length,
      finishedCount: finished.length,
      activeSummary: running > 0 ? running + ' 个下载中' : '等待开始',
      dir: app.settings().downloadDir
    });
  },

  // 顺序执行队列：一次只跑一个，跑完自动取下一个
  pump() {
    if (this.busy) return;
    var app = getApp();
    var list = app.transfers();
    var next = null;
    for (var i = list.length - 1; i >= 0; i--) {
      if (list[i].status === 'waiting') next = list[i];
    }
    if (!next) return;
    this.busy = true;
    this.runningId = next.id;
    var self = this;
    this.refresh();
    app.runTransfer(next.id, {
      onUpdate: function () { self.refresh(); }
    }).then(function () {
      self.busy = false;
      self.runningId = '';
      self.refresh();
      self.pump();
    }).catch(function () {
      self.busy = false;
      self.runningId = '';
      self.refresh();
      self.pump();
    });
  },

  // 原版按 A 打开任务菜单，这里点行卡片就是同一个入口
  onTask(e) {
    var id = e.currentTarget.dataset.id;
    var status = e.currentTarget.dataset.status;
    var self = this;
    var options = [];
    if (status === 'running' || status === 'waiting') options = ['暂停', '删除'];
    else if (status === 'paused' || status === 'error') options = ['继续', '删除'];
    else options = ['删除'];
    wx.showActionSheet({
      alertText: '传输任务',
      itemList: options,
      success: function (res) {
        var label = options[res.tapIndex];
        if (label === '暂停') self.onPause({ currentTarget: { dataset: { id: id } } });
        else if (label === '继续') self.onResume({ currentTarget: { dataset: { id: id } } });
        else if (label === '删除') self.onRemove({ currentTarget: { dataset: { id: id } } });
      }
    });
  },

  onPause(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    app.pauseTransfer(id);
    if (this.runningId === id) this.runningId = '';
    this.busy = false;
    this.refresh();
  },

  onResume(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    app.resumeTransfer(id);
    this.refresh();
    this.pump();
  },

  onRemove(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    var self = this;
    app.confirm('删除任务', '确定删除这个传输任务吗？已下载的部分会一并清理。', function () {
      app.removeTransfer(id);
      if (self.runningId === id) {
        self.runningId = '';
        self.busy = false;
      }
      self.refresh();
    });
  },

  resumeAll() {
    var app = getApp();
    var list = app.transfers();
    for (var i = 0; i < list.length; i++) {
      if (list[i].status === 'paused' || list[i].status === 'error') {
        list[i].status = 'waiting';
        list[i].error = '';
      }
    }
    app.saveTransfers(list);
    this.refresh();
    this.pump();
  },

  clearDone() {
    var app = getApp();
    var list = app.transfers();
    var next = [];
    for (var i = 0; i < list.length; i++) {
      if (list[i].status !== 'done') next.push(list[i]);
    }
    app.saveTransfers(next);
    this.refresh();
  },

  goRecent() { wx.switchTab({ url: '/pages/recent/recent' }); },
  // 当前页自己的标签也要能接收焦点，避免从内容按上时跳到隔壁标签
  onTabSelf() {},
  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  goFavorites() {
    getApp().write('ac.pendingMode', 'fav');
    wx.switchTab({ url: '/pages/recent/recent' });
  },

  // 焦点移到标签上就切页
  onTabFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var tab = ds.tab || '';
    if (!tab || this._switching || tab === 'transfers') return;
    var url = tab === 'recent' ? '/pages/recent/recent'
      : (tab === 'fav' ? '/pages/recent/recent'
        : (tab === 'files' ? '/pages/files/files'
          : (tab === 'settings' ? '/pages/settings/settings' : '')));
    if (!url) return;
    if (tab === 'fav') getApp().write('ac.pendingMode', 'fav');
    this._switching = true;
    wx.switchTab({ url: url });
  },
  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); }
});
