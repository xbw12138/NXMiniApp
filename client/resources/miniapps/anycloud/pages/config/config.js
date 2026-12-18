// 设置子页：对齐原版 SettingsPage（数据源、下载目录、工具与备份）。

Page({
  data: {
    sources: [],
    dir: '',
    dirEdit: false,
    dirValue: ''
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
        name: s.name || app.sourceTypeLabel(s.type),
        cloud: app.isCloudType(s.type),
        detail: detail,
        isDefault: s.id === defId
      });
    }
    this.setData({
      sources: out,
      dir: app.settings().downloadDir
    });
  },

  onPick(e) {
    var app = getApp();
    var id = e.currentTarget.dataset.id;
    var src = app.sourceById(id);
    if (src && app.isCloudType(src.type)) {
      wx.navigateTo({ url: '/pages/login/login?id=' + encodeURIComponent(id) });
      return;
    }
    wx.navigateTo({ url: '/pages/source/source?id=' + encodeURIComponent(id) });
  },

  onAdd() {
    var self = this;
    wx.showActionSheet({
      alertText: '添加数据源',
      itemList: ['云端网盘', 'WebDAV', 'SMB 共享', '本地目录'],
      success: function (res) {
        if (res.tapIndex === 0) self.pickCloud();
        else if (res.tapIndex === 1) wx.navigateTo({ url: '/pages/source/source?type=webdav' });
        else if (res.tapIndex === 2) wx.navigateTo({ url: '/pages/source/source?type=smb' });
        else if (res.tapIndex === 3) wx.navigateTo({ url: '/pages/source/source?type=local' });
      }
    });
  },

  pickCloud() {
    var types = ['quark', 'aliyun', '115', 'baidu', 'jellyfin'];
    wx.showActionSheet({
      alertText: '选择网盘',
      itemList: ['夸克网盘', '阿里云盘', '115 网盘', '百度网盘', 'Jellyfin'],
      success: function (res) {
        wx.navigateTo({ url: '/pages/login/login?type=' + encodeURIComponent(types[res.tapIndex]) });
      }
    });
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
          if (isCloud) wx.navigateTo({ url: '/pages/login/login?id=' + encodeURIComponent(id) });
          else wx.navigateTo({ url: '/pages/source/source?id=' + encodeURIComponent(id) });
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
  goBack() {
    wx.navigateBack({
      fail: function () { wx.switchTab({ url: '/pages/settings/settings' }); }
    });
  }
});
