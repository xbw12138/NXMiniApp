// 操作指南页：对齐原版 InfoPage 的按键说明。

Page({
  goBack() {
    wx.navigateBack({
      fail: function () { wx.switchTab({ url: '/pages/settings/settings' }); }
    });
  }
});
