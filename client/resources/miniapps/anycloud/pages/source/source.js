// 数据源表单：新增或编辑 WebDAV / SMB / 本地目录。

Page({
  data: {
    id: '',
    type: 'webdav',
    typeLabel: 'WebDAV',
    name: '',
    url: '',
    user: '',
    pass: '',
    server: '',
    share: '',
    domain: '',
    root: '/',
    hint: '支持 Nextcloud、群晖 WebDAV、坚果云、Alist 等标准 WebDAV 服务',
    testing: false
  },

  onLoad(query) {
    var app = getApp();
    var id = (query && query.id) || '';
    var existing = id ? app.sourceById(id) : null;
    var type = (query && query.type) || (existing && existing.type) || 'webdav';
    var data = {
      id: existing ? existing.id : '',
      type: type,
      typeLabel: this.labelOf(type),
      hint: this.hintOf(type),
      name: existing ? (existing.name || '') : this.defaultName(type, app),
      url: existing ? (existing.url || '') : '',
      user: existing ? (existing.user || '') : '',
      pass: existing ? (existing.pass || '') : '',
      server: existing ? (existing.server || '') : '',
      share: existing ? (existing.share || '') : '',
      domain: existing ? (existing.domain || '') : '',
      root: existing ? (existing.root || '/') : '/'
    };
    this.setData(data);
    wx.setNavigationBarTitle({ title: existing ? '编辑数据源' : '新增数据源' });
  },

  labelOf(type) {
    if (type === 'smb') return 'SMB 共享';
    if (type === 'local') return '本地目录';
    return 'WebDAV';
  },

  hintOf(type) {
    if (type === 'smb') return '填局域网共享的地址与共享名，例如 192.168.1.10 / movies';
    if (type === 'local') return '直接读写 SD 卡：/ 代表 SD 卡根目录，/switch 是常用目录';
    return '支持 Nextcloud、群晖 WebDAV、坚果云、Alist 等标准 WebDAV 服务';
  },

  defaultName(type, app) {
    if (type === 'smb') return '局域网共享';
    if (type === 'local') return 'SD 卡';
    return '我的网盘';
  },

  onPickType(e) {
    var type = e.currentTarget.dataset.type;
    this.setData({
      type: type,
      typeLabel: this.labelOf(type),
      hint: this.hintOf(type),
      name: this.data.name || this.defaultName(type, getApp())
    });
  },

  onInput(e) {
    var field = e.currentTarget.dataset.field;
    var patch = {};
    patch[field] = (e.detail && e.detail.value) || '';
    this.setData(patch);
  },

  buildSource() {
    var app = getApp();
    var src = {
      id: this.data.id || ('src-' + app.uid()),
      type: this.data.type,
      name: String(this.data.name || '').trim() || this.defaultName(this.data.type, app)
    };
    if (src.type === 'webdav') {
      src.url = String(this.data.url || '').trim();
      src.user = String(this.data.user || '').trim();
      src.pass = String(this.data.pass || '');
    } else if (src.type === 'smb') {
      src.server = String(this.data.server || '').trim();
      src.share = String(this.data.share || '').trim();
      src.user = String(this.data.user || '').trim();
      src.pass = String(this.data.pass || '');
      src.domain = String(this.data.domain || '').trim();
    } else {
      src.root = app.normPath(this.data.root || '/');
    }
    return src;
  },

  validate(src) {
    if (src.type === 'webdav') {
      if (!src.url) return '请填写服务器地址';
      if (src.url.indexOf('http://') !== 0 && src.url.indexOf('https://') !== 0) {
        return '地址需要以 http:// 或 https:// 开头';
      }
    } else if (src.type === 'smb') {
      if (!src.server) return '请填写服务器地址';
      if (!src.share) return '请填写共享名';
    }
    return '';
  },

  onTest() {
    var app = getApp();
    var src = this.buildSource();
    var problem = this.validate(src);
    if (problem) {
      app.toast(problem);
      return;
    }
    var self = this;
    this.setData({ testing: true });
    wx.showLoading({ title: '正在连接…' });
    app.listDir(src, src.type === 'local' ? src.root : '/').then(function (items) {
      wx.hideLoading();
      self.setData({ testing: false });
      app.alert('连接成功', '读取到 ' + (items ? items.length : 0) + ' 个条目。');
    }).catch(function (err) {
      wx.hideLoading();
      self.setData({ testing: false });
      app.alert('连接失败', (err && err.message) || '请检查地址、账号与网络');
    });
  },

  onSave() {
    var app = getApp();
    var src = this.buildSource();
    var problem = this.validate(src);
    if (problem) {
      app.toast(problem);
      return;
    }
    var existed = this.data.id ? app.sourceById(this.data.id) : null;
    if (existed) {
      // 保留原来没有在表单里出现的字段
      for (var k in existed) {
        if (src[k] === undefined) src[k] = existed[k];
      }
    }
    app.upsertSource(src);
    app.setDefaultSource(src.id);
    app.toast('已保存');
    wx.navigateBack({ delta: 1 });
  },

  onDelete() {
    var app = getApp();
    var id = this.data.id;
    if (!id) {
      wx.navigateBack({ delta: 1 });
      return;
    }
    app.confirm('删除数据源', '删除后不影响网盘里的文件，仅移除本地配置。', function () {
      app.removeSource(id);
      app.toast('已删除');
      wx.navigateBack({ delta: 1 });
    });
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
