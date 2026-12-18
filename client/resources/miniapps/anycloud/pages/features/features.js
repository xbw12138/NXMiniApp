// 功能介绍页：对齐原版 InfoPage 的两列能力清单。

Page({
  goBack() {
    wx.navigateBack({
      fail: function () { wx.switchTab({ url: '/pages/settings/settings' }); }
    });
  }
});
