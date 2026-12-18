// 书架页：把图片、文本、PDF 的阅读进度摊成一张书架，点一下接着看。
// 记录来自 ac.reading，和「最近播放」是两套互不干扰的数据。

Page({
  data: {
    items: [],
    subtitle: ''
  },

  onShow() {
    this.reload();
  },

  reload() {
    var app = getApp();
    var items = app.shelfList();
    var comics = 0;
    var books = 0;
    for (var i = 0; i < items.length; i++) {
      if (items[i].kind === 'image') comics++;
      else books++;
    }
    this.setData({
      items: items,
      subtitle: items.length
        ? (items.length + ' 本 · ' + comics + ' 部漫画 / ' + books + ' 本文字')
        : '还没有阅读记录'
    });
  },

  onItem(e) {
    var index = Number(e.currentTarget.dataset.index);
    var item = this.data.items[index];
    if (!item) return;
    if (item.missing) {
      getApp().toast('这本书的数据源已经删除了');
      return;
    }
    wx.navigateTo({
      url: '/pages/viewer/viewer?sourceId=' + encodeURIComponent(item.sourceId) +
        '&path=' + encodeURIComponent(item.path) +
        '&name=' + encodeURIComponent(item.name) +
        '&kind=' + encodeURIComponent(item.kind)
    });
  },

  onMore(e) {
    var app = getApp();
    var index = Number(e.currentTarget.dataset.index);
    var item = this.data.items[index];
    var self = this;
    if (!item) return;
    wx.showActionSheet({
      alertText: item.name,
      itemList: ['继续阅读', '从书架移除'],
      success: function (res) {
        if (res.tapIndex === 0) {
          self.onItem({ currentTarget: { dataset: { index: index } } });
        } else {
          app.removeReading(item.sourceId, item.path);
          app.toast('已移出书架');
          self.reload();
        }
      }
    });
  },

  clearAll() {
    var app = getApp();
    var self = this;
    if (!this.data.items.length) {
      app.toast('书架是空的');
      return;
    }
    app.confirm('清空书架', '只清除阅读进度，不会删除文件。', function () {
      app.clearReading();
      app.toast('已清空');
      self.reload();
    });
  },

  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  goRecent() { wx.switchTab({ url: '/pages/recent/recent' }); },
  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); }
});
