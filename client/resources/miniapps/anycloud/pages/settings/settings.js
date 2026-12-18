// 我的页：对齐原版 ProfilePage（账号卡 + 操作磁贴 + 设置入口）。

Page({
  data: {
    tab: 'settings',
    avatarText: '?',
    sourceName: '未添加数据源',
    sourceDetail: '先添加云端网盘 / WebDAV / SMB / 本地目录',
    providerText: '未添加数据源',
    stats: '',
    version: '',
    dialogOn: false,
    dialogTitle: '',
    dialogKind: '',
    dialogRows: [],
    dialogTop: 310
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

  // ---------- 弹窗：原版是底部大面板 + 勾选列表（不是系统 action sheet） ----------

  showDialog(title, kind, rows) {
    var list = rows || [];
    for (var i = 0; i < list.length; i++) {
      if (list[i].checked === undefined) list[i].checked = false;
    }
    // 复刻 borealis Dropdown：面板高 = 行数×60 + 头部 70 + 列表上下 40，
    // 最多占内容区 73%，整体贴底（下方留 78 给按键条）
    var height = list.length * 60 + 150;
    if (height > 525) height = 525;
    var top = 642 - height;
    if (top < 110) top = 110;
    this.setData({
      dialogOn: true,
      dialogTitle: title,
      dialogKind: kind,
      dialogRows: list,
      dialogTop: top
    });
  },

  closeDialog() {
    this.setData({ dialogOn: false, dialogRows: [] });
  },

  openSourceDialog() {
    var app = getApp();
    var list = app.sources();
    if (!list.length) {
      this.openAddDialog();
      return;
    }
    var defId = app.defaultSourceId();
    var rows = [];
    for (var i = 0; i < list.length; i++) {
      rows.push({
        label: list[i].name || app.sourceTypeLabel(list[i].type),
        value: list[i].id,
        checked: list[i].id === defId
      });
    }
    rows.push({ label: '＋ 添加数据源', value: '__add', checked: false });
    this.showDialog('切换数据源', 'source', rows);
  },

  openAddDialog() {
    var app = getApp();
    var def = app.sourceById(app.defaultSourceId());
    var cur = def ? (app.isCloudType(def.type) ? 'cloud' : def.type) : '';
    this.showDialog('添加数据源', 'add', [
      { label: '云端网盘', value: 'cloud', checked: cur === 'cloud' },
      { label: 'WebDAV', value: 'webdav', checked: cur === 'webdav' },
      { label: 'SMB 共享', value: 'smb', checked: cur === 'smb' },
      { label: '本地目录', value: 'local', checked: cur === 'local' }
    ]);
  },

  openCloudDialog() {
    var app = getApp();
    var def = app.sourceById(app.defaultSourceId());
    var cur = def ? def.type : '';
    this.showDialog('选择网盘', 'cloud', [
      { label: '夸克网盘', value: 'quark', checked: cur === 'quark' },
      { label: '阿里云盘', value: 'aliyun', checked: cur === 'aliyun' },
      { label: '115 网盘', value: '115', checked: cur === '115' },
      { label: '百度网盘', value: 'baidu', checked: cur === 'baidu' },
      { label: 'Jellyfin', value: 'jellyfin', checked: cur === 'jellyfin' }
    ]);
  },

  onDialogPick(e) {
    var app = getApp();
    var value = e.currentTarget.dataset.value;
    var kind = this.data.dialogKind;
    if (kind === 'source') {
      if (value === '__add') {
        this.openAddDialog();
        return;
      }
      var src = app.sourceById(value);
      if (!src) return;
      app.setDefaultSource(value);
      app.toast('已切换到 ' + (src.name || app.sourceTypeLabel(src.type)));
      this.closeDialog();
      this.reload();
      return;
    }
    if (kind === 'add') {
      this.closeDialog();
      if (value === 'cloud') {
        this.openCloudDialog();
        return;
      }
      wx.navigateTo({ url: '/pages/source/source?type=' + value });
      return;
    }
    if (kind === 'cloud') {
      this.closeDialog();
      wx.navigateTo({ url: '/pages/login/login?type=' + encodeURIComponent(value) });
    }
  },

  openConfig() { wx.navigateTo({ url: '/pages/config/config' }); },
  openAbout() { wx.navigateTo({ url: '/pages/about/about' }); },
  showFeatures() { wx.navigateTo({ url: '/pages/features/features' }); },
  showControls() { wx.navigateTo({ url: '/pages/guide/guide' }); },

  // L / R 切栏目；弹窗打开时 B 先关弹窗
  onKeyDown(e) {
    var key = (e && e.key) || '';
    if (key === 'b' && this.data.dialogOn) {
      this.closeDialog();
      return true;
    }
    if (key === 'lb' || key === 'rb') {
      return getApp().switchTabBy('settings', key === 'rb' ? 1 : -1);
    }
    return false;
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
    this._switching = true;
    getApp().openTab(tab);
  }
});
