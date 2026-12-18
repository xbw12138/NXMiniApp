// 登录页：夸克 / 阿里云盘 / 115 / 百度 扫码登录，Jellyfin 用地址 + 账号密码。
//
// 扫码的二维码不用 canvas，而是把矩阵压成每行的黑色连续段，用 view 拼出来：
// 这样在任何缩放下都清晰，也避免画布坐标换算。
// 登录成功后直接把凭证写回数据源，回到上一页就能用。

Page({
  data: {
    type: 'quark',
    typeLabel: '夸克',
    isJellyfin: false,
    qrState: 'loading',
    qrStatus: '正在获取二维码…',
    qrRows: [],
    qrMod: 8,
    qrSize: 0,
    qrImage: '',
    showCookie: false,
    cookieInput: '',
    url: '',
    user: '',
    pass: '',
    busy: false,
    errMsg: ''
  },

  onLoad(query) {
    var app = getApp();
    var id = (query && query.id) ? decodeURIComponent(query.id) : '';
    var existing = id ? app.sourceById(id) : null;
    var type = (query && query.type) || (existing && existing.type) || 'quark';
    this._id = id;
    this._finished = false;
    this._polling = false;
    this.setData({
      type: type,
      typeLabel: app.sourceTypeLabel(type),
      isJellyfin: type === 'jellyfin',
      url: existing ? (existing.url || '') : '',
      user: existing ? (existing.user || '') : ''
    });
    wx.setNavigationBarTitle({ title: '登录' + app.sourceTypeLabel(type) });
    if (type !== 'jellyfin') this.startQr();
  },

  onShow() {
    // 从别的页面回来时，二维码可能已经过期，交给轮询自己处理
  },

  onHide() { this.stopPoll(); },
  onUnload() { this.stopPoll(); },

  // ---------- 二维码 ----------

  startQr() {
    var app = getApp();
    var self = this;
    var type = this.data.type;
    this.stopPoll();
    this._finished = false;
    this._token = '';
    this.setData({
      qrState: 'loading',
      qrStatus: '正在获取二维码…',
      qrRows: [],
      qrImage: '',
      errMsg: ''
    });
    var task;
    if (type === 'quark') task = app.quarkQr();
    else if (type === 'aliyun') task = app.aliyunQr();
    else if (type === '115') task = app.d115Qr();
    else if (type === 'baidu') task = app.baiduQr();
    else return;

    task.then(function (res) {
      self._token = res.token;
      if (res.image) {
        // 百度直接给一张二维码图片地址
        self.setData({
          qrState: 'ready',
          qrImage: res.image,
          qrStatus: '请用百度 App 扫码'
        });
      } else {
        var matrix;
        try {
          matrix = app.qrMatrix(res.content);
        } catch (e) {
          self.setData({ qrState: 'error', qrStatus: '二维码生成失败，请改用 Cookie 登录' });
          return;
        }
        var packed = app.qrRows(matrix, 360);
        self.setData({
          qrState: 'ready',
          qrRows: packed.rows,
          qrMod: packed.mod,
          qrSize: packed.size,
          qrStatus: '请用手机 App 扫码'
        });
      }
      self.startPoll();
    }).catch(function (err) {
      var msg = (err && err.message) || '获取二维码失败';
      getApp().recordError('登录', self.data.typeLabel + ' → ' + msg);
      self.setData({
        qrState: 'error',
        qrStatus: msg
      });
    });
  },

  startPoll() {
    var self = this;
    this.stopPoll();
    this._timer = setInterval(function () { self.checkQr(); }, 2000);
  },

  stopPoll() {
    if (this._timer) {
      clearInterval(this._timer);
      this._timer = null;
    }
    this._polling = false;
  },

  checkQr() {
    var app = getApp();
    var self = this;
    if (this._finished || this._polling || !this._token) return;
    this._polling = true;
    var type = this.data.type;
    var task;
    if (type === 'quark') task = app.quarkQrPoll(this._token);
    else if (type === 'aliyun') task = app.aliyunQrPoll(this._token);
    else if (type === '115') task = app.d115QrPoll(this._token);
    else if (type === 'baidu') task = app.baiduQrPoll(this._token);
    else { this._polling = false; return; }

    task.then(function (res) {
      self._polling = false;
      if (self._finished) return;
      if (res.state === 'expired') {
        self.stopPoll();
        self.setData({ qrState: 'expired', qrStatus: '二维码已过期，请刷新' });
        return;
      }
      if (res.state === 'scanned') {
        self.setData({ qrStatus: '已扫码，请在手机上确认' });
        return;
      }
      if (res.state !== 'ok') {
        if (self.data.qrState === 'ready') self.setData({ qrStatus: '等待扫码…' });
        return;
      }
      self._finished = true;
      self.stopPoll();
      self.setData({ qrState: 'loading', qrStatus: '已确认，正在登录…' });
      self.completeLogin(res, type);
    }).catch(function (err) {
      self._polling = false;
      // 网络抖动时保持等待，下一拍继续
      if (self.data.qrState === 'ready' && err && err.message &&
          err.message.indexOf('失效') >= 0) {
        self.setData({ qrStatus: err.message });
      }
    });
  },

  completeLogin(res, type) {
    var app = getApp();
    var self = this;
    var task;
    if (type === 'quark') {
      task = app.quarkQrLogin(res.ticket).then(function (cookie) {
        self.saveSource({ cookie: cookie });
      });
    } else if (type === 'aliyun') {
      task = Promise.resolve().then(function () {
        self.saveSource({
          accessToken: res.accessToken,
          refreshToken: res.refreshToken,
          driveId: res.driveId || '',
          expiresAt: Date.now() + 7200 * 1000,
          nickname: res.nickname || ''
        });
      });
    } else if (type === '115') {
      task = Promise.resolve().then(function () {
        self.saveSource({ cookie: res.cookie });
      });
    } else if (type === 'baidu') {
      task = Promise.resolve().then(function () {
        self.saveSource({ cookie: res.cookie, uid: res.uid || '', nickname: res.nickname || '' });
      });
    } else {
      return;
    }
    task.catch(function (err) {
      var msg = (err && err.message) || '登录失败';
      getApp().recordError('登录', type + ' → ' + msg);
      self._finished = false;
      self.setData({
        qrState: 'error',
        qrStatus: msg
      });
    });
  },

  // ---------- Cookie 登录（扫码不可用时的兜底） ----------

  toggleCookie() {
    this.setData({ showCookie: !this.data.showCookie });
  },

  onCookie(e) {
    this.setData({ cookieInput: (e.detail && e.detail.value) || '' });
  },

  loginByCookie() {
    var app = getApp();
    var self = this;
    var cookie = String(this.data.cookieInput || '').replace(/^\s+|\s+$/g, '');
    if (!cookie) {
      app.toast('请先粘贴 Cookie');
      return;
    }
    var src = {
      id: this._id || ('src-' + app.uid()),
      type: this.data.type,
      name: app.sourceTypeLabel(this.data.type),
      cookie: cookie
    };
    if (this.data.type === 'baidu') src.bdstoken = '';
    this.setData({ busy: true, errMsg: '' });
    app.listDir(src, '/').then(function () {
      self.setData({ busy: false });
      self.stopPoll();
      self._finished = true;
      self.saveSource({ cookie: cookie, bdstoken: '' });
    }).catch(function (err) {
      self.setData({ busy: false, errMsg: (err && err.message) || 'Cookie 无效或已过期' });
    });
  },

  // ---------- Jellyfin ----------

  onInput(e) {
    var field = e.currentTarget.dataset.field;
    var patch = {};
    patch[field] = (e.detail && e.detail.value) || '';
    this.setData(patch);
  },

  loginJellyfin() {
    var app = getApp();
    var self = this;
    var url = String(this.data.url || '').trim();
    var user = String(this.data.user || '').trim();
    var pass = String(this.data.pass || '');
    if (!url) { app.toast('请填写服务器地址'); return; }
    if (!user) { app.toast('请填写用户名'); return; }
    this.setData({ busy: true, errMsg: '' });
    app.jellyfinLogin(url, user, pass).then(function (info) {
      self.setData({ busy: false });
      self.saveSource({
        url: info.url,
        user: user,
        pass: pass,
        token: info.token,
        userId: info.userId,
        nickname: info.userName || user
      });
    }).catch(function (err) {
      self.setData({ busy: false, errMsg: (err && err.message) || '登录失败' });
    });
  },

  // ---------- 保存 ----------

  saveSource(patch) {
    var app = getApp();
    var id = this._id || ('src-' + app.uid());
    var src = app.sourceById(id);
    if (!src) {
      src = {
        id: id,
        type: this.data.type,
        name: app.sourceTypeLabel(this.data.type)
      };
    }
    for (var k in patch) {
      if (Object.prototype.hasOwnProperty.call(patch, k)) src[k] = patch[k];
    }
    if (patch.nickname) {
      src.name = app.sourceTypeLabel(this.data.type) + ' · ' + patch.nickname;
    }
    app.upsertSource(src);
    app.setDefaultSource(src.id);
    app.toast('登录成功');
    setTimeout(function () { wx.navigateBack({ delta: 1 }); }, 500);
  },

  onRefresh() {
    this.startQr();
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
