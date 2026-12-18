// 搜索页：在当前数据源里按文件名查找。
// 云端网盘走各自的搜索接口，SD 卡本地目录做有限深度的递归匹配。

Page({
  data: {
    sourceId: '',
    sourceName: '',
    keyword: '',
    items: [],
    searching: false,
    errMsg: '',
    hint: ''
  },

  onLoad(query) {
    var app = getApp();
    var src = app.currentSource(query && query.sourceId);
    if (!src) {
      this.setData({ errMsg: '还没有数据源，请先到「设置」里添加' });
      return;
    }
    this.setData({
      sourceId: src.id,
      sourceName: src.name || src.type,
      hint: app.isCloudType(src.type) ? '支持在当前网盘全局搜索'
        : (src.type === 'local' ? '在 SD 卡目录里递归搜索' : '该数据源暂不支持搜索')
    });
  },

  onInput(e) {
    this.setData({ keyword: (e.detail && e.detail.value) || '' });
  },

  onSearch() {
    var app = getApp();
    var src = app.sourceById(this.data.sourceId);
    var keyword = String(this.data.keyword || '').replace(/^\s+|\s+$/g, '');
    if (!src) return;
    if (!keyword) {
      app.toast('请输入关键词');
      return;
    }
    var self = this;
    this.setData({ searching: true, errMsg: '', items: [] });
    app.searchSource(src, keyword).then(function (raw) {
      var items = app.decorate(raw);
      for (var i = 0; i < items.length; i++) {
        if (app.isFavorite(src.id, items[i].path)) items[i].metaText = '★ ' + items[i].metaText;
      }
      self.setData({
        searching: false,
        items: items,
        errMsg: items.length ? '' : '没有找到匹配的文件'
      });
    }).catch(function (err) {
      self.setData({
        searching: false,
        items: [],
        errMsg: (err && err.message) || '搜索失败'
      });
    });
  },

  onItem(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var item = this.data.items[index];
    var src = app.sourceById(this.data.sourceId);
    if (!item || !src) return;
    app.recordRecent({
      sourceId: src.id, sourceName: src.name,
      path: item.path, name: item.name, kind: item.kind, size: item.size
    });
    app.openItem(src, item, 'search');
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
