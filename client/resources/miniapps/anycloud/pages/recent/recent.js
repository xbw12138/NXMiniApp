// 最近页：对齐原版的三段式内容（视频 / 专辑 / 书架），收藏是同一套海报墙的另一种数据。

Page({
  data: {
    tab: 'recent',
    mode: 'recent',
    section: 'video',
    gridRows: [],
    countText: '',
    providerText: '',
    emptyTitle: '',
    emptyText: '',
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
      this.setData({ mode: pending === 'fav' ? 'fav' : 'recent' });
    }
    this.reload();
  },

  currentEntries() {
    var app = getApp();
    if (this.data.mode === 'fav') return app.favorites();
    if (this.data.section === 'book') return app.shelfList();
    var kind = this.data.section === 'album' ? 'audio' : 'video';
    var recents = app.recents();
    var out = [];
    for (var i = 0; i < recents.length; i++) {
      var e = recents[i];
      var k = e.kind || app.kindOf(e.name || e.path);
      if (k === kind) out.push(e);
    }
    return out;
  },

  reload() {
    var app = getApp();
    var sources = app.sources();
    var raw = this.currentEntries();
    var items = [];
    for (var i = 0; i < raw.length; i++) {
      var e = raw[i];
      var src = app.sourceById(e.sourceId);
      var kind = e.kind || app.kindOf(e.name || e.path);
      var name = e.name || app.baseName(e.path);
      var meta = [];
      if (e.sourceName || (src && src.name)) meta.push(e.sourceName || src.name);
      if (this.data.mode === 'fav') {
        meta.push(app.kindLabel(kind));
        if (e.at) meta.push(app.fmtDate(e.at));
      } else if (this.data.section === 'book') {
        meta.push(e.progressText || '未开始');
      } else {
        meta.push(app.kindLabel(kind));
        if (e.size) meta.push(app.fmtSize(e.size));
        else if (e.dur > 0 && e.pos > 0) meta.push(app.fmtClock(e.pos) + ' / ' + app.fmtClock(e.dur));
        if (e.at) meta.push(app.fmtDate(e.at));
      }
      items.push({
        sourceId: e.sourceId,
        path: e.path,
        name: name,
        cardName: name.length > 14 ? name.slice(0, 14) + '…' : name,
        kind: kind,
        glyph: app.kindGlyph(kind),
        srcName: e.sourceName || (src ? src.name : '本地'),
        metaText: meta.join('  ·  '),
        missing: !src
      });
    }

    var rows = [];
    for (var k = 0; k < items.length; k += 4) {
      rows.push({ index: k, items: items.slice(k, k + 4) });
    }

    var def = app.sourceById(app.defaultSourceId());
    var emptyTitle = '还没有播放记录';
    var emptyText = '去全部文件里挑一段视频开始播放吧';
    if (this.data.mode === 'fav') {
      emptyTitle = '还没有收藏';
      emptyText = '在文件页按条目右侧的 ⋯ 收藏影片或书';
    } else if (this.data.section === 'album') {
      emptyTitle = '还没有专辑';
      emptyText = '播放过的音频会按专辑出现在这里';
    } else if (this.data.section === 'book') {
      emptyTitle = '书架还是空的';
      emptyText = '打开漫画、小说或 PDF 会自动记录阅读位置';
    }
    if (!sources.length) {
      emptyTitle = '还没有数据源';
      emptyText = '先到「我的」里添加云端网盘 / WebDAV / SMB';
    }

    this.setData({
      gridRows: rows,
      items: items,
      countText: items.length + ' 个项目',
      hasSources: sources.length > 0,
      providerText: def ? (def.name || app.sourceTypeLabel(def.type)) : '未添加数据源',
      emptyTitle: emptyTitle,
      emptyText: emptyText
    });
  },

  switchSection(e) {
    var section = e.currentTarget.dataset.section;
    if (section === this.data.section) return;
    this.setData({ section: section, mode: 'recent' });
    this.reload();
  },

  // 子标签和顶部栏目一致：焦点移上去就切换，不用再按 A
  onSectionFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var section = ds.section || '';
    if (!section || section === this.data.section) return;
    this.setData({ section: section });
    this.reload();
  },

  openEntry(entry) {
    var app = getApp();
    var source = app.sourceById(entry.sourceId);
    if (!source) {
      app.toast('数据源已删除');
      return;
    }
    app.openItem(source, {
      name: entry.name, path: entry.path, isDir: false,
      kind: entry.kind
    }, 'recent');
  },

  onItem(e) {
    var index = Number(e.currentTarget.dataset.index);
    var entry = this.data.items[index];
    if (!entry) return;
    this.openEntry(entry);
  },

  onMore(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var entry = this.data.items[index];
    if (!entry) return;
    var self = this;
    var isFav = this.data.mode === 'fav';
    var options = isFav ? ['打开', '取消收藏'] : ['打开', '从列表移除'];
    wx.showActionSheet({
      alertText: entry.name,
      itemList: options,
      success: function (res) {
        var label = options[res.tapIndex];
        if (label === '打开') self.openEntry(entry);
        else if (label === '取消收藏') {
          app.toggleFavorite({ sourceId: entry.sourceId, path: entry.path, name: entry.name });
          self.reload();
        } else if (label === '从列表移除') {
          if (self.data.section === 'book') app.removeReading(entry.sourceId, entry.path);
          else app.removeRecent(entry.sourceId, entry.path);
          self.reload();
        }
      }
    });
  },

  onRefresh() {
    this.reload();
  },

  // L / R 切栏目（收藏也算一个栏目）
  onKeyDown(e) {
    var key = (e && e.key) || '';
    if (key === 'lb' || key === 'rb') {
      var cur = this.data.mode === 'fav' ? 'fav' : 'recent';
      return getApp().switchTabBy(cur, key === 'rb' ? 1 : -1);
    }
    return false;
  },

  // 顶栏右侧的数据源胶囊：原版点开是数据源切换菜单
  onProviderTap() {
    var app = getApp();
    var list = app.sources();
    if (!list.length) {
      this.goSettings();
      return;
    }
    var options = [];
    var ids = [];
    var defId = app.defaultSourceId();
    for (var i = 0; i < list.length; i++) {
      var name = list[i].name || app.sourceTypeLabel(list[i].type);
      options.push(list[i].id === defId ? '✓ ' + name : name);
      ids.push(list[i].id);
    }
    var self = this;
    wx.showActionSheet({
      alertText: '切换数据源',
      itemList: options,
      success: function (res) {
        var src = app.sourceById(ids[res.tapIndex]);
        if (!src) return;
        app.setDefaultSource(src.id);
        app.toast('已切换到 ' + (src.name || app.sourceTypeLabel(src.type)));
        self.reload();
      }
    });
  },

  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  // 当前页自己的标签也要能接收焦点，避免从内容按上时跳到隔壁标签
  onTabSelf() {},
  goShelf() { wx.navigateTo({ url: '/pages/shelf/shelf' }); },
  goTransfers() { wx.switchTab({ url: '/pages/transfers/transfers' }); },
  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); },
  goFavorites() {
    getApp().write('ac.pendingMode', 'fav');
    this.setData({ mode: 'fav' });
    this.reload();
  },

  // 焦点移到标签上就切页：和原版标签栏一致，不用再按一次 A
  onTabFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var tab = ds.tab || '';
    var cur = this.data.mode === 'fav' ? 'fav' : 'recent';
    if (!tab || this._switching || tab === cur) return;
    this._switching = true;
    if (tab === 'recent') {
      this.setData({ mode: 'recent' });
      this._switching = false;
      this.reload();
      return;
    }
    getApp().openTab(tab);
  }
});
