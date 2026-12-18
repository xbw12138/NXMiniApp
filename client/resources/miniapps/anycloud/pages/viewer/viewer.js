// 预览页：图片 / 漫画（同目录图片连播）/ 文本 / PDF / 其他文件说明。

Page({
  data: {
    kind: 'file',
    title: '',
    subtitle: '',
    statusText: '',
    errMsg: '',
    imgUrl: '',
    imgHeaders: '',
    imgIndex: 0,
    imgCount: 0,
    textLines: [],
    textPage: 0,
    textPages: 1,
    pdfTotal: 0,
    pdfPage: 0,
    pdfImage: '',
    sizeText: '',
    pathText: ''
  },

  onLoad(query) {
    var app = getApp();
    var sourceId = query.sourceId ? decodeURIComponent(query.sourceId) : '';
    var path = query.path ? decodeURIComponent(query.path) : '';
    var name = query.name ? decodeURIComponent(query.name) : app.baseName(path);
    var kind = query.kind ? decodeURIComponent(query.kind) : app.kindOf(name);
    var source = app.sourceById(sourceId);
    this.sourceId = sourceId;
    this.path = path;
    this.name = name;
    this.kind = kind;
    this.images = [];
    wx.setNavigationBarTitle({ title: name });
    this.setData({
      kind: kind,
      title: name,
      pathText: path,
      subtitle: (source ? (source.name || source.type) + ' · ' : '') + app.kindLabel(kind)
    });

    if (!source) {
      this.setData({ errMsg: '数据源不存在，可能已被删除' });
      return;
    }
    if (kind === 'image') this.openImages(source, path);
    else if (kind === 'text') this.openText(source, path);
    else if (kind === 'pdf') this.openPdf(source, path);
    else {
      this.setData({
        statusText: '这个文件容器没有内置的查看器',
        sizeText: ''
      });
    }
  },

  // ---------- 图片 / 漫画 ----------

  openImages(source, path) {
    var app = getApp();
    var self = this;
    this.setData({ statusText: '正在读取同目录图片…' });
    app.listDir(source, app.parentPath(path)).then(function (raw) {
      var items = app.decorate(raw);
      var list = [];
      for (var i = 0; i < items.length; i++) {
        if (items[i].kind === 'image') list.push({ name: items[i].name, path: items[i].path });
      }
      var index = 0;
      for (var j = 0; j < list.length; j++) {
        if (list[j].path === path) index = j;
      }
      if (!list.length) list = [{ name: self.name, path: path }];
      self.images = list;
      // 上次看到第几张就接上（同目录图片数变化时按位置夹紧）
      var saved = app.readingOf(source.id, path);
      if (saved && saved.kind === 'image' && saved.index > 0 && saved.index < list.length &&
          saved.index !== index) {
        index = saved.index;
      }
      app.saveReading(source.id, path, { kind: 'image', index: index, count: list.length });
      self.setData({ imgCount: list.length, statusText: '' });
      self.showImage(source, index);
    }).catch(function (err) {
      // 列目录失败也至少把当前这张显示出来
      self.images = [{ name: self.name, path: path }];
      self.setData({ imgCount: 1, statusText: '' });
      self.showImage(source, 0);
      if (err && err.message) console.log('viewer: list failed', err.message);
    });
  },

  showImage(source, index) {
    var app = getApp();
    var self = this;
    var item = this.images[index];
    if (!item) return;
    app.saveReading(source.id, item.path, { kind: 'image', index: index, count: this.images.length });
    app.imageSource(source, item.path).then(function (info) {
      self.setData({
        imgUrl: info.url,
        imgHeaders: info.headers,
        imgIndex: index,
        statusText: item.name + '  ·  ' + (index + 1) + ' / ' + self.images.length,
        errMsg: ''
      });
    }).catch(function (err) {
      self.setData({ statusText: '', errMsg: (err && err.message) || '图片无法加载' });
    });
  },

  stepImage(delta) {
    if (this.data.imgCount <= 1) {
      getApp().toast('目录里只有这一张图片');
      return;
    }
    var source = getApp().sourceById(this.sourceId);
    if (!source) return;
    var next = this.data.imgIndex + delta;
    if (next < 0 || next >= this.data.imgCount) {
      getApp().toast(delta < 0 ? '已经是第一张' : '已经是最后一张');
      return;
    }
    this.showImage(source, next);
  },

  // ---------- 文本 ----------

  openText(source, path) {
    var app = getApp();
    var self = this;
    this.setData({ statusText: '正在读取文本…' });
    app.readText(source, path, 262144).then(function (text) {
      var lines = String(text || '').replace(/\r\n/g, '\n').replace(/\r/g, '\n').split('\n');
      self._lines = lines;
      var pages = Math.max(1, Math.ceil(lines.length / 22));
      var saved = app.readingOf(source.id, path);
      var page = (saved && saved.kind === 'text' && saved.page > 0 && saved.page < pages)
        ? saved.page : 0;
      app.saveReading(source.id, path, { kind: 'text', page: page, count: pages });
      self.setData({
        textPages: pages,
        textPage: page,
        textLines: lines.slice(page * 22, page * 22 + 22),
        statusText: lines.length + ' 行' + (pages > 1 ? ' · 第 ' + (page + 1) + ' / ' + pages + ' 页' : '')
      });
    }).catch(function (err) {
      self.setData({ statusText: '', errMsg: (err && err.message) || '读取文本失败' });
    });
  },

  stepText(delta) {
    var lines = this._lines || [];
    if (!lines.length) return;
    var pages = Math.max(1, Math.ceil(lines.length / 22));
    var next = this.data.textPage + delta;
    if (next < 0 || next >= pages) {
      getApp().toast(delta < 0 ? '已经是第一页' : '已经是最后一页');
      return;
    }
    var source = getApp().sourceById(this.sourceId);
    if (source) getApp().saveReading(source.id, this.path, { kind: 'text', page: next, count: pages });
    this.setData({
      textPage: next,
      textLines: lines.slice(next * 22, next * 22 + 22),
      statusText: '第 ' + (next + 1) + ' / ' + pages + ' 页'
    });
  },

  // ---------- PDF ----------

  openPdf(source, path) {
    var app = getApp();
    var self = this;
    this.setData({ statusText: '正在准备 PDF…' });
    var task;
    if (source.type === 'local') {
      task = Promise.resolve(app.localSrc(path));
    } else {
      task = app.resolveStream(source, path).then(function (info) {
        return new Promise(function (resolve, reject) {
          wx.downloadFile({
            url: info.url,
            header: info.headers || {},
            success: function (res) {
              if (res.statusCode >= 200 && res.statusCode < 300 && res.tempFilePath) {
                resolve(res.tempFilePath);
              } else {
                reject(new Error('下载 PDF 失败：HTTP ' + res.statusCode));
              }
            },
            fail: function (err) {
              reject(new Error((err && err.errMsg) || '下载 PDF 失败'));
            }
          });
        });
      });
    }
    task.then(function (localPath) {
      self.pdfPath = localPath;
      var total = 0;
      try { total = wx.nx.pdf.pageCount(localPath); } catch (e) { total = -1; }
      if (!total || total < 1) {
        self.setData({
          statusText: '',
          errMsg: '无法解析这个 PDF（当前容器可能未启用 PDF 支持）'
        });
        return;
      }
      self.setData({ pdfTotal: total, statusText: total + ' 页' });
      var saved = app.readingOf(source.id, path);
      var page = (saved && saved.kind === 'pdf' && saved.page > 0 && saved.page < total)
        ? saved.page : 0;
      self.renderPdf(page);
    }).catch(function (err) {
      self.setData({ statusText: '', errMsg: (err && err.message) || '打开 PDF 失败' });
    });
  },

  renderPdf(page) {
    var self = this;
    this.setData({ statusText: '正在渲染第 ' + (page + 1) + ' 页…' });
    // 渲染是同步阻塞的，让界面先刷出提示再干活
    setTimeout(function () {
      var output = '';
      try { output = wx.nx.pdf.renderPage(self.pdfPath, page, 1100); } catch (e) { output = ''; }
      if (!output) {
        self.setData({ statusText: '', errMsg: '这一页渲染失败' });
        return;
      }
      var source = getApp().sourceById(self.sourceId);
      if (source) {
        getApp().saveReading(source.id, self.path, {
          kind: 'pdf', page: page, count: self.data.pdfTotal
        });
      }
      self.setData({
        pdfPage: page,
        pdfImage: output,
        statusText: '第 ' + (page + 1) + ' / ' + self.data.pdfTotal + ' 页'
      });
    }, 60);
  },

  stepPdf(delta) {
    var total = this.data.pdfTotal;
    if (!total) return;
    var next = this.data.pdfPage + delta;
    if (next < 0 || next >= total) {
      getApp().toast(delta < 0 ? '已经是第一页' : '已经是最后一页');
      return;
    }
    this.renderPdf(next);
  },

  // ---------- 通用 ----------

  onPrev() {
    if (this.data.kind === 'image') this.stepImage(-1);
    else if (this.data.kind === 'text') this.stepText(-1);
    else if (this.data.kind === 'pdf') this.stepPdf(-1);
  },

  onNext() {
    if (this.data.kind === 'image') this.stepImage(1);
    else if (this.data.kind === 'text') this.stepText(1);
    else if (this.data.kind === 'pdf') this.stepPdf(1);
  },

  download() {
    var app = getApp();
    var source = app.sourceById(this.sourceId);
    if (!source) return;
    var task = app.enqueueDownload(source, {
      path: this.path, name: this.name, size: 0
    });
    app.toast('已加入传输：' + task.name);
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
