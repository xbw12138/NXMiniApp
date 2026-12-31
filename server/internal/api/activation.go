package api

import (
	"net/http"
	"strings"
	"time"

	"github.com/gin-gonic/gin"

	"nxminiapp/server/internal/models"
)

// Activate 校验客户端带来的授权码：一码一机，验证通过才算解锁后台下载。
// JSON: {code, deviceId}。无论结果如何都回 200，由 ok / message 说明结果。
func (e *Env) Activate(c *gin.Context) {
	var body struct {
		Code     string `json:"code"`
		DeviceId string `json:"deviceId"`
	}
	if err := c.ShouldBindJSON(&body); err != nil {
		c.JSON(http.StatusOK, gin.H{"ok": false, "message": "请求体无效"})
		return
	}
	code := strings.ToUpper(strings.TrimSpace(body.Code))
	device := strings.TrimSpace(body.DeviceId)
	// 客户端只认 ok / message，空码与查不到的码对它来说是同一件事。
	if code == "" || device == "" {
		c.JSON(http.StatusOK, gin.H{"ok": false, "message": "授权码不存在"})
		return
	}

	var row models.ActivationCode
	if err := e.DB.Where("code = ?", code).Take(&row).Error; err != nil {
		c.JSON(http.StatusOK, gin.H{"ok": false, "message": "授权码不存在"})
		return
	}
	if row.DeviceId != "" && row.DeviceId != device {
		c.JSON(http.StatusOK, gin.H{"ok": false, "message": "已绑定到其它设备"})
		return
	}
	if row.DeviceId == "" {
		now := time.Now()
		e.DB.Model(&models.ActivationCode{}).Where("code = ?", code).
			Updates(map[string]any{"device_id": device, "bound_at": now})
	}
	c.JSON(http.StatusOK, gin.H{"ok": true})
}