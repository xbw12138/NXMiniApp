// 关于页：对齐原版 InfoPage（渐变横幅 + 信息表）。

Page({
  data: {
    version: ''
  },

  onLoad() {
    this.setData({ version: getApp().globalData.version });
  },

  goBack() {
    wx.navigateBack({
      fail: function () { wx.switchTab({ url: '/pages/settings/settings' }); }
    });
  }
});
