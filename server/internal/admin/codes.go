package admin

import (
	"crypto/rand"
	"net/http"
	"strings"
	"time"

	"github.com/gin-gonic/gin"

	"nxminiapp/server/internal/api"
	"nxminiapp/server/internal/models"
)

// codeAlphabet 去掉容易看错的 0/O/1/I，管理员照屏幕抄也不会抄错。
const codeAlphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"

// maxCodesPerRequest 限制单次生成数量，避免一次点开就生成上万条码。
const maxCodesPerRequest = 500

func codeJSON(m *models.ActivationCode) gin.H {
	var boundAt any
	if m.BoundAt != nil {
		boundAt = m.BoundAt.UnixMilli()
	}
	return gin.H{
		"code":      m.Code,
		"deviceId":  m.DeviceId,
		"createdAt": m.CreatedAt.UnixMilli(),
		"boundAt":   boundAt,
	}
}

// generateCode 用 crypto/rand 生成 8 位大写授权码。
func generateCode() string {
	buf := make([]byte, 8)
	out := make([]byte, 8)
	for i := range out {
		if _, err := rand.Read(buf); err != nil {
			panic(err)
		}
		out[i] = codeAlphabet[int(buf[i])%len(codeAlphabet)]
	}
	return string(out)
}

func listCodes(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		rows := make([]models.ActivationCode, 0)
		e.DB.Order("created_at DESC").Limit(500).Find(&rows)
		items := make([]gin.H, 0, len(rows))
		for i := range rows {
			items = append(items, codeJSON(&rows[i]))
		}
		c.JSON(http.StatusOK, gin.H{"items": items})
	}
}

func createCodes(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		var body struct {
			Count int `json:"count"`
		}
		if err := c.ShouldBindJSON(&body); err != nil {
			api.Abort(c, http.StatusBadRequest, "请求体无效")
			return
		}
		count := body.Count
		if count < 1 {
			count = 1
		}
		if count > maxCodesPerRequest {
			count = maxCodesPerRequest
		}

		now := time.Now()
		created := make([]models.ActivationCode, 0, count)
		seen := make(map[string]struct{}, count)
		for i := 0; i < count; i++ {
			// 32 个字符造 8 位码，碰撞概率极低，但撞了就重摇，保证一批内不重复。
			code := generateCode()
			for {
				if _, dup := seen[code]; !dup {
					break
				}
				code = generateCode()
			}
			seen[code] = struct{}{}
			created = append(created, models.ActivationCode{Code: code, CreatedAt: now})
		}
		if err := e.DB.Create(&created).Error; err != nil {
			api.Abort(c, http.StatusInternalServerError, "生成失败")
			return
		}
		items := make([]gin.H, 0, len(created))
		for i := range created {
			items = append(items, codeJSON(&created[i]))
		}
		c.JSON(http.StatusOK, gin.H{"items": items})
	}
}

// deleteCode 解绑：保留授权码本身，只清空绑定的设备与绑定时间。
func deleteCode(e *api.Env) gin.HandlerFunc {
	return func(c *gin.Context) {
		code := strings.ToUpper(strings.TrimSpace(c.Param("code")))
		if err := e.DB.Model(&models.ActivationCode{}).Where("code = ?", code).
			Updates(map[string]any{"device_id": "", "bound_at": nil}).Error; err != nil {
			api.Abort(c, http.StatusInternalServerError, "解绑失败")
			return
		}
		c.JSON(http.StatusOK, gin.H{"ok": true, "code": code})
	}
}