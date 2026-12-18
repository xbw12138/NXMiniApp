// 最近页：聚合所有数据源的播放记录与收藏，支持一键续播。

Page({
  data: {
    tab: 'recent',
    mode: 'recent',
    items: [],
    watching: [],
    subtitle: '',
    hasSources: false
  },

  onLoad() {
    this.reload();
  },

  onShow() {
    var app = getApp();
    this._switching = false;
    var pending = app.read('ac.pendingMode', '');
    if (pending) {
      app.write('ac.pendingMode', '');
      this.setData({ mode: pending });
    }
    this.reload();
  },

  reload() {
    var app = getApp();
    var sources = app.sources();
    var mode = this.data.mode;    var raw = mode === 'fav' ? app.favorites() : app.recents();
    var items = [];
    var watching = [];
    for (var i = 0; i < raw.length; i++) {
      var e = raw[i];
      var src = app.sourceById(e.sourceId);
      var kind = e.kind || app.kindOf(e.name || e.path);
      var meta = [];
      if (e.sourceName || (src && src.name)) meta.push(e.sourceName || src.name);
      meta.push(app.kindLabel(kind));
      if (mode === 'fav') {
        meta.push(app.fmtTime(e.at) || '');
      } else if (e.dur > 0 && e.pos > 0) {
        meta.push(app.fmtClock(e.pos) + ' / ' + app.fmtClock(e.dur));
      } else if (e.size) {
        meta.push(app.fmtSize(e.size));
      }
      if (mode === 'recent' && e.at) meta.push(app.fmtTime(e.at));
      var entry = {
        index: i,
        sourceId: e.sourceId,
        sourceName: e.sourceName || (src ? src.name : ''),
        path: e.path,
        name: e.name || app.baseName(e.path),
        kind: kind,
        badge: app.kindLabel(kind),
        size: e.size || 0,
        pos: e.pos || 0,
        dur: e.dur || 0,
        missing: !src,
        metaText: meta.join('  ·  '),
        progressText: '',
        progressWidth: 0
      };
      if (!entry.missing && mode === 'recent' && e.dur > 0 && e.pos > 0) {
        var percent = Math.min(100, Math.round((e.pos / e.dur) * 100));
        entry.progressText = percent + '%';
        entry.progressWidth = percent;
        if (kind === 'video' || kind === 'audio') watching.push(entry);
      }
      items.push(entry);
    }
    // 继续观看最多显示 4 条，避免和下面的完整列表重复太多
    if (watching.length > 4) watching = watching.slice(0, 4);
    var def = app.sourceById(app.defaultSourceId());
    this.setData({
      items: items,
      watching: watching,
      hasSources: sources.length > 0,
      providerText: def ? (def.name || app.sourceTypeLabel(def.type)) : '未添加数据源',
      subtitle: (mode === 'fav' ? '收藏 ' : '最近 ') + items.length + ' 条记录'
    });
  },

  switchMode(e) {
    var mode = e.currentTarget.dataset.mode;
    if (mode === this.data.mode) return;
    this.setData({ mode: mode });
    this.reload();
  },

  openEntry(entry, forceStart) {
    var app = getApp();
    var source = app.sourceById(entry.sourceId);
    if (!source) {
      app.toast('数据源已删除：' + (entry.sourceName || ''));
      return;
    }
    if (forceStart) app.removeRecent(entry.sourceId, entry.path);
    var item = {
      name: entry.name, path: entry.path, isDir: false,
      kind: entry.kind, size: entry.size
    };
    if (entry.kind === 'video' || entry.kind === 'audio') {
      app.recordRecent({
        sourceId: source.id, sourceName: source.name,
        path: item.path, name: item.name, kind: item.kind, size: item.size,
        pos: forceStart ? 0 : entry.pos, dur: entry.dur
      });
    }
    app.openItem(source, item, 'recent');
  },

  onItem(e) {
    var index = Number(e.currentTarget.dataset.index);
    var entry = this.data.items[index];
    if (!entry) return;
    this.openEntry(entry, false);
  },

  onMore(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var entry = this.data.items[index];
    if (!entry) return;
    var self = this;
    var options = ['打开', '从头播放', '从列表移除'];
    if (this.data.mode === 'fav') options = ['打开', '取消收藏'];
    wx.showActionSheet({
      alertText: entry.name,
      itemList: options,
      success: function (res) {
        var label = options[res.tapIndex];
        if (label === '打开') self.openEntry(entry, false);
        else if (label === '从头播放') self.openEntry(entry, true);
        else if (label === '从列表移除') {
          app.removeRecent(entry.sourceId, entry.path);
          self.reload();
        } else if (label === '取消收藏') {
          app.toggleFavorite({ sourceId: entry.sourceId, path: entry.path, name: entry.name });
          self.reload();
        }
      }
    });
  },

  clearList() {
    var app = getApp();
    var self = this;
    var isFav = this.data.mode === 'fav';
    app.confirm(isFav ? '清空收藏' : '清空最近播放',
      isFav ? '确定清空全部收藏吗？' : '确定清空全部播放记录吗？', function () {
        if (isFav) app.clearFavorites();
        else app.clearRecents();
        app.toast('已清空');
        self.reload();
      });
  },

  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  // 当前页自己的标签也要能接收焦点，避免从内容按上时跳到隔壁标签
  onTabSelf() {},
  goShelf() { wx.navigateTo({ url: '/pages/shelf/shelf' }); },
  goFavorites() {
    this.setData({ mode: 'fav' });
    this.reload();
  },

  // 焦点移到标签上就切页：和原版标签栏一致，不用再按一次 A
  onTabFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var tab = ds.tab || '';
    if (!tab || this._switching) return;
    if (tab === 'recent') return;
    if (tab === 'fav') {
      this.setData({ mode: 'fav' });
      this.reload();
      return;
    }
    var url = tab === 'files' ? '/pages/files/files'
      : (tab === 'transfers' ? '/pages/transfers/transfers'
        : (tab === 'settings' ? '/pages/settings/settings' : ''));
    if (!url) return;
    this._switching = true;
    wx.switchTab({ url: url });
  },
  goTransfers() { wx.switchTab({ url: '/pages/transfers/transfers' }); },
  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); }
});
