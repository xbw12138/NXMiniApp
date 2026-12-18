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
    this._switching = false;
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
      itemList: ['清空最近播放', '清空收藏', '清空传输任务', '清空网络日志', '清空阅读进度'],
      success: function (res) {
        if (res.tapIndex === 0) { app.clearRecents(); app.toast('已清空最近播放'); }
        else if (res.tapIndex === 1) { app.clearFavorites(); app.toast('已清空收藏'); }
        else if (res.tapIndex === 2) { app.saveTransfers([]); app.toast('已清空传输任务'); }
        else if (res.tapIndex === 3) { app.clearHttpLog(); app.toast('已清空网络日志'); }
        else if (res.tapIndex === 4) { app.clearReading(); app.toast('已清空阅读进度'); }
        self.reload();
      }
    });
  },

  // ---------- 配置备份 ----------

  exportBackup() {
    var app = getApp();
    try {
      var path = app.exportBackup();
      app.alert('备份完成', '已保存到：\n' + path +
        '\n\n包含数据源、下载设置与收藏。\n云端网盘的登录状态建议恢复后重新扫码。');
    } catch (e) {
      app.alert('备份失败', (e && e.message) || '请检查 SD 卡空间');
    }
  },

  importBackup() {
    var app = getApp();
    var self = this;
    var list = app.listBackups();
    if (!list.length) {
      app.alert('没有找到备份', '请把 anycloud-backup-*.json 放到下载目录：\n' + app.backupDir());
      return;
    }
    var options = [];
    for (var i = 0; i < list.length && i < 10; i++) options.push(list[i].name);
    wx.showActionSheet({
      alertText: '选择要恢复的备份',
      itemList: options,
      success: function (res) {
        var target = list[res.tapIndex];
        if (!target) return;
        app.confirm('恢复配置', '将用备份覆盖当前数据源、设置与收藏，确定吗？', function () {
          try {
            var count = app.importBackup(target.path);
            app.toast('已恢复 ' + count + ' 个数据源');
            self.reload();
          } catch (e) {
            app.alert('恢复失败', (e && e.message) || '备份文件可能已损坏');
          }
        });
      }
    });
  },

  openLogs() { wx.navigateTo({ url: '/pages/logs/logs' }); },
  openLive() { wx.navigateTo({ url: '/pages/live/live' }); },
  openShelf() { wx.navigateTo({ url: '/pages/shelf/shelf' }); },
  openShots() { wx.navigateTo({ url: '/pages/shot/shot' }); },

  about() {
    var app = getApp();
    app.alert('AnyCloud ' + app.globalData.version,
      'Switch 版小程序：把云端网盘、WebDAV / SMB 与 SD 卡统一成一个入口。\n\n' +
      '· 网盘：夸克 / 阿里云盘 / 115 / 百度扫码登录，Jellyfin 账号登录\n' +
      '· 在线播放：MPV 解码，支持续播、音轨、外挂字幕、倍速\n' +
      '· 传输：分片 Range 下载，支持暂停与断点续传\n' +
      '· 阅读：图片 / 文本 / PDF（按页渲染）\n' +
      '· 记录：最近播放、收藏与书架（阅读进度）跨数据源聚合\n' +
      '· 搜索：云端网盘按文件名全局搜索\n' +
      '· 直播：m3u 播放列表按分组浏览频道\n' +
      '· 其他：截图浏览、配置备份导出 / 恢复\n\n' +
      'LB + RB 可打开容器调试面板查看 JS 日志。');
  },

  goRecent() { wx.switchTab({ url: '/pages/recent/recent' }); },
  // 当前页自己的标签也要能接收焦点，避免从内容按上时跳到隔壁标签
  onTabSelf() {},
  goFiles() { wx.switchTab({ url: '/pages/files/files' }); },
  goTransfers() { wx.switchTab({ url: '/pages/transfers/transfers' }); },
  goFavorites() {
    getApp().write('ac.pendingMode', 'fav');
    wx.switchTab({ url: '/pages/recent/recent' });
  },

  // 焦点移到标签上就切页
  onTabFocus(e) {
    var ds = (e && e.currentTarget && e.currentTarget.dataset) || {};
    var tab = ds.tab || '';
    if (!tab || this._switching || tab === 'settings') return;
    var url = tab === 'recent' ? '/pages/recent/recent'
      : (tab === 'fav' ? '/pages/recent/recent'
        : (tab === 'files' ? '/pages/files/files'
          : (tab === 'transfers' ? '/pages/transfers/transfers' : '')));
    if (!url) return;
    if (tab === 'fav') getApp().write('ac.pendingMode', 'fav');
    this._switching = true;
    wx.switchTab({ url: url });
  }
});
