package api

import (
	"net/http"
	"regexp"
	"strings"

	"github.com/gin-gonic/gin"

	"nxminiapp/server/internal/models"
)

// 客户端上报的事件类型：open 启动、page 切换页面。
var visitEventPattern = regexp.MustCompile(`^(open|page)$`)

// ReportVisit 接收 Switch 客户端上报的 PV / UV 事件。
// JSON: {device, app, event, page, version}，device 与日志上报共用同一个随机标识。
func (e *Env) ReportVisit(c *gin.Context) {
	var body struct {
		Device  string `json:"device"`
		App     string `json:"app"`
		Event   string `json:"event"`
		Page    string `json:"page"`
		Version string `json:"version"`
	}
	if err := c.ShouldBindJSON(&body); err != nil {
		Abort(c, http.StatusBadRequest, "请求体无效")
		return
	}
	device := strings.TrimSpace(body.Device)
	if !deviceIDPattern.MatchString(device) {
		Abort(c, http.StatusBadRequest, "设备标识无效")
		return
	}
	app := strings.ToLower(strings.TrimSpace(body.App))
	if !deviceLogAppPattern.MatchString(app) {
		app = DeviceLogAppMiniapp
	}
	event := strings.ToLower(strings.TrimSpace(body.Event))
	if !visitEventPattern.MatchString(event) {
		Abort(c, http.StatusBadRequest, "事件类型无效")
		return
	}
	page := strings.TrimSpace(body.Page)
	if len(page) > 64 {
		page = page[:64]
	}
	version := strings.TrimSpace(body.Version)
	if len(version) > 64 {
		version = version[:64]
	}
	row := models.VisitEvent{
		App:       app,
		DeviceID:  device,
		Event:     event,
		Page:      page,
		Version:   version,
		CreatedAt: NowMS(),
	}
	if err := e.DB.Create(&row).Error; err != nil {
		Abort(c, http.StatusInternalServerError, "上报失败")
		return
	}
	c.JSON(http.StatusOK, gin.H{"ok": true})
}

// LatestAnnouncement 返回指定应用最新一条已发布公告；没有时 announcement 为 null。
func (e *Env) LatestAnnouncement(c *gin.Context) {
	app := strings.ToLower(strings.TrimSpace(c.Query("app")))
	if !deviceLogAppPattern.MatchString(app) {
		app = DeviceLogAppMiniapp
	}
	var row models.Announcement
	if err := e.DB.Where("app = ? AND published = ?", app, true).
		Order("created_at DESC").Take(&row).Error; err != nil {
		c.JSON(http.StatusOK, gin.H{"announcement": nil})
		return
	}
	c.JSON(http.StatusOK, gin.H{"announcement": gin.H{
		"id":         row.ID,
		"app":        row.App,
		"title":      row.Title,
		"body":       row.Body,
		"created_at": row.CreatedAt,
		"updated_at": row.UpdatedAt,
	}})
}
