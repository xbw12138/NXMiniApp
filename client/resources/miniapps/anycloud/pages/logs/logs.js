// 网络日志页：展示最近 120 次请求（含失败原因），排查连接与认证问题用。

Page({
  data: {
    entries: [],
    subtitle: ''
  },

  onLoad() {
    this.reload();
  },

  reload() {
    var app = getApp();
    var raw = app.httpLog();
    var out = [];
    for (var i = 0; i < raw.length; i++) {
      var e = raw[i];
      var status = Number(e.status) || 0;
      var level = 'ok';
      if (!status) level = 'fail';
      else if (status >= 400) level = 'warn';
      out.push({
        method: e.method || 'GET',
        url: e.url || '',
        statusText: status ? ('HTTP ' + status) : '失败',
        level: level,
        timeText: app.fmtTime(e.at) + '  ·  ' + (e.ms || 0) + ' ms',
        detail: e.error ? e.error : (e.bytes ? (e.bytes + ' 字节') : '')
      });
    }
    this.setData({
      entries: out,
      subtitle: out.length ? (out.length + ' 条请求记录') : '还没有请求记录'
    });
  },

  clearAll() {
    var app = getApp();
    var self = this;
    app.confirm('清空日志', '确定清空全部网络日志吗', function () {
      app.clearHttpLog();
      app.toast('已清空');
      self.reload();
    });
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
