// 我的页：对齐原版 ProfilePage（账号卡 + 操作磁贴 + 设置入口）。

Page({
  data: {
    tab: 'settings',
    avatarText: '?',
    sourceName: '未添加数据源',
    sourceDetail: '先添加云端网盘 / WebDAV / SMB / 本地目录',
    providerText: '未添加数据源',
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
    var def = app.sourceById(app.defaultSourceId());
    var list = app.sources();
    var waiting = 0;
    var transfers = app.transfers();
    for (var i = 0; i < transfers.length; i++) {
      if (transfers[i].status !== 'done') waiting++;
    }
    var name = def ? (def.name || app.sourceTypeLabel(def.type)) : '未添加数据源';
    var detail = '';
    if (def) {
      detail = '当前数据源 · ' + app.sourceTypeLabel(def.type);
      if (def.type === 'webdav' && def.url) detail += ' · ' + def.url;
      else if (def.type === 'smb') detail += ' · ' + (def.server || '') + ' / ' + (def.share || '');
      else if (app.isCloudType(def.type)) detail += def.nickname ? ' · ' + def.nickname : '';
      else detail += ' · ' + app.displayPath(def.root || '/');
    } else {
      detail = '先添加云端网盘 / WebDAV / SMB / 本地目录';
    }
    this.setData({
      avatarText: def ? (name.slice(0, 1) || 'A') : '?',
      sourceName: name,
      sourceDetail: detail,
      providerText: name,
      version: app.globalData.version,
      stats: '数据源 ' + list.length + ' 个 · 最近 ' + app.recents().length +
        ' 条 · 收藏 ' + app.favorites().length + ' 条 · 未完成传输 ' + waiting + ' 个'
    });
  },

  onSwitchSource() {
    var app = getApp();
    var list = app.sources();
    if (!list.length) {
      this.onAdd();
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

  openConfig() { wx.navigateTo({ url: '/pages/config/config' }); },
  openAbout() { wx.navigateTo({ url: '/pages/about/about' }); },

  showFeatures() {
    getApp().alert('功能介绍',
      '把云端网盘、WebDAV / SMB 与 SD 卡统一成一个入口：\n\n' +
      '· 网盘：夸克 / 阿里云盘 / 115 / 百度扫码登录，Jellyfin 账号登录\n' +
      '· 在线播放：支持续播、音轨、外挂字幕、倍速\n' +
      '· 传输：分片 Range 下载，支持暂停与断点续传\n' +
      '· 阅读：图片 / 文本 / PDF\n' +
      '· 记录：最近播放、收藏与书架');
  },

  showControls() {
    getApp().alert('操作指南',
      '· 十字键移动焦点，A 确定，B 返回\n' +
      '· 焦点移到顶部标签即自动切页，不用再按 A\n' +
      '· 文件条目右侧 ⋯ 打开收藏 / 下载 / 重命名 / 删除\n' +
      '· 最近页的副标签在内容区按上即可回到标签栏\n' +
      '· 传输页点任务卡片可暂停 / 继续 / 删除');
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
