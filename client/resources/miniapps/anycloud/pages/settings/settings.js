// 设置页：数据源管理、下载目录、记录清理与网络日志入口。

Page({
  data: {
    tab: 'settings',
    sources: [],
    dir: '',
    dirEdit: false,
    dirValue: '',
    stats: '',
    version: ''
  },

  onLoad() {
    this.reload();
  },

  onShow() {
    this.reload();
  },

  reload() {
    var app = getApp();
    var list = app.sources();
    var defId = app.defaultSourceId();
    var out = [];
    for (var i = 0; i < list.length; i++) {
      var s = list[i];
      var detail = '';
      if (s.type === 'webdav') detail = s.url || '';
      else if (s.type === 'smb') detail = (s.server || '') + ' / ' + (s.share || '');
      else if (app.isCloudType(s.type)) detail = s.nickname ? ('已登录 · ' + s.nickname) : '已登录';
      else detail = app.displayPath(s.root || '/');
      out.push({
        id: s.id,
        name: s.name || s.type,
        type: s.type,
        cloud: app.isCloudType(s.type),
        typeLabel: app.sourceTypeLabel(s.type),
        detail: detail,
        isDefault: s.id === defId
      });
    }
    var transfers = app.transfers();
    var waiting = 0;
    for (var j = 0; j < transfers.length; j++) {
      if (transfers[j].status !== 'done') waiting++;
    }
    this.setData({
      sources: out,
      dir: app.settings().downloadDir,
      version: app.globalData.version,
      stats: '最近 ' + app.recents().length + ' 条 · 收藏 ' + app.favorites().length +
        ' 条 · 未完成传输 ' + waiting + ' 个'
    });
  },

  onPick(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    var src = app.sourceById(id);
    // 云端数据源没有可编辑的地址表单，统一走登录页重新授权
    if (src && app.isCloudType(src.type)) {
      wx.navigateTo({ url: '/pages/login/login?id=' + encodeURIComponent(id) });
      return;
    }
    wx.navigateTo({ url: '/pages/source/source?id=' + encodeURIComponent(id) });
  },

  onMore(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    var src = app.sourceById(id);
    var isCloud = src && app.isCloudType(src.type);
    var self = this;
    wx.showActionSheet({
      alertText: '数据源操作',
      itemList: [isCloud ? '重新登录' : '编辑', '设为默认', '删除'],
      success: function (res) {
        if (res.tapIndex === 0) {
          if (isCloud) {
            wx.navigateTo({ url: '/pages/login/login?id=' + encodeURIComponent(id) });
          } else {
            wx.navigateTo({ url: '/pages/source/source?id=' + encodeURIComponent(id) });
          }
        } else if (res.tapIndex === 1) {
          app.setDefaultSource(id);
          app.toast('已设为默认');
          self.reload();
        } else if (res.tapIndex === 2) {
          app.confirm('删除数据源', '删除后不影响网盘里的文件，仅移除本地配置。', function () {
            app.removeSource(id);
            app.toast('已删除');
            self.reload();
          });
        }
      }
    });
  },

  addWebdav() { wx.navigateTo({ url: '/pages/source/source?type=webdav' }); },
  addSmb() { wx.navigateTo({ url: '/pages/source/source?type=smb' }); },
  addLocal() { wx.navigateTo({ url: '/pages/source/source?type=local' }); },
  addCloud(e) {
    var type = e.currentTarget.dataset.type;
    wx.navigateTo({ url: '/pages/login/login?type=' + encodeURIComponent(type) });
  },

  toggleDirEdit() {
    this.setData({
      dirEdit: !this.data.dirEdit,
      dirValue: this.data.dir
    });
  },

  onDirInput(e) {
    this.setData({ dirValue: (e.detail && e.detail.value) || '' });
  },

  saveDir() {
    var app = getApp();
    var value = String(this.data.dirValue || '').trim();
    if (!value) {
      app.toast('目录不能为空');
      return;
    }
    app.patchSettings({ downloadDir: app.normPath(value) });
    this.setData({ dirEdit: false });
    app.toast('下载目录已更新');
    this.reload();
  },

  showClearMenu() {
    var app = getApp();
    var self = this;
    wx.showActionSheet({
      alertText: '清理本地记录',
      itemList: ['清空最近播放', '清空收藏', '清空传输任务', '清空网络日志'],
      success: function (res) {
        if (res.tapIndex === 0) { app.clearRecents(); app.toast('已清空最近播放'); }
        else if (res.tapIndex === 1) { app.clearFavorites(); app.toast('已清空收藏'); }
        else if (res.tapIndex === 2) { app.saveTransfers([]); app.toast('已清空传输任务'); }
        else if (res.tapIndex === 3) { app.clearHttpLog(); app.toast('已清空网络日志'); }
        self.reload();
      }
    });
  },

  openLogs() { wx.navigateTo({ url: '/pages/logs/logs' }); },

  about() {
    var app = getApp();
    app.alert('AnyCloud ' + app.globalData.version,
      'Switch 版小程序：把云端网盘、WebDAV / SMB 与 SD 卡统一成一个入口。\n\n' +
      '· 网盘：夸克 / 阿里云盘 / 115 / 百度扫码登录，Jellyfin 账号登录\n' +
      '· 在线播放：MPV 解码，支持续播、音轨、外挂字幕、倍速\n' +
      '· 传输：分片 Range 下载，支持暂停与断点续传\n' +
      '· 阅读：图片 / 文本 / PDF（按页渲染）\n' +
      '· 记录：最近播放与收藏跨数据源聚合\n\n' +
      'LB + RB 可打开容器调试面板查看 JS 日志。');
  },

  goRecent() { wx.switchTab({ url: '/pages/recent/recent' }); },
  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  goTransfers() { wx.switchTab({ url: '/pages/transfers/transfers' }); }
});
