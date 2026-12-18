// 日志页：网络日志 + 错误日志两个视角。
// 排查思路：先在错误日志里看是哪一步失败，再切到网络日志看那次请求的细节。

Page({
  data: {
    mode: 'http',
    entries: [],
    subtitle: ''
  },

  onLoad() {
    this.reload();
  },

  reload() {
    var app = getApp();
    if (this.data.mode === 'http') {
      var raw = app.httpLog();
      var out = [];
      for (var i = 0; i < raw.length; i++) {
        var e = raw[i];
        var status = Number(e.status) || 0;
        var level = 'ok';
        if (!status) level = 'fail';
        else if (status >= 400) level = 'warn';
        out.push({
          badge: '网络',
          title: (e.method || 'GET') + ' ' + (e.url || ''),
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
      return;
    }

    var errs = app.errorLog();
    var list = [];
    for (var j = 0; j < errs.length; j++) {
      list.push({
        badge: errs[j].scope || '错误',
        title: errs[j].message || '',
        statusText: '失败',
        level: 'fail',
        timeText: app.fmtTime(errs[j].at),
        detail: ''
      });
    }
    this.setData({
      entries: list,
      subtitle: list.length ? (list.length + ' 条错误记录') : '还没有错误记录'
    });
  },

  switchMode(e) {
    var mode = e.currentTarget.dataset.mode;
    if (mode === this.data.mode) return;
    this.setData({ mode: mode, entries: [] });
    this.reload();
  },

  clearAll() {
    var app = getApp();
    var self = this;
    var isHttp = this.data.mode === 'http';
    app.confirm('清空日志', isHttp ? '确定清空全部网络日志吗？' : '确定清空全部错误日志吗？', function () {
      if (isHttp) app.clearHttpLog();
      else app.clearErrorLog();
      app.toast('已清空');
      self.reload();
    });
  },

  onBack() {
    wx.navigateBack({ delta: 1 });
  }
});
