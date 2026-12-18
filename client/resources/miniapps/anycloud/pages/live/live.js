// 直播页：读取 m3u / m3u8 播放列表，按频道分组浏览并直接播放。
// 播放列表地址可以填网络地址，也可以填 SD 卡上的本地文件路径。

Page({
  data: {
    list: [],
    activeUrl: '',
    urlInput: '',
    channels: [],
    groups: [],
    group: '全部',
    playing: false,
    currentName: '',
    currentUrl: '',
    loading: false,
    errMsg: ''
  },

  onLoad() {
    var app = getApp();
    var list = app.liveSources();
    this.setData({ list: list, activeUrl: list.length ? list[0] : '' });
    if (list.length) this.load(list[0]);
  },

  onInput(e) {
    this.setData({ urlInput: (e.detail && e.detail.value) || '' });
  },

  addSource() {
    var app = getApp();
    var url = String(this.data.urlInput || '').replace(/^\s+|\s+$/g, '');
    if (!url) {
      app.toast('请填写播放列表地址');
      return;
    }
    app.addLiveSource(url);
    this.setData({ urlInput: '', list: app.liveSources(), activeUrl: url });
    this.load(url);
  },

  pickSource(e) {
    var url = e.currentTarget.dataset.url;
    this.setData({ activeUrl: url });
    this.load(url);
  },

  removeSource(e) {
    var app = getApp();
    var url = e.currentTarget.dataset.url;
    var self = this;
    app.confirm('移除播放列表', '只会删掉这条地址，不会影响其他设置。', function () {
      app.removeLiveSource(url);
      var list = app.liveSources();
      self.setData({
        list: list,
        activeUrl: list.length ? list[0] : '',
        channels: [],
        groups: [],
        playing: false
      });
      if (list.length) self.load(list[0]);
    });
  },

  load(url) {
    var app = getApp();
    var self = this;
    this.setData({ loading: true, errMsg: '', channels: [], groups: [], playing: false });
    app.loadLivePlaylist(url).then(function (channels) {
      var groups = ['全部'];
      for (var i = 0; i < channels.length; i++) {
        var g = channels[i].group || '未分组';
        channels[i].group = g;
        channels[i].meta = g + ' · ' + (channels[i].url.indexOf('http') === 0 ? '网络' : '本地');
        if (groups.indexOf(g) < 0) groups.push(g);
      }
      self._all = channels;
      self.setData({ loading: false, channels: channels, groups: groups, group: '全部' });
    }).catch(function (err) {
      self.setData({
        loading: false,
        errMsg: (err && err.message) || '读取播放列表失败'
      });
    });
  },

  pickGroup(e) {
    var app = getApp();
    var group = e.currentTarget.dataset.group;
    var all = this._all || [];
    var out = [];
    for (var i = 0; i < all.length; i++) {
      if (group === '全部' || all[i].group === group) out.push(all[i]);
    }
    this.setData({ group: group, channels: out });
  },

  playChannel(e) {
    var index = Number(e.currentTarget.dataset.index);
    var ch = this.data.channels[index];
    if (!ch) return;
    this.setData({
      playing: true,
      currentName: ch.name,
      currentUrl: ch.url,
      errMsg: ''
    });
    wx.setNavigationBarTitle({ title: ch.name });
  },

  onVideoError(e) {
    var detail = '';
    try {
      detail = (e && e.detail && (e.detail.errMsg || e.detail.error)) || '';
    } catch (err) { detail = ''; }
    this.setData({
      playing: false,
      errMsg: '频道播放失败' + (detail ? '（' + detail + '）' : '')
    });
  },

  stopPlay() {
    this.setData({ playing: false, currentUrl: '', currentName: '' });
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  },

  goSettings() { wx.switchTab({ url: '/pages/settings/settings' }); }
});
