// 截图页：浏览 SD 卡上的 Switch 截图（Nintendo/Album 按年月日分目录）。
// 一行四张手工分行渲染——容器不支持 flex-wrap，所以行是算好再交给 WXML 的。

Page({
  data: {
    rows: [],
    total: 0,
    preview: '',
    previewName: '',
    index: 0,
    errMsg: ''
  },

  onLoad() {
    this.scan();
  },

  scan() {
    var app = getApp();
    var roots = ['/Nintendo/Album', '/switch/Screenshots', '/Screenshots'];
    var files = [];
    var self = this;
    for (var i = 0; i < roots.length; i++) {
      this.walk(roots[i], 4, files);
    }
    files.sort(function (a, b) {
      if (a.path === b.path) return 0;
      return a.path < b.path ? 1 : -1;
    });
    if (files.length > 240) files = files.slice(0, 240);
    var cells = [];
    for (var j = 0; j < files.length; j++) {
      cells.push({
        path: files[j].path,
        name: files[j].name,
        src: app.localSrc(files[j].path)
      });
    }
    var rows = [];
    for (var k = 0; k < cells.length; k += 4) {
      rows.push({ index: k, items: cells.slice(k, k + 4) });
    }
    this._cells = cells;
    this.setData({
      rows: rows,
      total: cells.length,
      errMsg: cells.length ? '' : '在 /Nintendo/Album 下没有找到截图'
    });
  },

  // 逐级找图片，深度最多 4 层（年 / 月 / 日）
  walk(dir, depth, out) {
    var self = this;
    if (depth < 0 || out.length >= 240) return;
    var list;
    try { list = wx.nx.storage.list(dir) || []; } catch (e) { return; }
    for (var i = 0; i < list.length; i++) {
      var f = list[i];
      if (!f || !f.name) continue;
      var full = getApp().normPath(f.path || getApp().joinPath(dir, f.name));
      if (f.isDir) {
        self.walk(full, depth - 1, out);
        continue;
      }
      if (!/\.(jpg|jpeg|png)$/i.test(f.name)) continue;
      out.push({ path: full, name: f.name, size: Number(f.size) || 0 });
    }
  },

  openPreview(e) {
    var index = Number(e.currentTarget.dataset.index);
    var cell = (this._cells || [])[index];
    if (!cell) return;
    this.setData({
      preview: cell.src,
      previewName: cell.name,
      index: index
    });
  },

  stepPreview(e) {
    var delta = Number(e.currentTarget.dataset.delta) || 0;
    var cells = this._cells || [];
    if (!cells.length) return;
    var next = this.data.index + delta;
    if (next < 0 || next >= cells.length) {
      getApp().toast(delta < 0 ? '已经是第一张' : '已经是最后一张');
      return;
    }
    this.setData({
      preview: cells[next].src,
      previewName: cells[next].name,
      index: next
    });
  },

  closePreview() {
    this.setData({ preview: '', previewName: '' });
  },

  deletePreview() {
    var app = getApp();
    var self = this;
    var cell = (this._cells || [])[this.data.index];
    if (!cell) return;
    app.confirm('删除截图', '将从 SD 卡删除这张截图，不可恢复。', function () {
      try {
        wx.nx.storage.unlink(cell.path);
        app.toast('已删除');
        self.setData({ preview: '', previewName: '' });
        self.scan();
      } catch (e) {
        app.alert('删除失败', '这张截图可能被占用或没有权限');
      }
    });
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
