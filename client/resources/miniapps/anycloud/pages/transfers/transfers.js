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
    selecting: false,
    selectedCount: 0,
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
    var selected = this.selected || {};
    for (var k = 0; k < active.length; k++) active[k].checked = !!selected[active[k].id];
    for (var m = 0; m < finished.length; m++) finished[m].checked = !!selected[finished[m].id];
    var picked = 0;
    for (var key in selected) if (selected[key]) picked++;
    this.setData({
      active: active,
      finished: finished,
      activeCount: active.length,
      finishedCount: finished.length,
      activeSummary: running > 0 ? running + ' 个下载中' : '等待开始',
      selecting: this.data.selecting,
      selectedCount: picked,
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

  // Y 进入 / 退出多选（原版同款）
  onKeyDown(e) {
    var key = (e && e.key) || '';
    if (key === 'lb' || key === 'rb') {
      return getApp().switchTabBy('transfers', key === 'rb' ? 1 : -1);
    }
    if (key === 'y') {
      this.toggleSelecting();
      return true;
    }
    return false;
  },

  toggleSelecting() {
    this.selecting = !this.data.selecting;
    if (!this.selecting) this.selected = {};
    this.setData({ selecting: this.selecting });
    this.refresh();
  },

  togglePick(id) {
    this.selected = this.selected || {};
    this.selected[id] = !this.selected[id];
    this.refresh();
  },

  deleteSelected() {
    var app = getApp();
    var self = this;
    var ids = [];
    var selected = this.selected || {};
    for (var key in selected) if (selected[key]) ids.push(key);
    if (!ids.length) {
      app.toast('先选中要删除的任务');
      return;
    }
    app.confirm('删除任务', '确定删除选中的 ' + ids.length + ' 个任务吗？已下载的部分会一并清理。', function () {
      for (var i = 0; i < ids.length; i++) {
        app.removeTransfer(ids[i]);
        if (self.runningId === ids[i]) {
          self.runningId = '';
          self.busy = false;
        }
      }
      self.selected = {};
      self.selecting = false;
      self.setData({ selecting: false });
      app.toast('已删除 ' + ids.length + ' 个任务');
      self.refresh();
    });
  },

  // 原版按 A 打开任务菜单，这里点行卡片就是同一个入口
  onTask(e) {
    var id = e.currentTarget.dataset.id;
    var status = e.currentTarget.dataset.status;
    if (this.data.selecting) {
      this.togglePick(id);
      return;
    }
    var app = getApp();
    var list = app.transfers();
    var task = null;
    for (var i = 0; i < list.length; i++) if (list[i].id === id) task = list[i];
    var options = [];
    if (status === 'running' || status === 'waiting') options = ['暂停', '任务详情', '删除'];
    else if (status === 'error') options = ['重试', '任务详情', '删除'];
    else if (status === 'paused') options = ['继续', '任务详情', '删除'];
    else options = ['任务详情', '删除'];
    var self = this;
    wx.showActionSheet({
      alertText: '传输任务',
      itemList: options,
      success: function (res) {
        var label = options[res.tapIndex];
        if (label === '暂停') self.onPause({ currentTarget: { dataset: { id: id } } });
        else if (label === '继续' || label === '重试') self.onResume({ currentTarget: { dataset: { id: id } } });
        else if (label === '删除') self.onRemove({ currentTarget: { dataset: { id: id } } });
        else if (label === '任务详情' && task) {
          app.alert(task.name,
            '状态：' + (task.status === 'done' ? '已完成' : (task.status === 'error' ? '传输失败' :
              (task.status === 'paused' ? '已暂停' : (task.status === 'running' ? '下载中' : '等待中')))) + '\n' +
            '进度：' + app.fmtSize(task.written) + (task.size > 0 ? ' / ' + app.fmtSize(task.size) : '') + '\n' +
            '保存到：' + task.dest + '\n' +
            '数据源：' + (task.sourceName || '') + '\n' +
            (task.error ? ('错误：' + task.error) : ''));
        }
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
