// 文件页：按目录浏览当前数据源，处理打开 / 收藏 / 下载 / 重命名 / 删除。

Page({
  data: {
    tab: 'files',
    sources: [],
    sourceId: '',
    sourceName: '未选择数据源',
    sourceType: '',
    path: '/',
    items: [],
    crumbs: '',
    subtitle: '',
    countText: '',
    loading: false,
    errMsg: '',
    panel: false,
    panelMode: 'mkdir',
    panelTitle: '',
    panelValue: '',
    viewMode: 'grid',
    gridRows: [],
    sortMode: 'time'
  },

  onLoad(query) {
    var app = getApp();
    var src = app.currentSource(query && query.sourceId);
    var path = (query && query.path) ? decodeURIComponent(query.path) : '/';
    this.setData({ viewMode: app.settings().viewMode || 'grid' });
    this.renderSources();
    if (!src) {
      this.setData({
        sources: [],
        sourceId: '',
        sourceName: '还没有数据源',
        subtitle: '先到「设置」里添加 WebDAV / SMB / 本地目录',
        items: [],
        countText: '',
        crumbs: ''
      });
      return;
    }
    this.setData({
      sourceId: src.id,
      sourceName: src.name || src.type,
      sourceType: src.type,
      path: path
    });
    this.load(path, src);
  },

  onShow() {
    // 从设置页改完数据源（或刚扫码登录）回来时，源可能已经变了
    this._switching = false;
    this.renderSources();
    var app = getApp();
    var defId = app.defaultSourceId();
    if (defId && defId !== this.data.sourceId) {
      var next = app.sourceById(defId);
      if (next) this.load('/', next);
    }
  },

  renderSources() {
    var app = getApp();
    var list = app.sources();
    var out = [];
    for (var i = 0; i < list.length; i++) {
      out.push({ id: list[i].id, name: list[i].name || list[i].type });
    }
    this.setData({ sources: out });
  },

  currentSource() {
    var app = getApp();
    return app.sourceById(this.data.sourceId) || app.currentSource('');
  },

  load(path, src) {
    var app = getApp();
    var source = src || this.currentSource();
    if (!source) {
      this.setData({ items: [], loading: false });
      return;
    }
    var self = this;
    var dir = app.normPath(path || '/');
    this.setData({
      loading: true,
      errMsg: '',
      items: [],
      sourceId: source.id,
      sourceName: source.name || source.type,
      sourceType: source.type,
      path: dir,
      subtitle: '正在读取…',
      crumbs: (source.name || source.type) + ' · ' + app.displayPath(dir)
    });
    app.listDir(source, dir).then(function (raw) {
      var items = self.sortItems(app.decorate(raw));
      for (var i = 0; i < items.length; i++) {
        if (app.isFavorite(source.id, items[i].path)) items[i].metaText = '★ ' + items[i].metaText;
      }
      var dirs = 0;
      for (var j = 0; j < items.length; j++) if (items[j].isDir) dirs++;
      self.setData({
        loading: false,
        items: items,
        gridRows: self.buildGrid(items),
        countText: items.length + ' 个项目',
        subtitle: items.length + ' 项（' + dirs + ' 个文件夹）'
      });
    }).catch(function (err) {
      var msg = (err && err.message) || '读取目录失败';
      app.recordError('文件', (source.type || '') + ' ' + dir + ' → ' + msg);
      self.setData({
        loading: false,
        items: [],
        gridRows: [],
        countText: '',
        subtitle: '读取失败',
        errMsg: msg
      });
    });
  },

  // 网格视图：容器不支持 flex-wrap，所以按 4 列提前分行
  buildGrid(items) {
    var app = getApp();
    var rows = [];
    var cells = [];
    for (var i = 0; i < (items || []).length; i++) {
      var it = items[i];
      // 卡片只有一栏宽度，长文件名先截断，避免压到相邻卡片
      var name = it.name || '';
      var meta = [it.typeText || ''];
      if (!it.isDir && it.size > 0) meta.push(app.fmtSize(it.size));
      if (it.dateText) meta.push(it.dateText);
      cells.push({
        name: it.name,
        cardName: name.length > 14 ? name.slice(0, 14) + '…' : name,
        metaText: meta.join('  ·  '),
        kind: it.kind,
        glyph: it.glyph,
        path: it.path
      });
    }
    for (var k = 0; k < cells.length; k += 4) {
      rows.push({ index: k, items: cells.slice(k, k + 4) });
    }
    return rows;
  },

  toggleView() {
    var app = getApp();
    var next = this.data.viewMode === 'grid' ? 'list' : 'grid';
    this.setData({ viewMode: next });
    app.patchSettings({ viewMode: next });
  },

  // 排序：修改时间（新的在前）或名称（目录优先）
  sortItems(items) {
    var list = (items || []).slice();
    if (this.data.sortMode === 'name') return list;
    list.sort(function (a, b) {
      if (a.isDir !== b.isDir) return a.isDir ? -1 : 1;
      return (b.mtime || 0) - (a.mtime || 0);
    });
    return list;
  },

  toggleSort() {
    var next = this.data.sortMode === 'time' ? 'name' : 'time';
    this.setData({ sortMode: next });
    var items = this.sortItems(this.data.items);
    this.setData({ items: items, gridRows: this.buildGrid(items) });
    getApp().toast(next === 'time' ? '按修改时间排序' : '按名称排序');
  },

  // 页面级按键：Y 切换排序，B 返回上一级目录（根目录再交回容器）
  onKeyDown(e) {
    var key = (e && e.key) || '';
    if (key === 'lb' || key === 'rb') {
      return getApp().switchTabBy('files', key === 'rb' ? 1 : -1);
    }
    if (key === 'y') {
      this.toggleSort();
      return true;
    }
    if (key === 'b') {
      if (this.data.panel) {
        this.cancelPanel();
        return true;
      }
      if (this.data.path !== '/') {
        this.goUp();
        return true;
      }
    }
    return false;
  },

  onRefresh() {
    this.load(this.data.path);
  },

  goUp() {
    var app = getApp();
    if (this.data.path === '/') {
      getApp().toast('已经在顶层目录');
      return;
    }
    this.load(app.parentPath(this.data.path));
  },

  onPickSource(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    var src = app.sourceById(id);
    if (!src) return;
    app.setDefaultSource(id);
    this.load('/', src);
  },

  // 顶栏右侧的数据源胶囊：原版点开就是数据源选择菜单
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
      var s = list[i];
      var name = s.name || app.sourceTypeLabel(s.type);
      options.push(s.id === defId ? '✓ ' + name : name);
      ids.push(s.id);
    }
    var self = this;
    wx.showActionSheet({
      alertText: '切换数据源',
      itemList: options,
      success: function (res) {
        var id = ids[res.tapIndex];
        var src = app.sourceById(id);
        if (!src) return;
        app.setDefaultSource(id);
        app.toast('已切换到 ' + (src.name || app.sourceTypeLabel(src.type)));
        self.load('/', src);
      }
    });
  },

  onItem(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var item = this.data.items[index];
    if (!item) return;
    var source = this.currentSource();
    if (!source) return;
    if (item.isDir) {
      this.load(item.path, source);
      return;
    }
    app.recordRecent({
      sourceId: source.id, sourceName: source.name,
      path: item.path, name: item.name, kind: item.kind, size: item.size
    });
    app.openItem(source, item, 'files');
  },

  onMore(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var item = this.data.items[index];
    if (!item) return;
    var self = this;
    var fav = app.isFavorite(this.data.sourceId, item.path);
    var options = item.isDir
      ? ['打开', fav ? '取消收藏' : '收藏', '重命名', '删除', '信息']
      : ['打开', fav ? '取消收藏' : '收藏', '下载到 SD 卡', '重命名', '删除', '信息'];
    wx.showActionSheet({
      alertText: item.name,
      itemList: options,
      success: function (res) {
        var label = options[res.tapIndex];
        if (label === '打开') self.onItem({ currentTarget: { dataset: { index: index } } });
        else if (label === '收藏' || label === '取消收藏') self.toggleFavorite(item);
        else if (label === '下载到 SD 卡') self.download(item);
        else if (label === '重命名') self.openPanel('rename', item);
        else if (label === '删除') self.removeItem(item);
        else if (label === '信息') self.showInfo(item);
      }
    });
  },

  toggleFavorite(item) {
    var app = getApp();
    var source = this.currentSource();
    if (!source) return;
    var added = app.toggleFavorite({
      sourceId: source.id, sourceName: source.name,
      path: item.path, name: item.name, kind: item.kind, size: item.size
    });
    app.toast(added ? '已收藏' : '已取消收藏');
    this.load(this.data.path);
  },

  download(item) {
    var app = getApp();
    var source = this.currentSource();
    if (!source) return;
    var task = app.enqueueDownload(source, item);
    app.toast('已加入传输：' + task.name);
  },

  showInfo(item) {
    var app = getApp();
    app.alert(item.name,
      '类型：' + app.kindLabel(item.kind) + '\n' +
      '大小：' + (item.isDir ? '文件夹' : app.fmtSize(item.size)) + '\n' +
      '修改：' + (app.fmtTime(item.mtime) || '未知') + '\n' +
      '路径：' + item.path);
  },

  openPanel(mode, item) {
    this.setData({
      panel: true,
      panelMode: mode,
      panelTitle: mode === 'mkdir' ? '新建文件夹（在当前目录）' : '重命名为',
      panelValue: mode === 'rename' ? item.name : '',
      panelPath: item ? item.path : ''
    });
  },

  toggleCreate() {
    if (this.data.panel) {
      this.setData({ panel: false });
      return;
    }
    this.openPanel('mkdir', null);
  },

  onPanelInput(e) {
    this.setData({ panelValue: (e.detail && e.detail.value) || '' });
  },

  cancelPanel() {
    this.setData({ panel: false });
  },

  confirmPanel() {
    var app = getApp();
    var source = this.currentSource();
    var value = String(this.data.panelValue || '').trim();
    if (!source) return;
    if (!value) {
      app.toast('名称不能为空');
      return;
    }
    var self = this;
    var done = function () {
      self.setData({ panel: false });
      self.load(self.data.path, source);
    };
    var failed = function (err) {
      app.alert('操作失败', (err && err.message) || '请稍后重试');
    };
    if (this.data.panelMode === 'mkdir') {
      var target = app.joinPath(this.data.path, value);
      if (source.type === 'local') {
        try {
          wx.nx.storage.mkdir(target, true);
          app.toast('已创建');
          done();
        } catch (e) {
          failed(new Error('创建目录失败'));
        }
      } else if (source.type === 'webdav') {
        app.wdMkdir(source, target).then(function () {
          app.toast('已创建');
          done();
        }).catch(failed);
      } else if (app.isCloudType(source.type)) {
        app.cloudMkdir(source, this.data.path, value).then(function () {
          app.toast('已创建');
          done();
        }).catch(failed);
      } else {
        app.toast('SMB 共享暂不支持新建目录');
      }
      return;
    }

    var from = this.data.panelPath;
    var to = app.joinPath(app.parentPath(from), value);
    if (source.type === 'local') {
      try {
        wx.nx.storage.rename(from, to);
        app.toast('已重命名');
        done();
      } catch (e) {
        failed(new Error('重命名失败'));
      }
    } else if (source.type === 'webdav') {
      app.wdMove(source, from, to, true).then(function () {
        app.toast('已重命名');
        done();
      }).catch(failed);
    } else if (app.isCloudType(source.type)) {
      app.cloudRename(source, from, value).then(function () {
        app.toast('已重命名');
        done();
      }).catch(failed);
    } else {
      app.toast('SMB 共享暂不支持重命名');
    }
  },

  removeItem(item) {
    var app = getApp();
    var source = this.currentSource();
    if (!source) return;
    var self = this;
    app.confirm('删除确认', '确定删除「' + item.name + '」吗？此操作不可恢复。', function () {
      if (source.type === 'local') {
        try {
          wx.nx.storage.unlink(item.path);
          app.toast('已删除');
          self.load(self.data.path, source);
        } catch (e) {
          app.alert('删除失败', '本地目录暂不支持删除文件夹，请用文件管理器处理');
        }
      } else if (source.type === 'webdav') {
        app.wdRemove(source, item.path).then(function () {
          app.toast('已删除');
          self.load(self.data.path, source);
        }).catch(function (err) {
          app.alert('删除失败', (err && err.message) || '请稍后重试');
        });
      } else if (app.isCloudType(source.type)) {
        app.cloudRemove(source, item.path).then(function () {
          app.toast('已删除');
          self.load(self.data.path, source);
        }).catch(function (err) {
          app.alert('删除失败', (err && err.message) || '请稍后重试');
        });
      } else {
        app.toast('SMB 共享暂不支持删除');
      }
    });
  },

  goRecent() { wx.switchTab({ url: '/pages/recent/recent' }); },
  // 当前页自己的标签也要能接收焦点，避免从内容按上时跳到隔壁标签
  onTabSelf() {},
  goTransfers() { wx.switchTab({ url: '/pages/transfers/transfers' }); },
  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); },
  goSearch() {
    wx.navigateTo({
      url: '/pages/search/search?sourceId=' + encodeURIComponent(this.data.sourceId)
    });
  },
  goShelf() { wx.navigateTo({ url: '/pages/shelf/shelf' }); },
  goFavorites() {
    // 收藏是「最近」页的一个视图，用一次性标记把模式带过去
    getApp().write('ac.pendingMode', 'fav');
    wx.switchTab({ url: '/pages/recent/recent' });
  },

  // 焦点移到标签上就切页
  onTabFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var tab = ds.tab || '';
    if (!tab || this._switching || tab === 'files') return;
    var url = tab === 'recent' ? '/pages/recent/recent'
      : (tab === 'fav' ? '/pages/recent/recent'
        : (tab === 'transfers' ? '/pages/transfers/transfers'
          : (tab === 'settings' ? '/pages/settings/settings' : '')));
    if (!url) return;
    if (tab === 'fav') getApp().write('ac.pendingMode', 'fav');
    this._switching = true;
    wx.switchTab({ url: url });
  },

  retry() {
    this.load(this.data.path);
  }
});
